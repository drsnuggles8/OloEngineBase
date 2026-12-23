"""KESTREL round small saloon of the 1950s: the first car, and the reference for all others.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_round_saloon.py

An invented body in the period's proportions; README.md beside this file says what makes it its own shape. It drives to +Z.
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_vehicle_kit as kit  # noqa: E402
from kestrel_shell import Faces, Field, Leg, Solid, Spline, arc, flat, flowing, unit  # noqa: E402

FRONT, REAR = 1.13, -1.09  # the axles
RADIUS, RIM, TRACK = 0.302, 0.186, 0.640
AXLE = RADIUS - kit.SUNK
ARCH = 0.352  # the front wheel arch's radius
LAMP = (0.560, 0.690)  # the headlamps' middle, seen from the front
CHORD, TURN = 0.0015, 0.34
CHART = dict(axis=(-1.10, 1.12), height=0.32, radius=0.66)
NOSE = Spline((0.15, 1.655), (0.35, 1.722), (0.58, 1.748), (0.76, 1.732), (0.90, 1.650))  # the front from the side, one line from wing to wing
BELT = Spline((-1.7, 0.795), (-1.0, 0.838), (-0.3, 0.852), (0.4, 0.850), (1.0, 0.832), (1.72, 0.782))  # the pressed line under the windows


def body() -> Field:
    hull = Solid(  # doors, flanks, the nose between the lamps and the boot
        top=Spline((-1.80, 0.780), (-1.50, 0.858), (-1.05, 0.915), (-0.4, 0.938), (0.25, 0.940), (0.7, 0.895), (1.15, 0.790), (1.80, 0.740)),
        waist=flat(0.56), base=flat(-0.20), half=Spline((-1.8, 0.640), (-1.1, 0.706), (-0.3, 0.728), (0.25, 0.728), (0.8, 0.690), (1.3, 0.620), (1.8, 0.590)),
        front=NOSE, back=Spline((0.15, -1.700), (0.40, -1.768), (0.62, -1.775), (0.80, -1.720), (0.95, -1.590)),
        side=5.0, up=3.4, down=3.2, nose=7.0, tail=6.0, tuck=0.05)
    bonnet = Solid(  # stands a hand's breadth out of the wings
        top=Spline((0.5, 0.972), (0.9, 0.966), (1.25, 0.940), (1.55, 0.893), (1.80, 0.835)), waist=flat(0.60), base=flat(0.10), half=Spline((0.5, 0.485), (0.9, 0.470), (1.3, 0.440), (1.8, 0.380)),
        front=Spline((0.55, 1.700), (0.70, 1.740), (0.82, 1.738), (0.92, 1.690), (0.99, 1.600)), back=flat(-0.3), middle=0.9, side=4.2, up=3.0, down=3.0, nose=6.5, tail=4.0, blend=0.055)
    wing = Solid(  # from the lamp back over the wheel, dying out in the door
        top=Spline((-0.2, 0.700), (0.4, 0.822), (0.9, 0.866), (1.35, 0.862), (1.80, 0.816)), waist=flat(0.56), base=flat(-0.20), half=Spline((-0.2, 0.176), (0.5, 0.192), (1.2, 0.198), (1.8, 0.188)),
        front=NOSE, back=flat(-0.55), middle=0.95, centre=0.548, side=3.2, up=2.8, down=3.0, nose=7.0, tail=2.6, blend=0.110)
    hip = Solid(  # the rear wing, over the half-covered wheel
        top=Spline((-1.80, 0.700), (-1.45, 0.795), (-1.05, 0.828), (-0.65, 0.785), (-0.2, 0.640)), waist=flat(0.52), base=flat(-0.20), half=Spline((-1.8, 0.180), (-1.05, 0.190), (-0.2, 0.170)),
        front=flat(0.15), back=Spline((0.15, -1.690), (0.40, -1.760), (0.62, -1.768), (0.80, -1.690)), middle=-1.05, centre=0.560, side=3.2, up=2.8, down=3.0, nose=2.3, tail=4.6, blend=0.075)
    pod = Solid(top=flat(LAMP[1] + 0.120), waist=flat(LAMP[1]), base=flat(LAMP[1] - 0.120), half=flat(0.120), front=flat(1.786), back=flat(0.80), middle=1.45, centre=LAMP[0], side=2.0, up=2.0, down=2.0, nose=16.0, tail=2.0, blend=0.060)
    cabin = Solid(
        top=Spline((-1.30, 1.350), (-0.85, 1.438), (-0.30, 1.478), (0.15, 1.470), (0.60, 1.410)), waist=flat(0.80), base=flat(0.1), half=Spline((-1.35, 0.570), (-0.8, 0.622), (-0.1, 0.642), (0.7, 0.612)),
        front=Spline((0.86, 0.815), (0.95, 0.755), (1.20, 0.590), (1.38, 0.470), (1.48, 0.400)), back=Spline((0.86, -1.430), (0.98, -1.355), (1.20, -1.200), (1.38, -1.070), (1.48, -0.985)),
        middle=-0.3, side=4.2, up=4.0, nose=6.4, tail=5.6, taper=0.105, blend=0.060)
    return Field(hull, bonnet, wing, hip, pod, cabin, creases=[
        kit.crest(BELT, 0.0065, 0.042, (-1.36, 1.66), 0.40), kit.arch_band(FRONT, AXLE + 0.012, ARCH + 0.040, 0.0085),
    ])


# Every opening, drawn once and lifted onto the skin and onto the lining.
def windows(s: kit.BodyShell) -> dict:
    return {
        "door glass": (s.side([(0.500, 0.950, 0.026), (-0.440, 0.940, 0.045), (-0.387, 1.328, 0.058), (0.128, 1.336, 0.080)]), True, None),
        "quarter": (s.side([(-0.560, 0.940, 0.045), (-1.075, 0.955, 0.085), (-0.880, 1.285, 0.110), (-0.505, 1.330, 0.055)]), True, None),
        "screen": (s.pane("front", 0.985, 1.372, 0.566, 0.432, 0.055, (0.014, 0.022)), False, (0, 1.18, 0.6)),
        "backlight": (s.pane("rear", 1.020, 1.330, 0.462, 0.388, 0.085, (0.010, 0.024)), False, (0, 1.18, -1.15)),
    }


def skin() -> tuple[kit.BodyShell, Faces]:
    s = kit.BodyShell(body(), chord=CHORD, sizes=(0.016, 0.150), turn=TURN, **CHART)
    s.wheels = (FRONT, REAR)
    # The lower edge in one line: apron, front arch, sill, the half-covered rear arch, apron.
    hub = AXLE + 0.012
    line = [(FRONT + ARCH + 0.030, 0.262), *arc((FRONT, hub), ARCH, -4, 184), (FRONT - ARCH - 0.004, 0.232, 0.055), (REAR + 0.345, 0.232, 0.045), (REAR + 0.305, 0.530, 0.150), (REAR - 0.305, 0.522, 0.150), (REAR - 0.340, 0.275, 0.045), (REAR - 0.420, 0.275)]
    low = s.side(line, closed=False)
    rear, front = s.ends
    nose = s.lift("around", [(x, 0.262) for x in np.linspace(front, s.around(low[0]), 200)[:-1]])
    stern = s.lift("around", [(x, 0.275) for x in np.linspace(s.around(low[-1]), rear, 200)[1:]])
    s.curve("lower edge", np.concatenate([nose, low, stern]), kit.EDGE, kit.EDGE_AT, closed=False, inside=(0.5, 0.05, 0), chord=0.0013)
    s.curve("door", s.side([(0.535, 0.282, 0.055), (-0.492, 0.282, 0.090), (-0.505, 0.880, 0.500), (-0.434, 1.380, 0.075), (0.150, 1.386, 0.095), (0.580, 0.915, 0.075)]), kit.GAP, *kit.GAP_AT)
    glass = {name: s.curve(name, line, kit.SEAL, *kit.SEAL_AT, closed=closed, inside=inside, chord=0.0009) for name, (line, closed, inside) in windows(s).items()}
    s.curve("bonnet", s.path(("near", 0, 0.795, 1.76), ("near", 0.300, 0.795, 1.75), ("near", 0.392, 0.812, 1.70, 0.075), ("near", 0.440, 0.862, 1.45), ("near", 0.468, 0.885, 1.10), ("near", 0.482, 0.905, 0.900, 0.060), ("near", 0.30, 0.955, 0.878), ("near", 0, 0.962, 0.876)), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.95, 1.3), chord=0.0006)
    s.curve("boot", s.lift("near", flowing([(0, 0.905, -1.500), (0.22, 0.903, -1.498), (0.385, 0.885, -1.515), (0.455, 0.825, -1.590), (0.468, 0.720, -1.715), (0.452, 0.585, -1.770), (0.385, 0.515, -1.775), (0.22, 0.500, -1.775), (0, 0.500, -1.775)])), kit.GAP, *kit.GAP_AT, closed=False, inside=(0, 0.7, -1.7), chord=0.0006)
    # The mouth: a bright frame of its own section, then a dark throat.
    frame = [Leg((-0.0235, 0), (-0.0215, 0.0060), "chrome", (-1, 0.2), (-0.85, 0.5)), Leg((-0.0215, 0.0060), (-0.0140, 0.0115), "chrome", (-0.85, 0.5), (-0.1, 1)), Leg((-0.0140, 0.0115), (-0.0060, 0.0085), "chrome", (-0.1, 1), (0.6, 0.8)), Leg((-0.0060, 0.0085), (0, -0.0060), "chrome", (0.6, 0.8), (1, 0.15)), Leg((0, -0.0060), (0.003, -0.075), "black", (1, 0), (1, 0))]
    s.curve("mouth", s.pane("front", 0.492, 0.640, 0.318, 0.345, 0.062, (-0.006, 0.008)), frame, -0.0235, closed=False, inside=(0, 0.56, 1.75), chord=0.0004)
    rail = s.beside(glass["screen"], glass["backlight"], 0.034, 0.789)
    s.curve("drip rail", rail, [Leg((-0.0120, 0), (-0.0105, 0.0030), "gap", (-1, 0.4), (-1, 0.2)), Leg((-0.0105, 0.0030), (-0.0095, 0.0110), "chrome", (-1, 0.1), (-0.8, 0.6)), Leg((-0.0095, 0.0110), (-0.0050, 0.0125), "chrome", (-0.6, 0.8), (0.3, 1)), Leg((-0.0050, 0.0125), (0.0010, 0.0040), "second", (0.6, 0.8), (0.4, 0.9)), Leg((0.0010, 0.0040), (0.0100, 0), "second", (0.3, 1), (0.1, 1))], -0.0120, 0.0100, closed=False, inside=(0, 1.5, -0.3), chord=0.0010)
    # Lines the press left: the belt, and the two edges of the band round the front arch.
    z = np.linspace(-1.36, 1.64, 560)
    s.guide(s.lift("side", np.stack([z, BELT(z)], -1)), chord=0.0010)
    for r in (ARCH + 0.040, ARCH + 0.050):
        s.guide(s.lift("side", np.array(arc((FRONT, hub), r, -6, 186))), clear=0.004, chord=0.0006)
    for view, at, token, out in (
        ("side", (0.66, 0.70), "paint", 0), ("side", (0.0, 0.6), "paint", 0), ("top", (0.1, 1.3), "paint", 0), ("rear", (0.1, 0.7), "paint", 0), ("top", (0.1, -0.3), "second", 0),
        ("side", (0.0, 1.15), "glass", kit.GLASS_IN), ("side", (-0.75, 1.1), "glass", kit.GLASS_IN), ("front", (0.1, 1.18), "glass", kit.GLASS_IN), ("rear", (0.1, 1.18), "glass", kit.GLASS_IN),
    ):
        s.seed(view, at, token, out)
    return s, s.build()


def lining() -> Faces:
    """Roof lining, pillars and door cards: the same body 3 cm further in, seen from the seats."""
    s = kit.BodyShell(body().grown(-0.034), chord=0.006, sizes=(0.06, 0.30), **CHART)
    glass = {}
    for name, (line, closed, inside) in windows(s).items():
        glass[name] = s.curve(name, line, [Leg((-0.006, 0), (0.012, 0.024), "cloth", (0.7, -0.7), (1, 0))], -0.006, closed=closed, inside=inside, chord=0.0020)
    s.curve("tub", s.tub(glass["screen"], glass["backlight"], 0.026, (0.64, 0.70), (0.61, 0.30), (-0.62, 0.30), (-0.70, 0.66), (-1.04, 0.880)), [], 0.0, closed=False, inside=(0, 1.5, -0.3), chord=0.004)
    s.seed("top", (0.1, -0.3), "cloth", inwards=True)
    return s.build()


def fittings(s: kit.BodyShell) -> tuple[Faces, Faces]:
    """What is bolted to the body: (the left side's half, to be mirrored; what stands once)."""
    left, once = Faces(), Faces()
    f = s.field
    # Lamps.
    p, n = s.place("front", *LAMP)
    left.extend(kit.headlamp(p + (0, 0, 0.004), (0.0, 0.0, 1.0), 0.094))
    p, n = s.place("front", 0.585, 0.500)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, 0.6)), 0.023, "amber", (1.35, 1.0), segments=20))
    p, n = s.place("side", -0.395, 0.735)  # the door's lock
    left.extend(kit.lock(p, n))
    p, n = s.place("rear", 0.590, 0.640)
    left.extend(kit.small_lamp(p, unit(n + (0, 0, -0.8)), 0.034, "tail", (1.0, 1.75), stand=0.030, segments=24))
    # The falling line: from the headlamp down over the door to the rear arch, in three strips with pointed ends at the lamp and the wheel.
    line = flowing([(1.560, 0.742), (1.05, 0.727), (0.45, 0.662), (-0.15, 0.566), (-0.690, 0.468)])
    for ahead, behind in ((1.560, 0.578), (0.551, -0.4865), (-0.5115, -0.690)):
        piece = line[(line[:, 0] <= ahead) & (line[:, 0] >= behind)]
        c = s.curve("line", s.lift("side", piece), kit.moulding(0.018, 0.0075), 0, closed=False, cuts=False, inside=(0.7, 0.1, 0), chord=0.0010, longest=0.09)
        walked = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(c.points, axis=0), axis=1))])
        size = np.ones(len(walked))
        ends = np.array([c.points[0][2], c.points[-1][2]])
        order = walked if ends[0] > ends[1] else walked[-1] - walked  # from the front
        if ahead == 1.560:
            size = np.minimum(size, 0.12 + np.sqrt(np.clip(order / 0.16, 0, 1)))
        if behind == -0.690:
            size = np.minimum(size, 0.12 + np.sqrt(np.clip((order.max() - order) / 0.12, 0, 1)))
        left.extend(s.strip(c, np.minimum(size, 1.0)))
        for k in (0, -1):  # clips' ends closed with a cap
            if size[k] > 0.5:
                w = [s.edge(c, leg.a[0], leg.a[1])[k] for leg in c.legs] + [s.edge(c, c.legs[-1].b[0], c.legs[-1].b[1])[k]]
                left.extend(kit.sheet(w, "chrome", unit(c.points[k] - c.points[1 if k == 0 else -2])))
    p, n = s.place("side", -0.395, 0.780)
    left.extend(kit.door_handle(p, n, (0, 0, 1)))
    left.extend(kit.hinges(s, 0.548, (0.400, 0.730)))
    left.extend(kit.quarter_light(s, (0.235, 0.950), (0.190, 1.335)))
    # Two wipers, both parked to the driver's right.
    once.extend(kit.wipers(s, (0.400, 0.968), (0.225, 1.030), (0.010, 1.034)))
    once.extend(kit.wipers(s, (-0.075, 0.970), (-0.250, 1.030), (-0.460, 1.026)))
    # Grille: four level bars before the core. They follow the nose and end behind the frame.
    for y in (0.518, 0.549, 0.580, 0.611):
        x = 0.352 * np.sin(np.linspace(-1, 1, 15) * np.pi / 2)
        bar = s.lift("front", np.stack([np.abs(x), np.full_like(x, y)], -1))
        bar[:, 0] = x
        bar[:, 2] -= 0.007 + 0.022 * np.abs(x / 0.352) ** 8
        once.extend(kit.swept(bar, (0, 0, 1), (0, 1, 0), [(-0.016, -0.0050), (-0.002, -0.0078), (0.0050, -0.0062), (0.0082, 0.0), (0.0050, 0.0062), (-0.002, 0.0078), (-0.016, 0.0050)], "chrome", caps=False))
    once.extend(kit.plate([(-0.355, 0.450, 1.688), (0.355, 0.450, 1.688), (0.355, 0.668, 1.688), (-0.355, 0.668, 1.688)], "radiator", (0, 0, 1), (0.0, 0.0, 1.0, 1.0)))
    for x in (-0.115, 0.115):  # two uprights hold the bars
        q = s.lift("front", [(abs(x), 0.498), (abs(x), 0.634)])
        q[:, 0], q[:, 2] = x, q[:, 2] - 0.022
        once.extend(kit.swept(q, (0, 0, 1), (1, 0, 0), [(-0.010, 0.0045), (0.004, 0.0035), (0.004, -0.0035), (-0.010, -0.0045)][::-1], "chrome", caps=False))
    # Down the middle of the bonnet: a bright spear that begins as a rounded head over the bonnet's lip and ends before the screen.
    z = np.concatenate([np.linspace(1.705, 1.66, 6), np.linspace(1.63, 0.925, 22)])
    crown = s.lift("top", np.stack([np.zeros_like(z), z], -1))
    once.extend(kit.spear(crown, f.normal(crown), 0.026, 0.0125, tail=0.30))
    # Bumpers with their horns, irons and bolts.
    for ahead, y, off, reach in ((True, 0.385, 0.062, 1.500), (False, 0.400, 0.060, -1.500)):
        blade, path = kit.bumper(s, ahead, y, off, reach)
        once.extend(blade)
        sign = 1 if ahead else -1
        at = np.array([np.interp(0.31, path[:, 0], path[:, k]) for k in range(3)])
        left.extend(kit.overrider(at + (0, 0.002, sign * 0.010), sign))
        for x, dy in ((0.44, 0.0), (0.20 if not ahead else 0.255, 0.0)):
            q = np.array([np.interp(x, path[:, 0], path[:, k]) for k in range(3)])
            left.extend(kit.dome(q + (0, dy, sign * 0.0262), (0.12 * (x > 0.4), 0, sign), 0.0085))
        left.extend(kit.rod([at + (0.06, 0.0, -sign * 0.012), at + (0.05, -0.006, -sign * 0.085), at + (0.03, -0.012, -sign * 0.170)], 0.013, "black", 8, caps=False))
        if ahead:
            once.extend(kit.on_bumper(path, y, "plate0"))
    # The rear plate, its lamp, the boot's handle.
    p, n = s.place("rear", 0.0, 0.612)
    once.extend(kit.lens_plate(p + n * 0.012, n, (0, 1, 0), "plate0"))
    p, n = s.place("rear", 0.0, 0.705)
    once.extend(kit.plate_lamp(p, n))
    p, n = s.place("rear", 0.0, 0.532)
    once.extend(kit.door_handle(p, n, (1, 0, 0), length=0.085))
    once.extend(kit.tail_pipe((-0.34, 0.215, -1.30), (-0.34, 0.205, -1.745), 0.0155))
    p, n = s.place("front", 0.0, 0.712)  # a round badge of nobody's, over the mouth
    once.extend(kit.badge(p, n))
    once.extend(kit.mirror(s, 0.425, 0.905))
    # Two hinges over the boot's upper gap, the fuel cap on the right rear wing, air for the cabin before the screen.
    p, n = s.place("near", 0.250, 0.905, -1.498)
    left.extend(kit.lid_hinge(p, n, np.cross(n, (1.0, 0, 0))))
    p, n = s.place("near", 0.640, 0.800, -1.250)
    once.extend(kit.filler_cap(p * (-1, 1, 1), n * (-1, 1, 1)))
    for x in np.linspace(-0.105, 0.105, 8):
        q = s.lift("top", [(abs(x), 0.843), (abs(x), 0.812)])
        q[:, 0] = x
        once.extend(kit.swept(q, (1, 0, 0), (0, 1, 0), [(0.0085, -0.001), (0.0070, 0.0035), (-0.0070, 0.0035), (-0.0085, -0.001)], "chrome"))
    # Under it all: floor pan and wheel arches.
    pan = [(-0.60, -1.36), (-0.40, -1.62), (0.40, -1.62), (0.60, -1.36), (0.62, 1.34), (0.38, 1.58), (-0.38, 1.58), (-0.62, 1.34)]
    for y, way in ((0.268, -1), (0.271, 1)):
        once.extend(kit.sheet([(x, y, z) for x, z in pan], "black", (0, way, 0)))
    for z in (FRONT, REAR):
        left.extend(kit.wheel_well(0.36, 0.735, AXLE + 0.012, z, 0.384, segments=20))
    return left, once


