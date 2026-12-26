"""The 1950s lift kit at the quality bar (#2147): lattice towers, sheave trains, bullwheels, chairs.

Everything draws from one trim sheet, TrimLift, so a tower or a chair is one material and one draw
call however many parts it has. Conventions (Assets/Models/Lifts/README.md) are unchanged: metres,
+Y up, the line along +Z, a tower's pivot at its foot, a carrier's at the grip on the rope, a
station's at the foot of the bullwheel's axis.

Forms follow the Hirschegg (1952), Mittelberg (1956), Rosshuette (1965) and Niederhorn chairlifts
in OloEditor/KestrelProject/docs/content/reference/.
"""

from __future__ import annotations

import math

from kestrel_art import Builder

GREEN, WORN, GREY, CREAM = "TrimLift:green", "TrimLift:greenWorn", "TrimLift:grey", "TrimLift:cream"
ZINC, STEEL, RUBBER, CONCRETE, WHITE, RED = (f"TrimLift:{n}" for n in ("zinc", "steel", "rubber", "concrete", "white", "red"))
SLATS = ("TrimLift:slat0", "TrimLift:slat1")


def angle(size: float, thick: float, flip: bool = False):
    """An equal-leg angle section, its heel at the origin."""
    p = [(0, 0), (size, 0), (size, thick), (thick, thick), (thick, size), (0, size)]
    return [(-x, y) for x, y in reversed(p)] if flip else p


def channel(height: float, flange: float, thick: float, flip: bool = False):
    """A channel section standing on its web, open to +across (or -across with `flip`)."""
    h = height / 2
    p = [(0, -h), (flange, -h), (flange, -h + thick), (thick, -h + thick), (thick, h - thick), (flange, h - thick), (flange, h), (0, h)]
    return [(-x, y) for x, y in reversed(p)] if flip else p


def i_beam(height: float, width: float, web: float, flange: float):
    h, w, t = height / 2, width / 2, web / 2
    return [(-w, -h), (w, -h), (w, -h + flange), (t, -h + flange), (t, h - flange), (w, h - flange), (w, h), (-w, h), (-w, h - flange), (-t, h - flange), (-t, -h + flange), (-w, -h + flange)]


def bolt(b: Builder, at, normal, size: float = 0.016, material: str = ZINC, height: float = 0.012):
    """A hexagonal bolt head."""
    n = b.direction(normal).normalized()
    p = b.world(at)
    b._stack.append((b._stack[0][0], b._stack[0][1]))
    b.tube(p, p + n * height, size, material, sides=6)
    b._stack.pop()


# How far below its pivot's ground a part reaches, because the game levels nothing. A single chair's tower may stand on
# ground up to 70 % and its feet reach 1.2 m out, 1.7 m over the corner. A station has no slope limit; this carries its
# farthest corner on ground up to about 30 %.
TOWER_FOUNDATION = 1.3
STATION_FOUNDATION = 2.1


def cast(b: Builder, center, size, bevel: float = 0.03, material: str = CONCRETE):
    """A cast block, cut into pieces no larger than the concrete strip on the sheet is wide (0.25 m): stretched over a whole block that strip smears
    into streaks. The upper courses show, what is under the ground is one piece. Its upper edges and corners are chamfered, its foot is open."""
    from kestrel_art import from_blender

    (cx, cy, cz), (w, h, d) = center, size
    y1, y0, hx, hz, e = cy + h / 2, cy - h / 2, w / 2, d / 2, min(bevel, w / 4, d / 4, h / 3)
    step = 0.24

    def face(points, out):
        f = b.poly(points, material)
        f.normal_update()
        if from_blender(f.normal).dot(b.direction(out)) < 0:
            f.normal_flip()

    # The top, in strips along its longer side, with the chamfer round it.
    ix, iz = hx - e, hz - e
    along_x = w >= d
    n = max(1, math.ceil(2 * (iz if along_x else ix) / step))
    for i in range(n):
        p, q = -1 + 2 * i / n, -1 + 2 * (i + 1) / n
        ring = [(-ix, p * iz), (ix, p * iz), (ix, q * iz), (-ix, q * iz)] if along_x else [(p * ix, -iz), (q * ix, -iz), (q * ix, iz), (p * ix, iz)]
        face([(cx + px, y1, cz + pz) for px, pz in ring], (0, 1, 0))
    rows = [y1 - e]
    while rows[-1] - y0 > step and len(rows) < 5:
        rows.append(rows[-1] - step)
    if rows[-1] - y0 > 0.02:
        rows.append(y0)
    plan = [(-ix, -hz), (ix, -hz), (hx, -iz), (hx, iz), (ix, hz), (-ix, hz), (-hx, iz), (-hx, -iz)]
    top = [(-ix, -iz), (ix, -iz), (ix, -iz), (ix, iz), (ix, iz), (-ix, iz), (-ix, iz), (-ix, -iz)]
    for i in range(8):
        j = (i + 1) % 8
        (ax, az), (bx, bz) = plan[i], plan[j]
        out = ((ax + bx) / 2 / hx, 0.0, (az + bz) / 2 / hz)
        ring = [(cx + ax, y1 - e, cz + az), (cx + bx, y1 - e, cz + bz), (cx + top[j][0], y1, cz + top[j][1]), (cx + top[i][0], y1, cz + top[i][1])]
        face(ring if math.dist(ring[2], ring[3]) > 1e-6 else ring[:3], (out[0], 1.0, out[2]))
        cuts = max(1, math.ceil(math.dist(plan[i], plan[j]) / 1.9))  # the strip repeats every two metres
        for hi, lo in zip(rows, rows[1:]):
            for c in range(cuts):
                s, u = c / cuts, (c + 1) / cuts
                p, q = (ax + (bx - ax) * s, az + (bz - az) * s), (ax + (bx - ax) * u, az + (bz - az) * u)
                face([(cx + p[0], hi, cz + p[1]), (cx + q[0], hi, cz + q[1]), (cx + q[0], lo, cz + q[1]), (cx + p[0], lo, cz + p[1])], out)


def footing(b: Builder, x: float, z: float, size: float, top: float, depth: float = TOWER_FOUNDATION):
    """A cast pad: chamfered above ground, reaching deep enough for the slopes a tower may stand on."""
    cast(b, (x, (top - depth) / 2, z), (size, top + depth, size), 0.035)


