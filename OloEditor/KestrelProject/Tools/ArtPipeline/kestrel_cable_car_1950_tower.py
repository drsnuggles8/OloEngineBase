"""Towers of the small cable car of 1950 (#2353): a lattice mast on four spread feet, one deep arm, a long curved steel shoe for each track.

What is measured and what is reasoned: OloEditor/KestrelProject/docs/content/reference/cable-car-1950.md. The cabin's hanger passes a shoe on its outer side, so
nothing may stand there higher than SHELF under the rope.
"""

from __future__ import annotations

import math

import kestrel_cable_car_1950_kit as car
import kestrel_lift_kit as lift
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import Builder

IRON, ZINC, STEEL, GREY, OAK = car.IRON, car.ZINC, car.STEEL, car.GREY, "TrimTimber:grey0"
HALF = car.GAUGE / 2
HAUL_X, HAUL_Y = 0.168, -0.110  # where the haul rope lies on its rollers, beside the track rope and under it
ROPE_R = 0.020  # the track rope's radius: the shoe carries it from below
SHOE, BEND = 2.60, 13.0  # half a shoe's length, the radius of its back
SHELF = 0.62  # the arm's upper edge under the rope


def run(b: Builder, points, profile, material: str):
    """`profile` ((across, up) pairs, counter-clockwise seen along the way) carried along `points` in a plane x = constant: smooth along its way, hard across it."""
    n = len(points) - 1
    ups = []
    for k in range(n + 1):
        p, q = points[max(k - 1, 0)], points[min(k + 1, n)]
        dy, dz = q[1] - p[1], q[2] - p[2]
        d = math.hypot(dy, dz)
        ups.append((dz / d, -dy / d))

    def at(k: int, edge):
        x, y, z = points[k]
        a, u = edge(k / n) if callable(edge) else edge
        return x + a, y + u * ups[k][0], z + u * ups[k][1]

    for p, q in zip(profile, profile[1:] + profile[:1]):
        (ax, ay), (cx, cy) = (e(0.5) if callable(e) else e for e in (p, q))
        out = (cy - ay, -(cx - ax), 0.0)
        if math.hypot(*out) > 1e-6:
            b.sheet(lambda u, v, p=p, q=q: at(round(u * n), p if v < 0.5 else q), n, 1, material, facing=out)
    for k, way in ((0, -1), (n, 1)):
        ring = [at(k, e) for e in profile]
        b.poly(ring if way > 0 else ring[::-1], material)


def back(z: float) -> float:
    """How far a shoe has fallen `z` metres from its middle."""
    return -(z * z) / (2 * BEND)


def shoe(b: Builder, x: float, y: float, out: int):
    """The curved girder on which the track rope lies, in a groove; three rollers beside it carry the haul rope. `out` is the side on which cabins pass."""
    line = [(x, y - ROPE_R + back(z), z) for z in (SHOE * (k / 12 * 2 - 1) for k in range(13))]
    run(b, line, [(-0.034, -0.050), (0.034, -0.050), (0.034, 0.010), (0.020, 0.010), (0.012, -0.006), (-0.012, -0.006), (-0.020, 0.010), (-0.034, 0.010)], STEEL)
    deep = lambda t: 0.115 + 0.300 * (1.0 - (2 * t - 1) ** 2) ** 0.8  # noqa: E731
    run(b, line, [lambda t: (-0.008, -deep(t)), lambda t: (0.008, -deep(t)), (0.008, -0.050), (-0.008, -0.050)], IRON)
    run(b, line, [lambda t: (-0.065, -deep(t) - 0.016), lambda t: (0.065, -deep(t) - 0.016), lambda t: (0.065, -deep(t)), lambda t: (-0.065, -deep(t))], IRON)
    for z in (-2.2, -1.65, -1.1, -0.55, 0.0, 0.55, 1.1, 1.65, 2.2):
        d = deep((z / SHOE + 1) / 2)
        for s in (-1, 1):
            b.box((x + s * 0.032, y - ROPE_R + back(z) - (d + 0.05) / 2, z), (0.046, d - 0.052, 0.010), IRON)
    r = 0.095
    for z in (-1.75, 0.0, 1.75):
        yy = y + HAUL_Y - 0.0125 - r + back(z)
        xx = x + out * HAUL_X
        b.lathe((xx, yy, z), (1, 0, 0), [(0.0, -0.034), (0.030, -0.034), (r - 0.020, -0.022), (r + 0.014, -0.030), (r + 0.014, -0.022), (r, -0.010), (r, 0.010), (r + 0.014, 0.022), (r + 0.014, 0.030), (r - 0.020, 0.022), (0.030, 0.034), (0.0, 0.034)], GREY, segments=18)
        b.tube((x + out * 0.02, yy, z), (xx + out * 0.042, yy, z), 0.013, ZINC, sides=8)
        b.box((x + out * 0.060, yy - 0.010, z), (0.100, 0.070, 0.090), IRON, bevel=0.006)