def cabin() -> tuple[Faces, Faces]:
    """Dashboard, wheel, two front seats and a bench, plain but all there: the windows are clear."""
    left, once = Faces(), Faces()
    once.extend(kit.sheet([(-0.62, 0.300, -1.14), (-0.62, 0.300, 0.62), (0.62, 0.300, 0.62), (0.62, 0.300, -1.14)], "mat", (0, 1, 0)))
    once.extend(kit.sheet([(-0.62, 0.300, 0.61), (0.62, 0.300, 0.61), (0.56, 0.80, 0.62), (-0.56, 0.80, 0.62)], "black", (0, 0, -1)))
    once.extend(kit.dashboard(0.520, 0.570, 0.930, 0.170, 0.150, 0.42, 0.29))
    once.extend(kit.steering_wheel((0.29, 0.885, 0.300), (0, 0.50, -0.86), 0.195))
    once.extend(kit.inside_mirror((0.0, 1.305, 0.335)))
    left.extend(kit.sun_visor((0.205, 1.352, 0.245), 0.27))
    once.extend(kit.rod([(0.0, 0.29, 0.22), (0.02, 0.58, 0.12)], 0.007, "chrome", 8))
    left.extend(kit.cushion((0.300, 0.465, -0.030), (0.52, 0.17, 0.50), "seat", 0.025))
    left.extend(kit.cushion((0.300, 0.800, -0.335), (0.50, 0.12, 0.62), "seat", 0.030, kit.pitched(76)))
    once.extend(kit.cushion((0, 0.485, -0.790), (1.04, 0.18, 0.48), "seat", 0.025))
    once.extend(kit.cushion((0, 0.755, -1.030), (0.96, 0.12, 0.56), "seat", 0.030, kit.pitched(72)))
    once.extend(kit.sheet([(-0.48, 0.955, -1.09), (0.48, 0.955, -1.09), (0.38, 0.960, -1.255), (-0.38, 0.960, -1.255)], "cloth", (0, 1, 0)))
    return left, once


