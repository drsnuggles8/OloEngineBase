"""Original tailored meshes. Loft sections use elliptical cross sections in metres."""

from dataclasses import dataclass, field
from math import cos, sin, tau

from skier_pose import JOINTS, POLE_LENGTH, POLE_SHAFT, SIDES, SKI_PROFILE, add, clamp, cross, mul, sub, unit


@dataclass(frozen=True)
class Outfit:
    name: str
    chest: float
    waist: float
    leg: float
    coat: tuple
    trim: tuple
    trousers: tuple
    skin: tuple
    leather: tuple
    belted: bool


OUTFITS = (
    Outfit("Loden", 1.06, 1.06, 1.07, (.087, .163, .108), (.20, .281, .185),
           (.046, .066, .080), (.60, .321, .194), (.110, .054, .031), False),
    Outfit("Garnet", .94, .88, .91, (.291, .044, .060), (.49, .177, .133),
           (.068, .069, .089), (.445, .224, .123), (.108, .061, .041), True),
    Outfit("Slate", 1.02, .97, .98, (.075, .153, .255), (.47, .367, .219),
           (.053, .059, .081), (.643, .376, .232), (.065, .040, .028), False),
)

LOD_SEGMENTS = (24, 14, 8)


def materials(outfit):
    # Linear base-colour factors. The woven swatch is shared by all outfits.
    return {
        "Shell": (outfit.coat, .91, 0, True),
        "Wool trim": (outfit.trim, .94, 0, True),
        "Fuseau": (outfit.trousers, .91, 0, True),
        "Skin": (outfit.skin, .64, 0, False),
        "Leather": (outfit.leather, .73, 0, False),
        "Rubber": ((.035, .028, .023), .86, 0, False),
        "Steel": ((.47, .49, .49), .46, .74, False),
        "Varnished ash": ((.380, .194, .071), .38, 0, False),
        "Ski tip paint": (outfit.trim, .56, 0, False),
        "Goggle glass": ((.305, .196, .072), .24, .20, False),
    }


def rigid(joint):
    return ((joint, 1.0),)


def seam(lower, upper, amount):
    amount = clamp(amount)
    if amount == 0:
        return rigid(lower)
    if amount == 1:
        return rigid(upper)
    return ((lower, 1 - amount), (upper, amount))