def mast_half(y: float, rope: float, wide: float) -> float:
    """Half the mast's width at a height."""
    top = rope - SHELF - 0.10
    return wide + (NARROW - wide) * (y - FOOT_TOP) / (top - FOOT_TOP)


NARROW, FOOT_TOP = 0.56, 0.35


def arm(b: Builder, rope: float):
    """A box of four channels from track to track, deep at the mast and thin at its ends, with lattice between; planks on it to walk on."""
    top, reach, z = rope - SHELF, HALF + 0.075, 0.50
    for s in (-1, 1):
        b.section((-reach, top - 0.07, s * z), (reach, top - 0.07, s * z), lift.channel(0.14, 0.06, 0.010, flip=s < 0), IRON)
        for sx in (-1, 1):
            low = lambda x: top - 0.20 - 0.86 * (1.0 - (x - NARROW) / (reach - NARROW))  # noqa: E731
            b.section((sx * reach, low(reach), s * z), (sx * NARROW, low(NARROW), s * z), lift.channel(0.12, 0.05, 0.009, flip=s * sx < 0), IRON)
            marks = [NARROW, 1.16, 1.74, 2.28, 2.72, reach - 0.03]
            for k, (p, q) in enumerate(zip(marks, marks[1:])):
                a, c = ((sx * p, top - 0.13), (sx * q, low(q) + 0.05)) if k % 2 == 0 else ((sx * p, low(p) + 0.05), (sx * q, top - 0.13))
                b.section((a[0], a[1], s * (z + 0.004)), (c[0], c[1], s * (z + 0.004)), lift.angle(0.055, 0.007), IRON, up=(0, 0, s))
                b.section((sx * q, low(q), s * z), (sx * q, top - 0.10, s * z), lift.angle(0.050, 0.007), IRON, up=(0, 0, s))
            b.plate([(sx * (NARROW - 0.16), top - 0.95, s * (z + 0.075)), (sx * (NARROW + 0.30), top - 0.92, s * (z + 0.075)), (sx * (NARROW + 0.30), top - 0.70, s * (z + 0.075)), (sx * (NARROW - 0.16), top - 0.62, s * (z + 0.075))][:: s * sx], (0, 0, s), 0.010, IRON, bevel=0.002)
    for x in (-reach + 0.02, -2.28, -1.16, 1.16, 2.28, reach - 0.02):
        b.section((x, top - 0.07, -z), (x, top - 0.07, z), lift.channel(0.12, 0.05, 0.009), IRON)
    for s in (-1, 1):  # what the shoes stand on
        b.box((s * HALF, top + 0.030, 0), (0.18, 0.060, 1.16), IRON, bevel=0.006)
        for z1 in (-0.46, 0.46):
            for dx in (-0.055, 0.055):
                lift.bolt(b, (s * HALF + dx, top + 0.060, z1), (0, 1, 0), 0.016)
    n = 7
    for k in range(n):  # the walk
        zz = -0.42 + 0.84 * k / (n - 1)
        b.box((0.01 * math.sin(k * 5.1), top + 0.022 + 0.003 * math.sin(k * 3.3), zz), (2 * HALF - 0.34, 0.042, 0.128), ("TrimTimber:grey0", "TrimTimber:grey1")[k * 5 % 3 % 2], bevel=0.007)
    for s in (-1, 1):
        lift.railing(b, [(x, top - 0.01, s * 0.545) for x in (-2.62, -1.32, 0.0, 1.32, 2.62)], 1.02, IRON)