def build() -> None:
    shell, half = skin()
    left, once = fittings(shell)
    inside, furniture = cabin()
    half.extend(left).extend(lining()).extend(inside)
    whole = Faces().extend(half).extend(half.mirrored()).extend(once).extend(furniture)
    wheel = kit.wheel(RADIUS, 0.140, RIM)
    # A night's snow: thick on the roof, thinner on the sloping lids, slipped off the glass.
    snow = kit.night_of_snow(body(), CHART, shell,
        ((0.0, -0.36), (0.530, 0.660), 0.075, 3.4, ((3, 0.018, 0.4), (5, 0.012, 2.0), (8, 0.010, 1.0))),
        ((0.0, 1.225), (0.650, 0.385), 0.046, 3.6, ((2, 0.020, 1.2), (5, 0.030, 0.3), (7, 0.020, 2.2), (11, 0.012, 1.1))),
        ((0.0, -1.590), (0.500, 0.120), 0.032, 2.8, ((3, 0.05, 0.8), (6, 0.03, 0.2))))
    skis = ((-0.27, 2.00, "redLacquer", 0.010), (-0.18, 2.00, "redLacquer", -0.006), (0.15, 1.90, "honey", 0.008), (0.24, 1.90, "honey", -0.012))
    kit.states(__file__, "RoundSaloon", whole, kit.set_of_wheels((FRONT, REAR), (TRACK, TRACK), AXLE, wheel), wheel, snow,
        lambda b, paint: kit.ski_rack(b, shell, paint, (0.02, -0.72), 1.420, 0.62, skis))


if __name__ == "__main__":
    build()