@dataclass
class Surface:
    positions: list = field(default_factory=list)
    normals: list = field(default_factory=list)
    texcoords: list = field(default_factory=list)
    influences: list = field(default_factory=list)
    triangles: list = field(default_factory=list)

    def vertex(self, position, normal, uv, weights):
        index = len(self.positions)
        self.positions.append(position)
        self.normals.append(normal)
        self.texcoords.append(uv)
        self.influences.append(weights)
        return index

    def loft(self, rings, sides, origin=(0, 0, 0), axes=((1, 0, 0), (0, 1, 0), (0, 0, 1)), shape=None):
        """A section is (axial height, x centre, z centre, x radius, z radius, weights)."""
        ex, ey, ez = axes

        def place(x, y, z):
            return add(origin, add(mul(ex, x), add(mul(ey, y), mul(ez, z))))

        def point(ring, j):
            y, x, z, rx, rz, _ = ring
            angle = tau * (j % sides) / sides
            px, pz = x + rx * cos(angle), z + rz * sin(angle)
            if shape:
                px, pz = shape(px, y, pz, angle)
            return place(px, y, pz)

        base = len(self.positions)
        stride = sides + 1
        middle = rings[len(rings) // 2]
        repeat = max(1, (middle[3] + middle[4]) * 29)
        for i, ring in enumerate(rings):
            for j in range(stride):
                position = point(ring, j)
                tangent = sub(point(ring, j + 1), point(ring, j - 1))
                along = sub(point(rings[min(i + 1, len(rings) - 1)], j), point(rings[max(0, i - 1)], j))
                self.vertex(position, unit(cross(along, tangent)),
                            (repeat * j / sides, ring[0] * 24), ring[5])
            if i:
                for j in range(sides):
                    a = base + (i - 1) * stride + j
                    b = a + stride
                    self.triangles.extend(((a, b, b + 1), (a, b + 1, a + 1)))

        for ring, sign in ((rings[0], -1), (rings[-1], 1)):
            y, x, z, _, _, weights = ring
            normal = mul(ey, sign)
            centre = self.vertex(place(x, y, z), normal, (.5, .5), weights)
            for j in range(sides):
                point_on_rim = point(ring, j)
                self.vertex(point_on_rim, normal, (.5 + .4 * cos(tau * j / sides),
                                                  .5 + .4 * sin(tau * j / sides)), weights)
            for j in range(sides):
                a, b = centre + 1 + j, centre + 1 + (j + 1) % sides
                self.triangles.append((centre, a, b) if sign < 0 else (centre, b, a))

    def ellipsoid(self, centre, radii, weights, sides, sections=7):
        rx, ry, rz = radii
        angles = [(-.495 + .99 * i / (sections - 1)) * tau / 2 for i in range(sections)]
        rings = [(ry * sin(a), 0, 0, rx * cos(a), rz * cos(a), weights) for a in angles]
        self.loft(rings, sides, centre)

    def rod(self, start, end, radius, weights, sides=8):
        axis = unit(sub(end, start))
        perpendicular = unit(cross(axis, (0, 0, 1) if abs(axis[2]) < .92 else (0, 1, 0)))
        length = sum((x - y) ** 2 for x, y in zip(end, start)) ** .5
        rings = [(0, 0, 0, radius, radius, weights), (length, 0, 0, radius, radius, weights)]
        self.loft(rings, sides, start, (perpendicular, axis, cross(perpendicular, axis)))

    def block(self, low, high, weights):
        # Flat normals and a separate UV island for each face.
        corners = [(x, y, z) for z in (low[2], high[2]) for y in (low[1], high[1]) for x in (low[0], high[0])]
        for face in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
            a, b, c, _ = (corners[i] for i in face)
            normal = unit(cross(sub(b, a), sub(c, a)))
            index = len(self.positions)
            for i, uv in zip(face, ((0, 0), (1, 0), (1, 1), (0, 1))):
                self.vertex(corners[i], normal, uv, weights)
            self.triangles.extend(((index, index + 1, index + 2), (index, index + 2, index + 3)))


def torso(model, outfit, sides, detail):
    hips, spine, chest, neck = (rigid(name) for name in ("Hips", "Spine", "Chest", "Neck"))
    shell, wool = model["Shell"], model["Wool trim"]
    # Overlapping hem, shaped waist, sleeve-head shoulder and a standing collar.
    rows = (
        (.902, .166 * outfit.waist, .111, -.003, hips),
        (.937, .171 * outfit.waist, .112, -.001, hips),
        (1.002, .151 * outfit.waist, .100, .001, seam("Hips", "Spine", .28)),
        (1.070, .142 * outfit.waist, .097, .008, spine),
        (1.145, .153 * outfit.waist, .108, .010, seam("Spine", "Chest", .34)),
        (1.239, .182 * outfit.chest, .120, .014, seam("Spine", "Chest", .72)),
        (1.322, .191 * outfit.chest, .117, .008, chest),
        (1.392, .205 * outfit.chest, .100, -.005, chest),
        (1.435, .173 * outfit.chest, .086, -.009, chest),
        (1.465, .081, .068, -.009, seam("Chest", "Neck", .48)),
    )
    shell.loft([(y, 0, z, rx, rz, w) for y, rx, rz, z, w in rows], sides)
    wool.loft([(1.451, 0, -.006, .081, .066, chest), (1.469, 0, -.006, .079, .064, neck),
               (1.512, 0, -.003, .064, .058, neck), (1.520, 0, 0, .062, .055, neck)], sides)
    if outfit.belted:
        wool.loft([(1.030, 0, .006, .133, .104, spine), (1.063, 0, .006, .130, .103, spine)], sides)
        model["Steel"].block((-.023, 1.034, .109), (.023, 1.057, .123), spine)
    if detail < 2:
        # A raised centre placket and two slanted welt pockets.
        wool.rod((0, 1.106, .119), (0, 1.276, .134), .011, seam("Spine", "Chest", .62), 6)
        wool.rod((0, 1.276, .134), (0, 1.430, .087), .011, chest, 6)
        for sign in (-1, 1):
            wool.rod((sign * .095, 1.174, .097), (sign * .057, 1.122, .111), .0055, spine, 6)
        if detail == 0:
            for y, z in ((1.281, .134), (1.340, .114), (1.397, .095)):
                model["Leather"].ellipsoid((0, y, z), (.009, .009, .004), chest, 10, 5)


def face(model, sides, detail):
    head, neck = rigid("Head"), rigid("Neck")
    skin, wool, leather = (model[name] for name in ("Skin", "Wool trim", "Leather"))
    skin.loft([(1.474, 0, .003, .049, .045, neck), (1.550, 0, .003, .049, .047, head)], sides)
    height_profile = (
        (1.524, .040, .033, .027), (1.540, .055, .045, .023),
        (1.565, .068, .054, .016), (1.590, .076, .057, .012),
        (1.618, .080, .065, .010), (1.652, .080, .069, .004),
        (1.685, .076, .067, 0), (1.714, .063, .056, -.005),
        (1.737, .033, .034, -.007),
    )

    def relief(x, y, z, angle):
        forward = max(0, sin(angle)) ** 7
        nose = clamp(1 - abs(y - 1.610) / .044) * clamp(1 - abs(x) / .036)
        lip = clamp(1 - abs(y - 1.572) / .017) * clamp(1 - abs(x) / .035)
        return x, z + forward * (.030 * nose + .009 * lip)

    skin.loft([(y, 0, z, rx, rz, head) for y, rx, rz, z in height_profile], sides, shape=relief)
    wool.loft([(1.657, 0, -.005, .081, .074, head), (1.681, 0, -.004, .085, .077, head),
               (1.725, 0, -.002, .076, .070, head), (1.757, 0, -.003, .058, .054, head),
               (1.776, 0, -.004, .033, .031, head), (1.784, 0, -.005, .010, .013, head)], sides)
    leather.loft([(1.657, 0, -.004, .082, .075, head), (1.672, 0, -.004, .086, .079, head)], sides)
    half = max(8, sides // 2)
    for sign in (-1, 1):
        if detail < 2:
            skin.ellipsoid((sign * .076, 1.604, -.006), (.015, .023, .013), head, half, 5)
        centre = (sign * .034, 1.645, .067)
        leather.ellipsoid(centre, (.037, .025, .017), head, half, 6)
        model["Goggle glass"].ellipsoid(add(centre, (0, .001, .011)), (.031, .019, .011), head, half, 6)
    leather.rod((-.021, 1.651, .079), (.021, 1.651, .079), .009, head, 6)


def limbs(model, outfit, sides, detail):
    for side, sign in SIDES:
        upper, knee, foot = side + "UpLeg", side + "Leg", side + "Foot"
        shell, shin, shoe = rigid(upper), rigid(knee), rigid(foot)
        rows = (
            (.199, .053, .065, .013, seam(foot, knee, .27)),
            (.259, .057, .065, -.001, shin), (.362, .060, .071, -.003, shin),
            (.474, .061, .070, .002, shin), (.535, .063, .073, .005, seam(knee, upper, .27)),
            (.574, .067, .077, .006, seam(knee, upper, .53)), (.627, .071, .081, .003, seam(knee, upper, .85)),
            (.750, .081, .090, -.002, shell), (.863, .091, .105, -.003, shell),
            (.939, .089, .104, 0, seam(upper, "Hips", .46)), (.980, .077, .090, 0, rigid("Hips")),
        )
        model["Fuseau"].loft([(y, sign * .1, z, rx * outfit.leg, rz, w) for y, rx, rz, z, w in rows], sides)
        leather, rubber = model["Leather"], model["Rubber"]
        rubber.loft([(.018, sign * .1, .055, .061, .122, shoe),
                     (.041, sign * .1, .054, .061, .122, shoe)], sides)
        leather.loft([(.039, sign * .1, .052, .059, .120, shoe), (.065, sign * .1, .052, .059, .117, shoe),
                      (.095, sign * .1, .036, .056, .098, shoe), (.126, sign * .1, .019, .052, .084, shoe),
                      (.178, sign * .1, .002, .053, .065, shoe), (.218, sign * .1, 0, .056, .061, shoe)], sides)
        if detail < 2:
            for y, z in ((.106, .126), (.129, .104), (.152, .077)):
                model["Wool trim"].rod((sign * .1 - .038, y, z), (sign * .1 + .038, y + .010, z), .003, shoe, 6)

        arm, elbow, hand = side + "Arm", side + "ForeArm", side + "Hand"
        rows = (
            (.864, .256, .044, .043, 0, seam(hand, elbow, .35)),
            (.911, .250, .047, .047, 0, rigid(elbow)), (1.013, .241, .053, .055, 0, rigid(elbow)),
            (1.091, .232, .055, .060, -.001, seam(elbow, arm, .23)),
            (1.146, .224, .059, .062, -.004, seam(elbow, arm, .65)),
            (1.250, .209, .064, .067, -.003, rigid(arm)), (1.351, .194, .068, .070, -.004, rigid(arm)),
            (1.404, .181, .063, .066, -.005, seam(arm, "Chest", .40)),
            (1.442, .177, .035, .044, -.008, rigid("Chest")),
        )
        model["Shell"].loft([(y, sign * x, z, rx * outfit.chest, rz, w) for y, x, rx, rz, z, w in rows], sides)
        glove = rigid(hand)
        model["Wool trim"].loft([(.863, sign * .256, 0, .045, .044, seam(hand, elbow, .35)),
                                 (.901, sign * .252, 0, .049, .048, rigid(elbow))], sides)
        leather.ellipsoid((sign * .259, .820, .016), (.038, .064, .035), glove, sides, 6)
        leather.ellipsoid((sign * .235, .821, .036), (.024, .036, .022), glove, max(8, sides // 2), 5)


def equipment(model, detail):
    for side, sign in SIDES:
        ski, pole = side + "Ski", side + "Pole"
        ski_weights, pole_weights = rigid(ski), rigid(pole)
        x, _, _ = JOINTS[ski][1]
        # Cross-section centres rise at the shovel. The steel edge wraps the
        # long sidecut and the cable loop follows the boot heel at the binding.
        profile = SKI_PROFILE
        ski_axes = ((1, 0, 0), (0, 0, 1), (0, -1, 0))
        model["Varnished ash"].loft([(z, x, -y, halfwidth, .009, ski_weights) for z, halfwidth, y in profile],
                                    8, axes=ski_axes)
        model["Ski tip paint"].loft([(z, x, -y, w + .001, .0096, ski_weights) for z, w, y in profile[-3:]],
                                    8, axes=ski_axes)
        model["Steel"].block((x - .046, .022, .129), (x + .046, .054, .163), ski_weights)
        for edge in (-1, 1):
            if detail == 0:
                for a, b in zip(profile, profile[1:]):
                    model["Steel"].rod((x + edge * a[1], a[2] - .003, a[0]),
                                       (x + edge * b[1], b[2] - .003, b[0]), .002, ski_weights, 6)
            model["Steel"].rod((x + edge * .051, .043, .137), (x + edge * .049, .053, -.100), .0045, ski_weights, 6)
        model["Leather"].rod((x - .049, .053, -.100), (x + .049, .053, -.100), .007, ski_weights, 8)
        # The shaft through the fist, from its point to its top.
        grip, shaft = JOINTS[pole][1], unit(POLE_SHAFT)
        across = unit(cross(shaft, (1, 0, 0)))

        def on_shaft(along):
            return add(grip, mul(shaft, along))

        model["Varnished ash"].rod(on_shaft(-POLE_LENGTH), on_shaft(.150), .009, pole_weights, 8)
        model["Leather"].rod(on_shaft(-.070), on_shaft(.110), .018, pole_weights, 8)
        model["Leather"].loft([(-.905, 0, 0, .046, .046, pole_weights), (-.893, 0, 0, .046, .046, pole_weights)],
                              12 if detail == 0 else 8, grip, ((1, 0, 0), shaft, across))
        model["Steel"].rod(on_shaft(-POLE_LENGTH), on_shaft(-POLE_LENGTH + .055), .0095, pole_weights, 6)


def build_skier(outfit, detail):
    sides = LOD_SEGMENTS[detail]
    model = {name: Surface() for name in materials(outfit)}
    torso(model, outfit, sides, detail)
    face(model, sides, detail)
    limbs(model, outfit, sides, detail)
    equipment(model, detail)
    return model