def lattice_mast(b: Builder, half: float, foot: float, top: float, panels: int, leg: float = 0.085, brace: float = 0.05, material: str = GREEN):
    """A square mast of four angles, laced with single diagonals and gusseted at every node."""
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * half, foot, sz * half), (sx * half, top, sz * half), angle(leg, 0.010, flip=sx * sz > 0), material, up=(0, 0, -sz))
    step = (top - foot) / panels
    for side in range(4):
        with b.push((0, 0, 0), side * 90):
            z = half + 0.004
            inner = half - 0.012
            for p in range(panels):
                y0, y1 = foot + p * step, foot + (p + 1) * step
                a, c = ((-inner, y0 + 0.05, z), (inner, y1 - 0.05, z)) if (p + side) % 2 == 0 else ((inner, y0 + 0.05, z), (-inner, y1 - 0.05, z))
                b.section(a, c, angle(brace, 0.007), material, up=(0, 0, 1))
                b.section((-inner, y1 - 0.02, z), (inner, y1 - 0.02, z), angle(brace, 0.007), material, up=(0, 0, 1))
                if side % 2 == 0:
                    for sx in (-1, 1):
                        x = sx * (half - 0.055)
                        b.plate([(x - 0.075, y1 - 0.115, z - 0.002), (x + 0.075, y1 - 0.115, z - 0.002), (x + 0.075, y1 + 0.055, z - 0.002), (x - 0.075, y1 + 0.055, z - 0.002)], (0, 0, 1), 0.008, material)


def outrigger(b: Builder, half: float, spread: float, foot: float, joint: float, material: str = GREEN):
    """Four raking legs that brace the mast's lower half, tied to each other and to the mast."""
    for sx in (-1, 1):
        for sz in (-1, 1):
            a, c = (sx * spread, foot, sz * spread), (sx * half, joint, sz * half)
            b.section(a, c, angle(0.075, 0.009, flip=sx * sz > 0), material, up=(0, 0, -sz))
            b.box((sx * spread, foot + 0.008, sz * spread), (0.24, 0.016, 0.24), material, bevel=0.003)
            for bx, bz in ((-0.08, -0.08), (0.08, -0.08), (-0.08, 0.08), (0.08, 0.08)):
                b.tube((sx * spread + bx, foot + 0.016, sz * spread + bz), (sx * spread + bx, foot + 0.05, sz * spread + bz), 0.013, ZINC, sides=6)
    for t in (0.36, 0.70):
        y = foot + (joint - foot) * t
        r = spread + (half - spread) * t
        for side in range(4):
            with b.push((0, 0, 0), side * 90):
                b.section((-r, y, r), (r, y, r), angle(0.05, 0.007), material, up=(0, 0, -1))


def ladder(b: Builder, x: float, z: float, foot: float, top: float, width: float = 0.34, material: str = ZINC):
    for side in (-1, 1):
        b.box((x + side * width / 2, (foot + top) / 2, z), (0.012, top - foot, 0.045), material)
    n = int((top - foot) / 0.30)
    for k in range(n):
        y = foot + 0.18 + k * 0.30
        b.tube((x - width / 2, y, z), (x + width / 2, y, z), 0.010, material, sides=5, caps=False)
    for y in (foot + 0.9, (foot + top) / 2, top - 0.5):
        for side in (-1, 1):
            b.box((x + side * width / 2, y, z + 0.07), (0.012, 0.03, 0.14), material)


def sheave(b: Builder, center, radius: float = 0.205, spokes: int = 5, segments: int = 22):
    """A cast sheave turning about X: rubber-lined groove between two flanges, tapered spokes, greased hub."""
    r = radius
    b.lathe(center, (1, 0, 0), [(r + 0.022, -0.044), (r + 0.022, -0.034), (r, -0.017), (r, 0.017), (r + 0.022, 0.034), (r + 0.022, 0.044), (r - 0.045, 0.040), (r - 0.045, -0.040), (r + 0.022, -0.044)],
            [GREY, RUBBER, RUBBER, RUBBER, GREY, GREY, GREY, GREY], segments=segments)
    cx, cy, cz = center
    for k in range(spokes):
        a = math.tau * (k + 0.3) / spokes
        d = (0, math.cos(a), math.sin(a))
        b.beam((cx, cy + d[1] * 0.03, cz + d[2] * 0.03), (cx, cy + d[1] * (r - 0.035), cz + d[2] * (r - 0.035)), 0.045, 0.026, GREY, up=(1, 0, 0))
    b.tube((cx - 0.055, cy, cz), (cx + 0.055, cy, cz), 0.045, GREY, sides=10)
    b.tube((cx + 0.055, cy, cz), (cx + 0.075, cy, cz), 0.022, ZINC, sides=6)


def rocker(b: Builder, x: float, y: float, z0: float, z1: float, pivot: tuple[float, float], gap: float, material: str = GREEN):
    """Two shaped side plates between the axles at z0 and z1 (height y), deepest at the pivot (z, y)."""
    pz, py = pivot
    for side in (-1, 1):
        px = x + side * gap
        outline = [(px, y - 0.045, z0 - 0.03), (px, y - 0.045, z0 + 0.045), (px, py - 0.055, pz - 0.06), (px, py - 0.055, pz + 0.06), (px, y - 0.045, z1 - 0.045), (px, y - 0.045, z1 + 0.03),
                   (px, y + 0.04, z1 + 0.055), (px, y + 0.05, pz), (px, y + 0.04, z0 - 0.055)]
        b.plate(outline, (side, 0, 0), 0.010, material)


def sheave_train(b: Builder, x: float, rope_y: float, pin_y: float, pitch: float = 0.52, radius: float = 0.205, material: str = GREEN):
    """Four sheaves on two bogies under one main beam: every wheel shares the load wherever the rope bends.

    The rope rests at (x, rope_y, 0); the main pin is at height pin_y.
    """
    axle = rope_y - radius
    bogie_y = pin_y + 0.10
    out = math.copysign(1, x)
    for sz in (-1, 1):
        mid = sz * pitch
        for k in (-0.5, 0.5):
            sheave(b, (x, axle, mid + k * pitch), radius)
        rocker(b, x, axle, mid - pitch / 2, mid + pitch / 2, (mid, bogie_y), 0.060, material)
        b.tube((x - 0.085, bogie_y, mid), (x + 0.085, bogie_y, mid), 0.024, ZINC, sides=8)
        # The rope catcher: a bent bar outside each bogie, which holds a rope that jumps the flange.
        px = x + out * 0.10  # inside the single chair's hanger, which goes straight down 0.155 m outside the rope
        b.pipe([(x + out * 0.065, axle - 0.02, mid - 0.06), (px, axle - 0.02, mid - 0.06), (px, rope_y - 0.075, mid - 0.2), (px, rope_y - 0.075, mid + 0.2), (px, axle - 0.02, mid + 0.06), (x + out * 0.065, axle - 0.02, mid + 0.06)], 0.010, ZINC, sides=5, bend=0.04, steps=1)
    rocker(b, x, bogie_y, -pitch, pitch, (0.0, pin_y), 0.082, material)


