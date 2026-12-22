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


def footing(b: Builder, x: float, z: float, size: float, top: float, depth: float = TOWER_FOUNDATION):
    """A cast pad: chamfered above ground, reaching deep enough for the slopes a tower may stand on."""
    b.box((x, (top - depth) / 2, z), (size, top + depth, size), CONCRETE, bevel=0.035)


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
        px = x + out * 0.13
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


def bullwheel(b: Builder, height: float, radius: float, spokes: int = 8, material: str = GREY):
    """The cast bullwheel: a lined groove the rope lies in, ribbed spokes, and its hub on a standing shaft."""
    r = radius
    b.lathe((0, height, 0), (0, 1, 0), [(r + 0.045, -0.060), (r + 0.045, -0.044), (r - 0.012, -0.018), (r - 0.012, 0.018), (r + 0.045, 0.044), (r + 0.045, 0.060), (r - 0.085, 0.055), (r - 0.085, -0.055), (r + 0.045, -0.060)],
            [material, STEEL, RUBBER, STEEL, material, material, material, material], segments=40)
    for k in range(spokes):
        a = math.tau * k / spokes
        c, s = math.cos(a), math.sin(a)
        b.beam((c * 0.14, height, s * 0.14), (c * (r - 0.07), height, s * (r - 0.07)), 0.035, 0.105, material, bevel=0.006)
        b.beam((c * 0.14, height - 0.03, s * 0.14), (c * (r - 0.07), height - 0.01, s * (r - 0.07)), 0.085, 0.022, material)
    b.lathe((0, height, 0), (0, 1, 0), [(0.0, 0.215), (0.07, 0.215), (0.085, 0.20), (0.095, 0.10), (0.19, 0.075), (0.20, 0.0), (0.19, -0.075), (0.12, -0.10), (0.12, -0.26), (0.0, -0.26)], material, segments=20)
    for k in range(8):
        a = math.tau * (k + 0.5) / 8
        b.tube((math.cos(a) * 0.150, height + 0.07, math.sin(a) * 0.150), (math.cos(a) * 0.150, height + 0.115, math.sin(a) * 0.150), 0.015, ZINC, sides=6)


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
    """A two-rail tube fence through `points` (each on its own ground height)."""
    top = [(x, y + height, z) for x, y, z in points]
    b.pipe(top, 0.021, material, sides=7, bend=0.0)
    for (xa, ya, za), (xb, yb, zb) in zip(points, points[1:]):
        b.tube((xa, ya + height * 0.52, za), (xb, yb + height * 0.52, zb), 0.014, material, sides=6, caps=False)
    for x, y, z in points:
        b.tube((x, y, z), (x, y + height, z), 0.021, material, sides=7)
        b.box((x, y + 0.006, z), (0.12, 0.012, 0.12), material)


def deck(b: Builder, x0: float, x1: float, z0: float, z1: float, top: float, planks: int, tones, along: str = "x", ground: float = STATION_FOUNDATION):
    """A plank platform on two bearers and posts that reach `ground` below the pivot's level."""
    for k in range(planks):
        if along == "x":
            step = (z1 - z0) / planks
            b.box(((x0 + x1) / 2, top - 0.022, z0 + step * (k + 0.5)), (x1 - x0 - 0.03 * (k % 2), 0.044, step - 0.010), tones[(k * 7 + k // 3) % len(tones)], bevel=0.006)
        else:
            step = (x1 - x0) / planks
            b.box((x0 + step * (k + 0.5), top - 0.022, (z0 + z1) / 2), (step - 0.010, 0.044, z1 - z0 - 0.03 * (k % 2)), tones[(k * 7 + k // 3) % len(tones)], bevel=0.006)
    for x in (x0 + 0.18, x1 - 0.18):
        b.box((x, top - 0.115, (z0 + z1) / 2), (0.11, 0.14, z1 - z0 - 0.08), "TrimTimber:hewn", bevel=0.008)
        for z in (z0 + 0.16, z1 - 0.16):
            if top > 0.25:
                b.box((x, (top - 0.14 - ground) / 2, z), (0.13, top - 0.14 + ground, 0.13), "TrimTimber:hewn", bevel=0.008)


def pedestal(b: Builder, wheel_height: float, spread_x: float, spread_z: float, foot: float, material: str = GREEN):
    """The bullwheel's stand: a bearing column in a raking four-legged frame, open enough to see the shaft."""
    top = wheel_height - 0.32
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * spread_x, foot, sz * spread_z), (sx * 0.17, top, sz * 0.17), channel(0.14, 0.06, 0.010, flip=sx * sz > 0), material, up=(0, 0, sz))
            b.box((sx * spread_x, foot + 0.010, sz * spread_z), (0.28, 0.02, 0.28), material, bevel=0.004)
            for bx in (-0.09, 0.09):
                for bz in (-0.09, 0.09):
                    b.tube((sx * spread_x + bx, foot + 0.02, sz * spread_z + bz), (sx * spread_x + bx, foot + 0.06, sz * spread_z + bz), 0.015, ZINC, sides=6)
    mid = (foot + top) * 0.48
    t = (mid - foot) / (top - foot)
    rx, rz = spread_x + (0.17 - spread_x) * t, spread_z + (0.17 - spread_z) * t
    for sz in (-1, 1):
        b.section((-rx, mid, sz * rz), (rx, mid, sz * rz), angle(0.07, 0.009), material, up=(0, 0, -sz))
    for sx in (-1, 1):
        b.section((sx * rx, mid, -rz), (sx * rx, mid, rz), angle(0.07, 0.009), material, up=(-sx, 0, 0))
    b.box((0, top + 0.01, 0), (0.52, 0.05, 0.52), material, bevel=0.008)
    b.lathe((0, top + 0.03, 0), (0, 1, 0), [(0.20, 0.0), (0.20, 0.03), (0.135, 0.05), (0.125, 0.09)], GREY, segments=16)
    b.tube((0, foot + 0.55, 0), (0, top, 0), 0.055, STEEL, sides=12)


def signal_post(b: Builder, x: float, y: float, z: float):
    """The attendant's stop button box, a bell and a red lamp on one post."""
    b.tube((x, y, z), (x, y + 2.15, z), 0.030, GREY, sides=8)
    b.box((x, y + 1.25, z + 0.055), (0.17, 0.26, 0.09), GREY, bevel=0.012)
    b.lathe((x, y + 1.29, z + 0.10), (0, 0, 1), [(0.034, 0.0), (0.034, 0.018), (0.024, 0.030), (0.0, 0.030)], RED, segments=12)
    b.lathe((x, y + 1.72, z + 0.03), (0, 0, 1), [(0.0, 0.075), (0.02, 0.07), (0.075, 0.045), (0.088, 0.0), (0.0, 0.0)], "TrimLift:brass", segments=14)
    b.lathe((x, y + 2.15, z), (0, 1, 0), [(0.05, 0.0), (0.055, 0.02), (0.048, 0.03), (0.048, 0.10), (0.03, 0.135), (0.0, 0.142)], [GREY, GREY, RED, RED, RED], segments=12)