def gallows(b: Builder, rope: float):
    """The frame above the arm from which the ropes are lifted when a shoe is greased."""
    top, high = rope - SHELF, rope + 1.90
    for s in (-1, 1):
        for sx in (-1, 1):
            b.section((sx * 0.60, top - 0.05, s * 0.44), (sx * 0.10, high, s * 0.06), lift.angle(0.080, 0.009, flip=s * sx > 0), IRON, up=(0, 0, -s))
        b.section((-0.44, rope + 0.20, s * 0.325), (0.44, rope + 0.20, s * 0.325), lift.angle(0.055, 0.007), IRON, up=(0, 0, s))
    b.section((-HALF - 0.20, high + 0.07, 0), (HALF + 0.20, high + 0.07, 0), lift.i_beam(0.16, 0.09, 0.008, 0.011), IRON)
    for sx in (-1, 1):
        b.section((sx * 0.38, rope + 0.72, 0.0), (sx * 2.10, high, 0.0), lift.angle(0.060, 0.007), IRON)
        b.tube((sx * 0.38, rope + 0.72, -0.24), (sx * 0.38, rope + 0.72, 0.24), 0.022, IRON, sides=8)
        x = sx * HALF
        b.box((x, high - 0.040, 0), (0.05, 0.070, 0.05), ZINC, bevel=0.006)
        b.torus((x, high - 0.115, 0), (0, 0, 1), 0.040, 0.010, ZINC, segments=14, sides=6)


def fenders(b: Builder, rope: float, wide: float):
    """Two boards on each side at the height of the cabin's floor and waist, their ends bent away: a cabin that swings slides along them and does not catch the mast."""
    for y in (rope - 5.05, rope - 4.05):
        h = mast_half(y, rope, wide)
        out = max(h + 0.30, 1.20)
        for sx in (-1, 1):
            plan = [(sx * (out - 0.42), -2.15), (sx * (out - 0.10), -1.55), (sx * out, -0.95), (sx * out, 0.95), (sx * (out - 0.10), 1.55), (sx * (out - 0.42), 2.15)]
            for p, q in zip(plan, plan[1:]):
                for dy in (-0.095, 0.095):
                    b.beam((p[0], y + dy, p[1]), (q[0], y + dy, q[1]), 0.176, 0.050, OAK if dy < 0 else "TrimTimber:grey1", up=(sx, 0, 0), bevel=0.007)
                b.beam((p[0] - sx * 0.050, y, p[1]), (q[0] - sx * 0.050, y, q[1]), 0.090, 0.045, IRON, up=(sx, 0, 0), bevel=0.004)
            for z in (-0.9, 0.9):
                zz = math.copysign(h - 0.03, z)
                b.section((sx * (out - 0.07), y, z), (sx * (h - 0.02), y, zz), lift.angle(0.065, 0.008), IRON)
                b.section((sx * (out - 0.07), y - 0.02, z), (sx * (mast_half(y - 0.75, rope, wide) - 0.02), y - 0.75, math.copysign(mast_half(y - 0.75, rope, wide) - 0.03, z)), lift.angle(0.055, 0.007), IRON)
            for z in (-1.75, 1.75):
                b.section((sx * (out - 0.26), y, z), (sx * (h - 0.02), y, math.copysign(h - 0.03, z)), lift.angle(0.055, 0.007), IRON)