def crossarm(b: Builder, half: float, gauge: float, rope_y: float, pin_y: float, material: str = GREEN):
    """The tower head: two channels back to back, knee braces off the mast, a sheave train at each end."""
    reach = gauge / 2 - 0.13
    for sz in (-1, 1):
        b.section((-reach, pin_y, sz * 0.10), (reach, pin_y, sz * 0.10), channel(0.18, 0.065, 0.011, flip=sz < 0), material)
        for sx in (-1, 1):
            b.section((sx * (half + 0.01), pin_y - 0.92, sz * (half - 0.02)), (sx * (reach - 0.10), pin_y - 0.085, sz * 0.12), angle(0.065, 0.009), material, up=(0, 0, 1))
    for sz in (-1, 1):
        b.section((-half - 0.04, pin_y - 0.13, sz * half), (half + 0.04, pin_y - 0.13, sz * half), channel(0.12, 0.05, 0.009, flip=sz > 0), material)
    for sx in (-1, 1):
        x = sx * reach
        b.box((x, pin_y, 0), (0.016, 0.24, 0.30), material, bevel=0.003)
        for sy in (-0.07, 0.07):
            for sz in (-0.10, 0.10):
                bolt(b, (x + sx * 0.008, pin_y + sy, sz), (sx, 0, 0), 0.014)
        b.tube((sx * (reach - 0.25), pin_y, 0), (sx * (gauge / 2 + 0.105), pin_y, 0), 0.036, ZINC, sides=12)
        sheave_train(b, sx * gauge / 2, rope_y, pin_y, material=material)
        # The telephone line that ran beside every chairlift, on its two porcelain bells.
        ix = sx * 0.62
        b.tube((ix, pin_y + 0.08, 0.13), (ix, pin_y + 0.36, 0.13), 0.011, ZINC, sides=6)
        b.lathe((ix, pin_y + 0.34, 0.13), (0, 1, 0), [(0.0, -0.01), (0.040, -0.005), (0.032, 0.035), (0.040, 0.05), (0.026, 0.078), (0.031, 0.095), (0.0, 0.108)], WHITE, segments=10)


def tower_plates(b: Builder, y: float, z: float):
    """The tower's number and the high-voltage warning, on the face a climber meets."""
    with b.push((0, 0, z), 180):
        for name, y0, w, h in (("plate", y, 0.40, 0.20), ("danger", y - 0.30, 0.28, 0.14)):
            b.picture(-w / 2, y0, w, h, 0.0, 0.006, f"TrimLift:{name}", ZINC, margin=0.005, chamfer=0.001)


def _loft(b: Builder, rings, material: str):
    """A closed skin over rings of points, all with the same count: what is cast tapers and bulges as no tube or beam does."""
    from kestrel_art import to_blender

    verts = [[b.bm.verts.new(to_blender(b.world(p))) for p in ring] for ring in rings]
    n = len(verts[0])
    faces = [b.bm.faces.new([m[k], m[(k + 1) % n], o[(k + 1) % n], o[k]]) for m, o in zip(verts, verts[1:]) for k in range(n)]
    b._paint(faces, material, True)
    b._wrap(faces, verts, [math.dist(rings[0][0], ring[0]) for ring in rings], material, max(math.dist(p, rings[0][0]) for p in rings[0]) / 2)
    import bmesh

    ends = [b.bm.faces.new(list(reversed(verts[0]))), b.bm.faces.new(verts[-1])]
    b._paint(ends, material)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces + ends)


def bullwheel(b: Builder, height: float, radius: float, spokes: int = 8, material: str = GREY):
    """The cast bullwheel: a deep groove lined with rubber in which the rope lies, tapering ribbed arms, a hub bolted to the shaft's flange.

    `radius` is where the middle of the rope runs. What turns stays within 0.21 m of the wheel's plane."""
    r, y = radius, height
    b.lathe((0, y, 0), (0, 1, 0), [(r - 0.082, -0.058), (r + 0.030, -0.060), (r + 0.045, -0.052), (r + 0.046, -0.042), (r + 0.010, -0.0185), (r - 0.0128, -0.012), (r - 0.0128, 0.012), (r + 0.010, 0.0185), (r + 0.046, 0.042), (r + 0.045, 0.052), (r + 0.030, 0.060), (r - 0.082, 0.058), (r - 0.092, 0.046), (r - 0.070, 0.026), (r - 0.070, -0.026), (r - 0.092, -0.046), (r - 0.082, -0.058)],
            [material, material, material, material, RUBBER, RUBBER, RUBBER, material, material, material, material, material, material, material, material, material], segments=72)
    hub = 0.150
    for k in range(spokes):
        a = math.tau * (k + 0.5) / spokes
        c, s = math.cos(a), math.sin(a)
        rows = [(hub - 0.02, 0.080, 0.040), (hub + 0.07, 0.062, 0.034), (r * 0.42, 0.052, 0.028), (r * 0.72, 0.044, 0.024), (r - 0.19, 0.043, 0.023), (r - 0.115, 0.055, 0.028), (r - 0.066, 0.085, 0.040)]
        rings = []
        for d, w, h in rows:
            ring = []
            for q in range(12):
                g = math.tau * q / 12
                across, up = w * math.copysign(abs(math.cos(g)) ** 0.8, math.cos(g)), h * math.copysign(abs(math.sin(g)) ** 0.8, math.sin(g))
                ring.append((c * d - s * across, y + up, s * d + c * across))
            rings.append(ring)
        _loft(b, rings, material)
        for side in (-1, 1):  # the rib along each arm
            at = lambda d, up: (c * d - s * 0.008, y + side * up, s * d + c * 0.008)  # noqa: E731
            b.plate([at(hub + 0.01, 0.026), at(r - 0.075, 0.018), at(r - 0.075, 0.054), at(r - 0.27, 0.046), at(hub + 0.14, 0.070), at(hub + 0.01, 0.112)], (-s, 0, c), 0.016, material, bevel=0.003)
    b.lathe((0, y, 0), (0, 1, 0), [(0.0, -0.205), (0.105, -0.205), (0.118, -0.190), (0.122, -0.140), (hub, -0.120), (hub + 0.006, -0.105), (hub - 0.004, -0.050), (hub - 0.004, 0.050), (hub + 0.006, 0.096), (hub, 0.110), (0.116, 0.114), (0.113, 0.104), (0.0, 0.104)], material, segments=40)
    for k in range(8):
        a = math.tau * (k + 0.25) / 8
        px, pz = math.cos(a) * 0.131, math.sin(a) * 0.131
        b.tube((px, y + 0.108, pz), (px, y + 0.116, pz), 0.021, ZINC, sides=12)
        b.tube((px, y + 0.116, pz), (px, y + 0.133, pz), 0.0145, ZINC, sides=6)
        b.tube((px, y + 0.133, pz), (px, y + 0.142, pz), 0.0085, ZINC, sides=8)
    b.lathe((0, y + 0.100, 0), (0, 1, 0), [(0.088, 0.0), (0.088, 0.060), (0.080, 0.080), (0.045, 0.094), (0.0, 0.096)], material, segments=28)  # the cap over the shaft's end
    b.tube((0.030, y + 0.190, 0), (0.030, y + 0.206, 0), 0.008, ZINC, sides=8)


def chair(b: Builder):
    """The Hirschegg chair of 1952: a grip, a slim sleeve, and two tubes that pass behind the rider.

    One tube hangs straight, the other swings across in an S so the seat hangs under the rope. The
    front stays open: the rider sits down as the chair comes from behind. Travel is towards -Z,
    the side away from the towers is -X, and the seat is where the game seats its skiers.
    """
    out = -0.155  # the hanger passes outside the sheaves
    b.box((-0.005, -0.012, 0), (0.066, 0.092, 0.20), GREY, bevel=0.016)
    for sz in (-1, 1):  # the jaws taper so the sheaves run onto the grip without a knock
        b.beam((0, 0.0, sz * 0.09), (0, 0.004, sz * 0.19), 0.060, 0.046, GREY, bevel=0.012)
    b.tube((-0.02, -0.012, 0.0), (out - 0.045, -0.030, 0.0), 0.024, GREY, sides=10)
    for sz in (-0.055, 0.055):
        b.tube((0.026, -0.022, sz), (0.054, -0.022, sz), 0.017, ZINC, sides=6)
    b.lathe((out, -0.03, 0.0), (-1, 0, 0), [(0.0, -0.036), (0.045, -0.034), (0.050, 0.0), (0.045, 0.034), (0.0, 0.036)], GREY, segments=12)

    # Behind the rider: y down the hanger -> z back, a straight rake.
    back = lambda y: 0.02 + (-y - 0.05) * 0.348  # noqa: E731
    b.tube((out, -0.06, back(-0.06)), (out - 0.002, -0.58, back(-0.58)), 0.040, GREEN, sides=12)
    b.tube((out, -0.58, back(-0.58)), (out, -0.61, back(-0.61)), 0.046, ZINC, sides=12)
    wide = 0.232
    seat_y, tail = -1.925, 0.585
    side_a = [(out - 0.018, -0.55, back(-0.55)), (-wide, -1.15, back(-1.15)), (-wide, -1.62, back(-1.62)), (-wide, seat_y - 0.05, tail), (-wide, seat_y - 0.035, 0.10)]
    side_b = [(out + 0.018, -0.55, back(-0.55)), (out + 0.025, -0.68, back(-0.68)), (wide, -0.98, back(-0.98)), (wide, -1.62, back(-1.62)), (wide, seat_y - 0.05, tail), (wide, seat_y - 0.035, 0.10)]
    for path in (side_a, side_b):
        b.pipe(path, 0.0155, CREAM, sides=8, bend=0.13, steps=3)
        x = path[-1][0]
        b.tube((x, -1.13, back(-1.13)), (x, -1.52, back(-1.52)), 0.0215, GREEN, sides=8)
    b.tube((-wide, -1.02, back(-1.02)), (wide, -1.02, back(-1.02)), 0.0125, CREAM, sides=7, caps=False)
    with b.push((0.02, -1.085, back(-1.085) - 0.015), 180):
        b.picture(-0.08, -0.045, 0.16, 0.09, 0.0, 0.006, "TrimLift:plate", ZINC, margin=0.005, chamfer=0.001)
    b.tube((-wide, seat_y - 0.035, 0.115), (wide, seat_y - 0.035, 0.115), 0.0155, CREAM, sides=8, caps=False)
    # Six seat slats, dished, and three across the back.
    for k in range(6):
        z = 0.125 + k * 0.077
        dip = 0.016 * math.sin(math.pi * k / 5)
        b.box((0, seat_y - 0.008 - dip, z), (2 * wide + 0.035, 0.020, 0.066), SLATS[k % 2], bevel=0.005)
    for k in range(3):
        y = -1.70 + k * 0.105
        with b.push((0, y, back(y) - 0.026)):
            b.box((0, 0, 0), (2 * wide + 0.03, 0.082, 0.018), SLATS[(k + 1) % 2], bevel=0.005)
    # The loop armrests, bowed out as in the photograph.
    for side in (-1, 1):
        x = side * wide
        b.pipe([(x, -1.60, back(-1.60)), (x + side * 0.045, -1.60, 0.30), (x + side * 0.050, -1.615, 0.02), (x + side * 0.045, -1.80, 0.00), (x + side * 0.01, seat_y - 0.03, 0.16)], 0.0125, CREAM, sides=7, bend=0.085, steps=3)


def railing(b: Builder, points, height: float = 1.0, material: str = GREEN):
    """A two-rail tube fence through `points` (each on its own ground height): cast tees where tubes meet, its hand rail bent round the corners."""
    top = [(x, y + height, z) for x, y, z in points]
    b.pipe(top, 0.0215, material, sides=10, bend=0.06, steps=3)
    for (xa, ya, za), (xb, yb, zb) in zip(points, points[1:]):
        b.tube((xa, ya + height * 0.52, za), (xb, yb + height * 0.52, zb), 0.0150, material, sides=8, caps=False)
    for k, (x, y, z) in enumerate(points):
        end = k in (0, len(points) - 1)
        b.tube((x, y, z), (x, y + height - (0.0 if end else 0.004), z), 0.0205, material, sides=10)
        b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.0), (0.066, 0.0), (0.066, 0.010), (0.034, 0.016), (0.030, 0.052), (0.021, 0.056)], material, segments=12)
        b.lathe((x, y + height * 0.52, z), (0, 1, 0), [(0.0215, -0.032), (0.0280, -0.026), (0.0280, 0.026), (0.0215, 0.032)], material, segments=12)
        b.lathe((x, y + height, z), (0, 1, 0), [(0.0215, -0.050), (0.0280, -0.044), (0.0285, 0.0), (0.0240, 0.020), (0.0, 0.028)], material, segments=12)