def tower(b: Builder, rope: float, wide: float, panels: int, snow: float = 0.0):
    """A tower `rope` metres high to its shoes, on feet `wide` metres from its middle. The pivot is the ground in the middle."""
    top = rope - SHELF - 0.10
    size = 0.95 + 0.012 * rope
    for sx in (-1, 1):
        for sz in (-1, 1):
            lift.footing(b, sx * wide, sz * wide, size, FOOT_TOP)
            st.anchor_bolts(b, sx * wide, FOOT_TOP + 0.018, sz * wide, 0.36, 0.36, 0.014)
    lift.tapered_mast(b, wide, NARROW, FOOT_TOP, top, panels, leg=0.150, brace=0.078, material=IRON)
    b.box((0, top + 0.02, 0), (2 * NARROW + 0.16, 0.030, 2 * NARROW - 0.16), IRON, bevel=0.004)
    arm(b, rope)
    for sx in (-1, 1):
        shoe(b, sx * HALF, rope, sx)
        b.box((sx * HALF, rope - SHELF + 0.095, 0), (0.13, 0.150, 0.60), IRON, bevel=0.006)
    gallows(b, rope)
    fenders(b, rope, wide)
    for y0, y1 in ((FOOT_TOP + 0.15, top - 0.15),):
        lift.ladder(b, 0.0, NARROW - 0.20, y0, y1, width=0.38)
        ratio = (NARROW / wide) ** (1 / panels)
        for k in range(1, panels):  # held to the mast's cross-bars
            y = FOOT_TOP + (top - FOOT_TOP) * (1 - ratio**k) / (1 - ratio**panels) + 0.02
            h = mast_half(y, rope, wide)
            b.section((-h + 0.02, y, NARROW - 0.14), (h - 0.02, y, NARROW - 0.14), lift.angle(0.055, 0.007), IRON)
    h = mast_half(2.60, rope, wide)  # the mast leans inwards: clear of its braces at the lower plate
    for x in (-0.12, 0.12):  # two flat bars before the mast's face carry the plates
        b.section((x, 2.60, -h - 0.070), (x, 3.24, -h - 0.070), [(-0.015, -0.004), (0.015, -0.004), (0.015, 0.004), (-0.015, 0.004)], ZINC, up=(0, 0, 1))
    for y in (2.63, 3.22):
        edge = mast_half(y, rope, wide)
        b.section((-edge + 0.03, y, -h - 0.040), (edge - 0.03, y, -h - 0.040), lift.angle(0.050, 0.006), IRON, up=(0, 0, -1))
    lift.tower_plates(b, 3.0, -h - 0.100)
    if snow:
        for sx in (-1, 1):
            for sz in (-1, 1):
                slope.snow_mound(b, sx * wide, sz * wide, 1.15, 1.10, 0.52, 3.0 + sx + 2 * sz, below=1.2, rings=4, sides=10)
        shelf = rope - SHELF + 0.044
        for x0, x1, seed in ((-2.62, -0.62, 3.0), (-0.50, 0.50, 5.0), (0.62, 2.62, 7.0)):
            slope.snow_pad(b, x0, x1, -0.45, 0.45, shelf, snow, seed, n=4)
        for y in (rope - 5.05, rope - 4.05):
            out = max(mast_half(y, rope, wide) + 0.30, 1.20)
            for sx in (-1, 1):
                slope.snow_pad(b, *sorted((sx * (out - 0.075), sx * (out + 0.028))), -0.94, 0.94, y + 0.183, snow * 0.45, 9.0 + y + sx)
        slope.snow_pad(b, -HALF - 0.18, HALF + 0.18, -0.045, 0.045, rope + 2.05, snow * 0.5, 11.0, n=2)