def deck(b: Builder, x0: float, x1: float, z0: float, z1: float, top: float, planks: int, tones, along: str = "x", ground: float = STATION_FOUNDATION):
    """A plank platform on two bearers and posts that reach `ground` below the pivot's level. No two planks lie quite alike, all are nailed."""
    def odd(k: int, n: float) -> float:
        return math.sin(k * 12.9898 + n * 78.233 + x0 * 3.1) * 43758.5453 % 1.0 - 0.5

    for k in range(planks):
        step = ((z1 - z0) if along == "x" else (x1 - x0)) / planks
        lift_, short, turn = 0.006 * odd(k, 1.0), 0.030 + 0.030 * (odd(k, 2.0) + 0.5), 0.5 * odd(k, 3.0)
        tone = tones[(k * 7 + k // 3) % len(tones)]
        if along == "x":
            at, size = ((x0 + x1) / 2 + 0.02 * odd(k, 4.0), top - 0.022 + lift_, z0 + step * (k + 0.5)), (x1 - x0 - short, 0.044, step - 0.012 - 0.006 * (odd(k, 5.0) + 0.5))
        else:
            at, size = (x0 + step * (k + 0.5), top - 0.022 + lift_, (z0 + z1) / 2 + 0.02 * odd(k, 4.0)), (step - 0.012 - 0.006 * (odd(k, 5.0) + 0.5), 0.044, z1 - z0 - short)
        b.box(at, size, tone, yaw=turn if along == "x" else -turn, bevel=0.007)
        for x in (x0 + 0.18, x1 - 0.18):
            for off in (-0.028, 0.028):
                nx, nz = (x + off * 0.6, at[2] + off) if along == "x" else (at[0] + off, (z0 if x == x0 + 0.18 else z1) + (0.18 if x == x0 + 0.18 else -0.18))
                b.tube((nx, top + lift_ - 0.001, nz), (nx, top + lift_ + 0.0022, nz), 0.0065, "TrimJoinery:iron", sides=6)
    for x in (x0 + 0.18, x1 - 0.18):
        b.box((x, top - 0.115, (z0 + z1) / 2), (0.11, 0.14, z1 - z0 - 0.08), "TrimTimber:hewn", bevel=0.010)
        for z in (z0 + 0.16, z1 - 0.16):
            if top > 0.25:
                b.box((x, (top - 0.14 - ground) / 2, z), (0.13, top - 0.14 + ground, 0.13), "TrimTimber:hewn", bevel=0.010)


def pedestal(b: Builder, wheel_height: float, spread_x: float, spread_z: float, foot: float, material: str = GREEN):
    """The bullwheel's stand: a bearing column in a raking four-legged frame, open enough to see the shaft."""
    top = wheel_height - 0.32
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * spread_x, foot, sz * spread_z), (sx * 0.17, top, sz * 0.17), channel(0.14, 0.06, 0.010, flip=sx * sz > 0), material, up=(0, 0, sz))
            x, z = sx * spread_x, sz * spread_z
            b.box((x, foot + 0.011, z), (0.30, 0.022, 0.30), material, bevel=0.004)
            for bx in (-0.105, 0.105):
                for bz in (-0.105, 0.105):
                    b.tube((x + bx, foot + 0.022, z + bz), (x + bx, foot + 0.028, z + bz), 0.029, ZINC, sides=14)
                    b.tube((x + bx, foot + 0.028, z + bz), (x + bx, foot + 0.050, z + bz), 0.0195, ZINC, sides=6)
                    b.tube((x + bx, foot + 0.050, z + bz), (x + bx, foot + 0.078, z + bz), 0.011, ZINC, sides=8)
            b.plate([(x - sx * 0.010, foot + 0.022, z + sz * 0.075), (x - sx * 0.010, foot + 0.022, z + sz * 0.140), (x - sx * 0.030, foot + 0.190, z + sz * 0.045), (x - sx * 0.030, foot + 0.190, z + sz * 0.020)], (1, 0, 0), 0.010, material, bevel=0.002)
    for share, size in ((0.40, 0.07), (0.74, 0.055)):
        mid = foot + (top - foot) * share
        rx, rz = spread_x + (0.17 - spread_x) * share, spread_z + (0.17 - spread_z) * share
        for sz in (-1, 1):
            b.section((-rx, mid, sz * (rz + 0.004)), (rx, mid, sz * (rz + 0.004)), angle(size, 0.008), material, up=(0, 0, -sz))
            for sx in (-1, 1):
                bolt(b, (sx * (rx - 0.030), mid + size * 0.45, sz * (rz + 0.012)), (0, 0, sz), 0.012)
        for sx in (-1, 1):
            b.section((sx * (rx + 0.004), mid, -rz), (sx * (rx + 0.004), mid, rz), angle(size, 0.008), material, up=(-sx, 0, 0))
            for sz in (-1, 1):
                bolt(b, (sx * (rx + 0.012), mid + size * 0.45, sz * (rz - 0.030)), (sx, 0, 0), 0.012)
    b.box((0, top + 0.012, 0), (0.54, 0.026, 0.54), material, bevel=0.004)
    b.lathe((0, top + 0.025, 0), (0, 1, 0), [(0.215, 0.0), (0.215, 0.024), (0.150, 0.030), (0.138, 0.050), (0.132, 0.062), (0.0, 0.062)], GREY, segments=36)
    for k in range(8):
        a = math.tau * (k + 0.5) / 8
        bolt(b, (math.cos(a) * 0.183, top + 0.049, math.sin(a) * 0.183), (0, 1, 0), 0.013)
    b.lathe((0, top, 0), (0, -1, 0), [(0.140, 0.0), (0.140, 0.020), (0.105, 0.030), (0.092, 0.150), (0.060, 0.160)], GREY, segments=28)
    b.tube((0, foot + 0.55, 0), (0, top, 0), 0.055, STEEL, sides=20)


def signal_post(b: Builder, x: float, y: float, z: float):
    """The attendant's stop button box, a bell and a red lamp on one post."""
    b.tube((x, y, z), (x, y + 2.15, z), 0.030, GREY, sides=16)
    b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.0), (0.080, 0.0), (0.080, 0.012), (0.042, 0.020), (0.036, 0.070), (0.030, 0.074)], GREY, segments=20)
    b.box((x, y + 1.25, z + 0.055), (0.17, 0.26, 0.09), GREY, bevel=0.014)
    b.box((x, y + 1.25, z + 0.102), (0.152, 0.242, 0.008), GREY, bevel=0.003)
    for sx in (-1, 1):
        for sy in (-1, 1):
            b.tube((x + sx * 0.064, y + 1.25 + sy * 0.108, z + 0.105), (x + sx * 0.064, y + 1.25 + sy * 0.108, z + 0.109), 0.0060, ZINC, sides=8)
    b.lathe((x, y + 1.29, z + 0.105), (0, 0, 1), [(0.044, 0.0), (0.044, 0.006), (0.036, 0.008), (0.034, 0.018), (0.026, 0.028), (0.0, 0.031)], ["TrimLift:brass", "TrimLift:brass", RED, RED, RED], segments=22)
    b.pipe([(x, y + 1.13, z + 0.055), (x, y + 1.06, z + 0.055), (x, y + 1.00, z + 0.030)], 0.011, RUBBER, sides=8, bend=0.04, steps=3)
    b.lathe((x, y + 1.72, z + 0.03), (0, 0, 1), [(0.0, 0.075), (0.02, 0.072), (0.050, 0.062), (0.075, 0.042), (0.088, 0.010), (0.088, 0.0), (0.0, 0.0)], "TrimLift:brass", segments=26)
    b.lathe((x, y + 2.15, z), (0, 1, 0), [(0.05, 0.0), (0.055, 0.02), (0.048, 0.03), (0.048, 0.085), (0.043, 0.110), (0.028, 0.132), (0.0, 0.142)], [GREY, GREY, RED, RED, RED, RED], segments=22)
    for k in range(4):  # the cage round the lamp's glass
        a = math.tau * (k + 0.5) / 4
        c, s = math.cos(a), math.sin(a)
        b.pipe([(x + c * 0.056, y + 2.165, z + s * 0.056), (x + c * 0.056, y + 2.250, z + s * 0.056), (x + c * 0.020, y + 2.303, z + s * 0.020), (x, y + 2.308, z)], 0.0028, ZINC, sides=5, bend=0.03, steps=2)


# --- the double chair and the T-bar (#2150) ------------------------------------------------------
# Forms follow the double chair shown in Basel in 1952 (its lattice mast, arm struts, long sheave trains and
# the hanger between the riders) and the T-bars at Kalte Herberge and Bazoras (tube hanger, round
# spring drum, wooden shank and bar), in docs/content/reference/.


def tapered_mast(b: Builder, wide: float, narrow: float, foot: float, top: float, panels: int, leg: float = 0.10, brace: float = 0.055, material: str = GREEN):
    """A four-legged lattice mast that narrows from half width `wide` to `narrow`; its panels shorten upwards."""
    half = lambda y: wide + (narrow - wide) * (y - foot) / (top - foot)  # noqa: E731
    ratio = (narrow / wide) ** (1 / panels)
    steps = [ratio**k for k in range(panels)]
    levels = [foot]
    for s in steps:
        levels.append(levels[-1] + s * (top - foot) / sum(steps))
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * wide, foot, sz * wide), (sx * narrow, top, sz * narrow), angle(leg, 0.011, flip=sx * sz > 0), material, up=(0, 0, -sz))
            b.box((sx * wide, foot + 0.009, sz * wide), (0.30, 0.018, 0.30), material, bevel=0.003)
            for bx, bz in ((-0.10, -0.10), (0.10, -0.10), (-0.10, 0.10), (0.10, 0.10)):
                b.tube((sx * wide + bx, foot + 0.018, sz * wide + bz), (sx * wide + bx, foot + 0.06, sz * wide + bz), 0.015, ZINC, sides=6)
    for side in range(4):
        with b.push((0, 0, 0), side * 90):
            for p, (y0, y1) in enumerate(zip(levels, levels[1:])):
                h0, h1 = half(y0), half(y1)
                lean = -1 if (p + side) % 2 else 1
                a, c = (-lean * (h0 - 0.02), y0 + 0.05, h0 + 0.004), (lean * (h1 - 0.02), y1 - 0.05, h1 + 0.004)
                b.section(a, c, angle(brace, 0.007), material, up=(0, 0, 1))
                b.section((-h1 + 0.012, y1 - 0.02, h1 + 0.004), (h1 - 0.012, y1 - 0.02, h1 + 0.004), angle(brace, 0.007), material, up=(0, 0, 1))
                if side % 2 == 0:
                    for sx in (-1, 1):
                        x = sx * (h1 - 0.082)
                        b.plate([(x - 0.085, y1 - 0.13, h1 + 0.002), (x + 0.085, y1 - 0.13, h1 + 0.002), (x + 0.085, y1 + 0.06, h1 + 0.002), (x - 0.085, y1 + 0.06, h1 + 0.002)], (0, 0, 1), 0.008, material)


def link(b: Builder, x: float, a: tuple[float, float], c: tuple[float, float], pivot: tuple[float, float], gap: float, material: str = GREEN, sides=(-1, 1)):
    """`rocker` between two pins at different heights: each point is (z, y), a before c along the line. `sides`: on which sides of the wheels it has a plate."""
    for side in sides:
        px = x + side * gap
        outline = [(a[1] - 0.045, a[0] - 0.03), (a[1] - 0.045, a[0] + 0.045), (pivot[1] - 0.055, pivot[0] - 0.06), (pivot[1] - 0.055, pivot[0] + 0.06), (c[1] - 0.045, c[0] - 0.045), (c[1] - 0.045, c[0] + 0.03),
                   (c[1] + 0.045, c[0] + 0.05), (max(a[1], c[1], pivot[1]) + 0.05, pivot[0]), (a[1] + 0.045, a[0] - 0.05)]
        b.plate([(px, y, z) for y, z in outline], (side, 0, 0), 0.010, material)
    b.tube((x + min(sides[0] * (gap + 0.022), 0.0), pivot[1], pivot[0]), (x + max(sides[-1] * (gap + 0.022), 0.0), pivot[1], pivot[0]), 0.024, ZINC, sides=8)


def rope_catcher(b: Builder, x: float, rope_y: float, axle: float, mid: float, out: float, reach: float, half: float, drop: float = 0.075):
    """The bent bar outside a sheave train that holds a rope which jumps the flange, `drop` under the rope. A carrier's arm that leaves its grip low has to pass over it."""
    px = x + out * reach
    b.pipe([(x + out * 0.065, axle - 0.02, mid - 0.06), (px, axle - 0.02, mid - 0.06), (px, rope_y - drop, mid - half * 0.55), (px, rope_y - drop, mid + half * 0.55), (px, axle - 0.02, mid + 0.06), (x + out * 0.065, axle - 0.02, mid + 0.06)], 0.010, ZINC, sides=5, bend=0.04, steps=1)


def six_sheave_train(b: Builder, x: float, rope_y: float, pin_y: float, pitch: float = 0.50, radius: float = 0.205, material: str = GREEN, drop: float = 0.075):
    """Six sheaves: a bogie and a single wheel share each half, and one main beam joins the halves. `drop`: how far under the rope the rope catchers lie."""
    axle = rope_y - radius
    out = math.copysign(1, x)
    bogie, half = axle - 0.105, axle - 0.215
    for sz in (-1, 1):
        for k in (0.5, 1.5, 2.5):
            sheave(b, (x, axle, sz * k * pitch), radius, segments=20)
        # The bogie carries the outer pair, so the sub-beam's pin sits a third of the way towards it.
        ends = sorted(((sz * 1.5 * pitch, axle), (sz * 2.5 * pitch, axle)))
        link(b, x, *ends, (sz * 2.0 * pitch, bogie), 0.060, material)
        ends = sorted(((sz * 0.5 * pitch, axle), (sz * 2.0 * pitch, bogie)))
        link(b, x, *ends, (sz * 1.5 * pitch, half), 0.082, material)
        rope_catcher(b, x, rope_y, axle, sz * 1.5 * pitch, out, 0.145, 2.2 * pitch, drop)
    link(b, x, (-1.5 * pitch, half), (1.5 * pitch, half), (0.0, pin_y), 0.104, material)


def two_sheave_train(b: Builder, x: float, rope_y: float, pin_y: float, pitch: float = 0.46, radius: float = 0.19, material: str = GREEN, inner: bool = False):
    """Two sheaves on one rocker: a T-bar's rope is light and its towers stand close. `inner`: nothing of it stands outside the wheels, neither plate nor catcher."""
    axle = rope_y - radius
    for k in (-0.5, 0.5):
        sheave(b, (x, axle, k * pitch), radius)
    link(b, x, (-pitch / 2, axle), (pitch / 2, axle), (0.0, pin_y), 0.060, material, (-math.copysign(1, x),) if inner else (-1, 1))
    if not inner:
        rope_catcher(b, x, rope_y, axle, 0.0, math.copysign(1, x), 0.125, pitch)


def tower_head(b: Builder, half: float, gauge: float, rope_y: float, pin_y: float, train, depth: float, drop: float, shoulder: float, line_x: float, material: str = GREEN):
    """`crossarm` for other gauges: channels `depth` high, struts that start `drop` below the arm and meet it at
    `shoulder` of its reach, and `train(b, x, rope_y, pin_y)` at each end."""
    reach = gauge / 2 - 0.15
    s = depth / 0.18
    for sz in (-1, 1):
        b.section((-reach, pin_y, sz * 0.10), (reach, pin_y, sz * 0.10), channel(depth, 0.065 * s, 0.011, flip=sz < 0), material)
        for sx in (-1, 1):
            b.section((sx * (half + 0.01), pin_y - drop, sz * min(0.12, half)), (sx * reach * shoulder, pin_y - depth / 2, sz * 0.12), angle(0.065 * s, 0.009), material, up=(0, 0, 1))
            b.box((sx * reach * 0.55, pin_y, sz * 0.10), (0.08, depth - 0.02, 0.012), material)
    for sx in (-1, 1):
        x = sx * reach
        b.box((x, pin_y, 0), (0.016, depth + 0.06, 0.30), material, bevel=0.003)
        for sy in (-0.07, 0.07):
            for sz in (-0.10, 0.10):
                bolt(b, (x + sx * 0.008, pin_y + sy, sz), (sx, 0, 0), 0.014)
        b.tube((sx * (reach - 0.25), pin_y, 0), (sx * (gauge / 2 + 0.13), pin_y, 0), 0.036, ZINC, sides=12)
        train(b, sx * gauge / 2, rope_y, pin_y, material=material)
        # The telephone line, as on the single chair.
        ix, top = sx * line_x, pin_y + depth / 2
        b.tube((ix, top - 0.01, 0.13), (ix, top + 0.27, 0.13), 0.011, ZINC, sides=6)
        b.lathe((ix, top + 0.25, 0.13), (0, 1, 0), [(0.0, -0.01), (0.040, -0.005), (0.032, 0.035), (0.040, 0.05), (0.026, 0.078), (0.031, 0.095), (0.0, 0.108)], WHITE, segments=10)


def tube_mast(b: Builder, foot: float, top: float, radius: float, radius_top: float, material: str = GREEN):
    """A tapered tube mast on a ribbed, bolted base plate, with a bolted flange where its two lengths meet."""
    b.box((0, foot + 0.012, 0), (0.66, 0.024, 0.66), material, bevel=0.004)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.tube((sx * 0.26, foot + 0.024, sz * 0.26), (sx * 0.26, foot + 0.075, sz * 0.26), 0.017, ZINC, sides=6)
    for k in range(4):
        with b.push((0, 0, 0), 45 + 90 * k):
            b.plate([(radius - 0.01, foot + 0.022, -0.006), (0.36, foot + 0.022, -0.006), (0.36, foot + 0.05, -0.006), (radius - 0.01, foot + 0.32, -0.006)], (0, 0, 1), 0.012, material)
    b.tube((0, foot + 0.02, 0), (0, top, 0), radius, material, sides=16, radius_b=radius_top)
    at = lambda y: radius + (radius_top - radius) * (y - foot) / (top - foot)  # noqa: E731
    y = foot + (top - foot) * 0.46
    r = at(y)
    b.lathe((0, y, 0), (0, 1, 0), [(r - 0.005, -0.03), (r + 0.075, -0.03), (r + 0.080, -0.025), (r + 0.080, 0.025), (r + 0.075, 0.03), (r - 0.005, 0.03)], material, segments=16)
    for k in range(8):
        a = math.tau * (k + 0.5) / 8
        c, s = math.cos(a) * (r + 0.045), math.sin(a) * (r + 0.045)
        b.tube((c, y - 0.045, s), (c, y + 0.045, s), 0.013, ZINC, sides=6)
    b.lathe((0, top, 0), (0, 1, 0), [(radius_top - 0.005, -0.02), (radius_top + 0.012, -0.02), (radius_top + 0.012, 0.012), (radius_top * 0.5, 0.045), (0.0, 0.055)], material, segments=16)


def grip(b: Builder, out: float):
    """A fixed rope grip whose arm leads to a pin at (out, -0.03, 0), clear of the sheaves."""
    side = math.copysign(1, out)
    b.box((side * 0.005, -0.012, 0), (0.066, 0.092, 0.20), GREY, bevel=0.016)
    for sz in (-1, 1):
        b.beam((0, 0.0, sz * 0.09), (0, 0.004, sz * 0.19), 0.060, 0.046, GREY, bevel=0.012)
    b.tube((side * 0.02, -0.012, 0.0), (out + side * 0.045, -0.030, 0.0), 0.024, GREY, sides=10)
    for sz in (-0.055, 0.055):
        b.tube((-side * 0.026, -0.022, sz), (-side * 0.054, -0.022, sz), 0.017, ZINC, sides=6)
    b.lathe((out, -0.03, 0.0), (side, 0, 0), [(0.0, -0.036), (0.045, -0.034), (0.050, 0.0), (0.045, 0.034), (0.0, 0.036)], GREY, segments=12)


def double_chair(b: Builder):
    """Two seats side by side on one hanger that comes down between the riders, behind their shoulders.

    The Basel display's frame in the single chair's finish: the same grip, sleeve, slats and loop arms.
    Travel is towards -Z, the side away from the towers is -X; the riders sit 0.28 m either side of x = 0.
    """
    out = -0.205
    grip(b, out)
    back = lambda y: 0.02 + (-y - 0.05) * 0.348  # noqa: E731 - the single chair's rake
    b.tube((out, -0.06, back(-0.06)), (out, -0.44, back(-0.44)), 0.043, GREEN, sides=12)
    b.tube((out, -0.44, back(-0.44)), (out, -0.47, back(-0.47)), 0.049, ZINC, sides=12)
    half, seat_y, tail = 0.61, -1.925, 0.585
    front = 0.10
    b.pipe([(out, -0.42, back(-0.42)), (out, -0.60, back(-0.60)), (0.0, -0.90, back(-0.90)), (0.0, -1.62, back(-1.62)), (0.0, seat_y - 0.05, tail), (0.0, seat_y - 0.035, front)], 0.0215, CREAM, sides=10, bend=0.14, steps=4)
    b.tube((0, -1.00, back(-1.00)), (0, -1.34, back(-1.34)), 0.0275, GREEN, sides=10)
    with b.push((0.0, -1.40, back(-1.40) - 0.033), 180):
        b.picture(-0.08, -0.045, 0.16, 0.09, 0.0, 0.006, "TrimLift:plate", ZINC, margin=0.005, chamfer=0.001)
    # The bench: a bent tube at each end and a rail along the top of the back, under the seat and at its front.
    for side in (-1, 1):
        x = side * half
        b.pipe([(0.0, -1.445, back(-1.445)), (x, -1.445, back(-1.445)), (x, -1.62, back(-1.62)), (x, seat_y - 0.05, tail), (x, seat_y - 0.035, front)], 0.0155, CREAM, sides=8, bend=0.10, steps=3)
        b.beam((0, -1.47, back(-1.47)), (side * 0.085, -1.445, back(-1.445)), 0.05, 0.010, GREEN)
        # A stay from the hanger to the bench end keeps the long seat from twisting.
        b.tube((0, seat_y - 0.045, 0.52), (x, seat_y - 0.045, 0.30), 0.010, CREAM, sides=6, caps=False)
        b.pipe([(x, -1.60, back(-1.60)), (x + side * 0.045, -1.60, 0.30), (x + side * 0.050, -1.615, 0.02), (x + side * 0.045, -1.80, 0.00), (x + side * 0.01, seat_y - 0.03, 0.16)], 0.0125, CREAM, sides=7, bend=0.085, steps=3)
    b.pipe([(0, -1.63, back(-1.63)), (0, -1.655, 0.20), (0, seat_y - 0.03, 0.17)], 0.0125, CREAM, sides=7, bend=0.10, steps=3)
    for z in (0.115, 0.50):
        b.tube((-half, seat_y - 0.035, z), (half, seat_y - 0.035, z), 0.0155, CREAM, sides=8, caps=False)
    for k in range(6):
        z = 0.125 + k * 0.077
        dip = 0.016 * math.sin(math.pi * k / 5)
        b.box((0, seat_y - 0.008 - dip, z), (2 * half + 0.035, 0.020, 0.066), SLATS[k % 2], bevel=0.005)
        for x in (-half + 0.03, half - 0.03):  # a coach bolt at each end of every slat
            b.tube((x, seat_y + 0.001 - dip, z), (x, seat_y + 0.0045 - dip, z), 0.009, ZINC, sides=6)
    for k in range(3):
        y = -1.72 + k * 0.105
        with b.push((0, y, back(y) - 0.030)):
            b.box((0, 0, 0), (2 * half + 0.03, 0.082, 0.018), SLATS[(k + 1) % 2], bevel=0.005)


# Where the game parts the T-bar's carrier (LiftVisuals.cpp, kDrumEnd and kShankTop): what is above DRUM_END
# hangs from the rope, what is below SHANK_TOP follows the riders, and only the cable between them stretches.
DRUM_END, SHANK_TOP, BAR = -1.54, -1.62, -2.97


def t_bar(b: Builder):
    """The T-bar with its cable wound in: grip, bent hanger, spring drum, and a wooden T under it.

    The hanger passes the sheaves on +X, the side away from the towers. The pivot is the grip, the bar's
    middle is at y = BAR, and the bar lies across the line so a rider stands on each side of the shank.
    """
    out = 0.165
    grip(b, out)
    hub = (0.0, -1.27, 0.0)
    b.pipe([(out, -0.045, 0), (out + 0.03, -0.42, 0), (out - 0.01, -0.86, 0), (0.0, -1.02, 0), (0.0, -1.12, 0)], 0.022, CREAM, sides=10, bend=0.22, steps=4)
    b.tube((out, -0.05, 0), (out + 0.012, -0.21, 0), 0.029, GREEN, sides=10)
    # The drum: a flat housing for the clock spring and the wound cable, its axle along the line.
    r = 0.165
    b.lathe(hub, (0, 0, 1), [(0.0, -0.088), (0.045, -0.088), (0.050, -0.070), (r - 0.030, -0.062), (r - 0.010, -0.055), (r, -0.045), (r, -0.012), (r + 0.012, -0.010), (r + 0.012, 0.010), (r, 0.012), (r, 0.045), (r - 0.010, 0.055), (r - 0.030, 0.062), (0.050, 0.070), (0.045, 0.088), (0.0, 0.088)],
            [ZINC, GREY, RED, RED, RED, RED, GREY, GREY, GREY, RED, RED, RED, RED, GREY, ZINC], segments=24)
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        c, s = math.cos(a) * (r - 0.034), math.sin(a) * (r - 0.034)
        for sz in (-1, 1):
            b.tube((c, hub[1] + s, sz * 0.058), (c, hub[1] + s, sz * 0.072), 0.011, ZINC, sides=6)
    for sz in (-1, 1):  # the fork that carries the drum's axle
        b.plate([(-0.030, -1.05, sz * 0.074), (0.030, -1.05, sz * 0.074), (0.030, -1.28, sz * 0.074), (0.0, -1.31, sz * 0.074), (-0.030, -1.28, sz * 0.074)], (0, 0, sz), 0.009, CREAM)
    b.box((0, -1.065, 0), (0.070, 0.045, 0.165), CREAM, bevel=0.008)
    # The cable leaves through a greased bell, beside a guide that keeps the T from turning when it is home.
    b.lathe((0, DRUM_END + 0.001, 0), (0, 1, 0), [(0.007, 0.0), (0.038, 0.0), (0.040, 0.010), (0.036, 0.030), (0.026, 0.045), (0.026, 0.125)], GREY, segments=12)
    b.pipe([(0.115, -1.375, 0), (0.135, -1.46, 0), (0.115, DRUM_END + 0.018, 0), (0.030, DRUM_END + 0.016, 0)], 0.008, ZINC, sides=6, bend=0.03, steps=2)
    # The cable ends exactly at the two cuts: what reached past them would be stretched as well. It is three
    # times as thick as a real one, like the game's haul rope: at 25 m a real one falls between the
    # pixels and the T seems to float.
    b.tube((0, DRUM_END, 0), (0, SHANK_TOP, 0), 0.015, "TrimLift:rope", sides=6, caps=False)
    # The T: an ash shank in a steel ferrule, and a bar whose ends droop a little, gripped by two cheek plates.
    top = SHANK_TOP - 0.001
    b.lathe((0, top, 0), (0, 1, 0), [(0.0, 0.0), (0.018, -0.001), (0.020, -0.03), (0.026, -0.05), (0.026, -0.15), (0.0, -0.15)], ZINC, segments=12)
    b.tube((0, top - 0.13, 0), (0, BAR + 0.02, 0), 0.0215, SLATS[0], sides=10)
    b.tube((0, top - 0.42, 0), (0, top - 0.62, 0), 0.0245, RUBBER, sides=10)  # where the riders' hands take it
    b.pipe([(-0.57, BAR - 0.020, 0), (-0.30, BAR + 0.002, 0), (0.30, BAR + 0.002, 0), (0.57, BAR - 0.020, 0)], 0.0255, SLATS[1], sides=10, bend=0.5, steps=3)
    for side in (-1, 1):
        b.tube((side * 0.535, BAR - 0.0172, 0), (side * 0.58, BAR - 0.0208, 0), 0.029, ZINC, sides=10)
        b.plate([(-0.085, BAR - 0.022, side * 0.0265), (0.085, BAR - 0.022, side * 0.0265), (0.085, BAR + 0.020, side * 0.0265), (0.024, BAR + 0.13, side * 0.0265), (-0.024, BAR + 0.13, side * 0.0265), (-0.085, BAR + 0.020, side * 0.0265)], (0, 0, side), 0.005, ZINC)
        for x, y in ((-0.055, 0.0), (0.055, 0.0), (0.0, 0.09)):
            bolt(b, (x, BAR + y, side * 0.0315), (0, 0, side), 0.009, height=0.007)
