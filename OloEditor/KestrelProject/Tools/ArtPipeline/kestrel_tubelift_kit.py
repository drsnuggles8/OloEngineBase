"""Fixed chairlifts of the 1970s (#2353): chairs hung from one thick bent tube, round masts with a frame to lift the rope from. The double chair of about 1970 and the
triple chair of 1973 share it; sheaves, grips, wheels and ladders are kestrel_lift_kit's.

What the forms follow, all photographs only looked at: a double chair whose thick tube sweeps from one side to the other with a thin one opposite, moulded red seats
held by flat bars, a triple chair under a single tube, and that lift's tower. Travel is towards -Z, the side away from the towers is -X, the grip is the origin.
"""

from __future__ import annotations

import math
import random

import kestrel_alpine_kit as kit
import kestrel_lift_kit as lift
import kestrel_machine_kit as machine  # noqa: F401  (glass one sees through)
import kestrel_modern_sheets  # noqa: F401  (adds TrimModern)
import kestrel_slope_kit as slope
import kestrel_station_kit as st
from kestrel_art import Builder
from kestrel_snow import smooth01, wild

GREEN, GREY, ZINC, STEEL, RUBBER, RED = lift.GREEN, lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER, lift.RED
RIB, WHITE_SHEET, ROOFING = "TrimModern:plasticBrown", "TrimModern:panel", "TrimModern:tyre"  # the ribs are modelled
OUT = -0.205  # the pin beside the sheaves
SEAT = -1.925  # the seats under the rope, as on the older chairs
PITCH = 0.56  # from guest to guest


def lean(y: float) -> float:
    """How far behind the rope the frame is at height y: it hangs plumb by the sheaves and then comes down behind the guests' backs."""
    t = min(1.0, max(0.0, (-y - 0.35) / 1.05))
    return 0.47 * t * t * (3 - 2 * t)


def bent(b: Builder, points, radius: float, material: str, sides: int, steps: int = 4):
    """A tube bent in one sweep through all the points, as on a former, not from corner to corner."""
    p = [points[0], *points, points[-1]]
    line = []
    for a, c, d, e in zip(p, p[1:], p[2:], p[3:]):
        for k in range(steps):
            t = k / steps
            line.append(tuple(0.5 * (2 * c[i] + (d[i] - a[i]) * t + (2 * a[i] - 5 * c[i] + 4 * d[i] - e[i]) * t * t + (3 * c[i] - a[i] - 3 * d[i] + e[i]) * t ** 3) for i in range(3)))
    b.pipe([*line, points[-1]], radius, material, sides=sides)


def shell(b: Builder, x: float, half: float = 0.245):
    """A moulded seat: dished, square at the front, its back narrower towards the top, the rim turned down."""
    s = SEAT
    run = [(-0.030, s - 0.055, 1.0), (-0.020, s - 0.014, 1.0), (0.025, s + 0.006, 1.0), (0.150, s - 0.006, 1.0), (0.300, s - 0.022, 0.98), (0.405, s - 0.006, 0.96), (0.455, s + 0.070, 0.95), (0.472, s + 0.200, 0.90), (0.490, s + 0.350, 0.80), (0.505, s + 0.410, 0.74), (0.524, s + 0.402, 0.73)]
    thick, across = 0.010, (-1.0, -0.80, 0.0, 0.80, 1.0)
    rings = []
    for k, (z, y, wide) in enumerate(run):
        (z0, y0, _), (z1, y1, _) = run[max(0, k - 1)], run[min(len(run) - 1, k + 1)]
        d = math.hypot(z1 - z0, y1 - y0)
        nz, ny = -(y1 - y0) / d, (z1 - z0) / d  # towards the guest
        rim = min(1.0, k / 3)  # flat at the front edge
        up = [(x + half * wide * u, y + ny * 0.034 * rim * abs(u) ** 3, z + nz * 0.034 * rim * abs(u) ** 3) for u in across]
        rings.append(up + [(px, py - ny * thick, pz - nz * thick) for px, py, pz in reversed(up)])
    lift._loft(b, rings, RED)
    n = len(across)
    for f in list(b.bm.faces)[-2:]:  # its two ends are bent strips: one flat face each would lie wrong
        ring = list(f.verts)
        b.bm.faces.remove(f)
        b._paint([b.bm.faces.new([ring[k], ring[k + 1], ring[2 * n - 2 - k], ring[2 * n - 1 - k]]) for k in range(n - 1)], RED)
    for sx in (-1, 1):  # two flat bars carry it, from the front rail round to the back rail, with a coach bolt each
        q = x + sx * half * 0.46
        line = [(q, s - 0.050, 0.030), (q, s - 0.046, 0.400), (q, s + 0.050, 0.480), (q, s + 0.300, 0.505)]
        for (_, ya, za), (_, yc, zc) in zip(line, line[1:]):
            d = math.hypot(yc - ya, zc - za)
            b.beam((q, ya, za), (q, yc, zc), 0.006, 0.036, GREEN, up=(0, -(zc - za) / d, (yc - ya) / d))
        b.lathe((q, s + 0.004, 0.17), (0, 1, 0), [(0.012, 0.0), (0.009, 0.005), (0.0, 0.006)], ZINC, segments=8)


def spring_grip(b: Builder):
    """A fixed grip whose jaw is held by a pack of springs in a tube that sticks out to the side."""
    lift.grip(b, OUT)
    b.lathe((OUT - 0.03, -0.028, 0), (-1, 0, 0), [(0.0, 0.0), (0.036, 0.002), (0.038, 0.010), (0.038, 0.118), (0.034, 0.124), (0.024, 0.126), (0.024, 0.148), (0.017, 0.152), (0.0, 0.152)], ZINC, segments=8)


def number_plate(b: Builder, x: float, y: float, z: float, wide: float = 0.26, tall: float = 0.17, holders=()):
    """A sheet in a leaning frame, bolted to round bars that are welded to the chair's tubes: each of `holders` runs through its points. **It is blank on purpose**: no two chairs may carry the same number."""
    for back in (-1, 1):
        b.plate([(x - wide / 2, y - tall / 2, z + back * 0.006), (x + wide / 2, y - tall / 2, z + back * 0.006), (x + wide / 2 - 0.05, y + tall / 2, z + back * 0.006), (x - wide / 2 + 0.05, y + tall / 2, z + back * 0.006)][::back], (0, 0, back), 0.004, lift.CREAM)
    line = [(x - wide / 2, y - tall / 2, z), (x + wide / 2, y - tall / 2, z), (x + wide / 2 - 0.05, y + tall / 2, z), (x - wide / 2 + 0.05, y + tall / 2, z)]
    for a, c in zip(line, line[1:] + line[:1]):
        b.tube(a, c, 0.0095, GREEN, sides=6)
    for way in holders:
        b.pipe(way, 0.0085, GREEN, sides=5, bend=0.03, steps=1)


def bar(b: Builder, half: float, count: int, open_: bool):
    """The closing bar: it swings in from the outer side on two hinges and brings a narrow footrest for each guest."""
    y, x0, z0 = SEAT + 0.275, -half - 0.045, 0.060
    b.tube((x0, y - 0.070, z0), (x0, y + 0.070, z0), 0.020, ZINC, sides=10)
    with b.push((x0, 0, z0), 88.0 if open_ else 0.0):  # open, it points ahead beside the outer guest
        reach = 2 * half + 0.055
        front = -0.215
        b.pipe([(0.0, y, 0.0), (0.030, y, front * 0.62), (0.135, y, front), (reach - 0.10, y, front), (reach - 0.010, y - 0.010, front + 0.115)], 0.0145, ZINC, sides=6, bend=0.07, steps=2)
        b.tube((0.16, y, front), (reach - 0.12, y, front), 0.0205, RUBBER, sides=6)
        for k in range(count):
            x = half + 0.045 + (k - (count - 1) / 2) * PITCH
            b.pipe([(x, y - 0.015, front), (x, y - 0.42, front - 0.030), (x, SEAT - 0.475, front - 0.115)], 0.0105, ZINC, sides=5, bend=0.10, steps=2)
            b.tube((x - 0.170, SEAT - 0.480, front - 0.120), (x + 0.170, SEAT - 0.480, front - 0.120), 0.0135, RUBBER, sides=5)


def double_chair(b: Builder, open_: bool = False, snow: float = 0.0):
    """Two seats between a thick tube, which crosses from the outer side behind the guests' heads to the inner one, and a thin tube opposite."""
    spring_grip(b)
    half, s = PITCH + 0.045, SEAT
    p = lambda x, y, dz=0.0: (x, y, lean(y) + dz)  # noqa: E731
    thick = [p(OUT, -0.030), p(OUT - 0.055, -0.230), p(OUT - 0.165, -0.500), p(OUT - 0.150, -0.760), p(-0.060, -1.010), p(0.330, -1.210), p(half - 0.075, -1.420), p(half, -1.680), p(half, s - 0.055)]
    bent(b, thick, 0.0300, GREEN, 9)
    bent(b, [p(OUT - 0.030, -0.140), p(OUT - 0.190, -0.480), p(-half + 0.045, -0.950), p(-half, -1.420), p(-half, s - 0.055)], 0.0190, GREEN, 7)
    back = lean(-0.985) + 0.018
    number_plate(b, -0.335, -0.985, back - 0.014, 0.25, 0.17, [[(-0.548, -0.930, 0.275), (-0.470, -0.930, back), (-0.230, -0.930, back), (-0.168, -0.930, 0.268)],
                                                              [(-0.576, -1.045, 0.334), (-0.500, -1.045, back), (-0.180, -1.045, back), (-0.004, -1.045, 0.344)]])
    # Under and behind the seats: one tube round three sides, a rail along the backs.
    b.pipe([(half, s - 0.040, 0.485), (half, s - 0.060, 0.030), (-half, s - 0.060, 0.030), (-half, s - 0.040, 0.485)], 0.0170, GREEN, sides=6, bend=0.07, steps=3)
    for y, z in ((s - 0.055, 0.470), (s + 0.300, 0.512)):
        b.tube((-half, y, z), (half, y, z), 0.0150, GREEN, sides=8, caps=False)
    for sx in (-1, 1):  # armrests
        x = sx * half
        b.pipe([(x, s + 0.290, 0.490), (x + sx * 0.012, s + 0.275, 0.250), (x + sx * 0.012, s + 0.255, 0.040), (x, s - 0.050, 0.030)], 0.0125, GREEN, sides=6, bend=0.07, steps=2)
        b.tube((x + sx * 0.012, s + 0.277, 0.400), (x + sx * 0.012, s + 0.262, 0.115), 0.0185, RUBBER, sides=6)
        shell(b, sx * PITCH / 2)
    bar(b, half, 2, open_)
    if snow:
        for sx in (-1, 1):
            slope.snow_pad(b, sx * PITCH / 2 - 0.215, sx * PITCH / 2 + 0.215, 0.015, 0.415, s + 0.004, snow, 5.0 + sx, n=4)


def triple_chair(b: Builder, open_: bool = False, snow: float = 0.0):
    """Three on one upholstered bench under a single tube, which comes down on the outer side, crosses over and reaches the bench between the first and the
    second guest. A bar with three narrow footrests comes down from above."""
    spring_grip(b)
    s, half = SEAT, 1.5 * PITCH + 0.03
    p = lambda x, y, dz=0.0: (x, y, lean(y) + dz)  # noqa: E731
    foot = PITCH / 2
    bent(b, [p(OUT, -0.030), p(OUT - 0.070, -0.240), p(OUT - 0.075, -0.520), p(OUT - 0.060, -0.790), p(-0.080, -1.020), p(0.150, -1.180), p(foot, -1.370), p(foot, -1.600), p(foot, s - 0.060, 0.010)], 0.0355, GREEN, 9)
    back = lean(-1.075) + 0.018
    number_plate(b, OUT - 0.010, -1.075, back - 0.014, 0.24, 0.16, [[(-0.052, -1.040, 0.342), (-0.105, -1.040, back), (-0.312, -1.040, back)], [(0.012, -1.115, 0.380), (-0.095, -1.115, back), (-0.320, -1.115, back)]])
    # The frame: a bow over the backrest that carries the bar, down on both sides and forward under the bench.
    top = -1.460
    bent(b, [(-half, s - 0.040, 0.480), (-half, s + 0.150, 0.498), (-half + 0.012, top - 0.100, 0.510), (-half + 0.130, top + 0.020, 0.508), (0.0, top + 0.036, 0.504), (half - 0.130, top + 0.020, 0.508), (half - 0.012, top - 0.100, 0.510), (half, s + 0.150, 0.498), (half, s - 0.040, 0.480)], 0.0165, GREEN, 6, 3)
    b.box((foot, top + 0.030, 0.500), (0.150, 0.075, 0.085), GREEN, bevel=0.010)  # clamped to the hanger
    b.pipe([(half, s - 0.040, 0.485), (half, s - 0.068, 0.020), (-half, s - 0.068, 0.020), (-half, s - 0.040, 0.485)], 0.0170, GREEN, sides=6, bend=0.07, steps=3)
    b.tube((-half, s - 0.066, 0.440), (half, s - 0.066, 0.440), 0.0165, GREEN, sides=8, caps=False)
    for x in (-half * 0.62, -half * 0.10, foot, half * 0.80):
        b.beam((x, s - 0.062, 0.015), (x, s - 0.056, 0.445), 0.006, 0.040, GREEN)
    # The bench and its back: boards under dark covers, seamed between the places.
    wide = 3 * PITCH - 0.06
    pads = [(-0.030, s - 0.050), (-0.034, s - 0.006), (-0.010, s + 0.012), (0.120, s + 0.006), (0.330, s - 0.012), (0.415, s - 0.008), (0.425, s - 0.030), (0.405, s - 0.052)]
    back = [(0.425, s + 0.095), (0.448, s + 0.370), (0.462, s + 0.385), (0.482, s + 0.380), (0.490, s + 0.360), (0.466, s + 0.088), (0.452, s + 0.078), (0.434, s + 0.080)]
    for k in range(3):
        x0, x1 = -wide / 2 + wide / 3 * k + 0.004, -wide / 2 + wide / 3 * (k + 1) - 0.004
        for ring in (pads, back):
            rows = [(x0, 0.86), (x0 + 0.020, 1.0), (x1 - 0.020, 1.0), (x1, 0.86)]
            mz, my = sum(z for z, _ in ring) / len(ring), sum(y for _, y in ring) / len(ring)
            lift._loft(b, [[(x, my + (y - my) * q, mz + (z - mz) * q) for z, y in ring] for x, q in rows], RUBBER)
    for x in (-half + 0.10, half - 0.10, foot):  # what holds the back
        b.beam((x, s - 0.050, 0.452), (x, s + 0.340, 0.500), 0.008, 0.045, GREEN, up=(1, 0, 0))
    for sx in (-1, 1):  # armrests
        x = sx * half
        b.pipe([(x, s + 0.265, 0.500), (x + sx * 0.010, s + 0.255, 0.250), (x + sx * 0.010, s + 0.240, 0.050), (x, s - 0.056, 0.020)], 0.0125, GREEN, sides=6, bend=0.07, steps=2)
        b.tube((x + sx * 0.010, s + 0.259, 0.400), (x + sx * 0.010, s + 0.246, 0.120), 0.0180, RUBBER, sides=6)
    # The bar: two arms on a rod along the bow; down it lies before the guests, up it stands over their heads.
    hinge = (s + 0.470, 0.455)
    turn = math.radians(112.0 if open_ else 0.0)

    def at(x, y, z):  # turned up and back about the hinge
        dy, dz = y - hinge[0], z - hinge[1]
        return (x, hinge[0] + dy * math.cos(turn) - dz * math.sin(turn), hinge[1] + dy * math.sin(turn) + dz * math.cos(turn))

    b.tube((-half + 0.05, *hinge), (half - 0.05, *hinge), 0.0140, ZINC, sides=8)
    for sx in (-1, 1):
        x = sx * (half - 0.075)
        b.lathe((x, *hinge), (sx, 0, 0), [(0.0, -0.030), (0.026, -0.030), (0.026, 0.030), (0.0, 0.030)], ZINC, segments=8)
        b.beam((sx * (half - 0.030), hinge[0], hinge[1] + 0.040), (x, hinge[0], hinge[1]), 0.030, 0.030, GREEN)
    b.pipe([at(-half + 0.075, *hinge), at(-half + 0.075, s + 0.395, 0.120), at(-half + 0.090, s + 0.265, -0.225), at(half - 0.090, s + 0.265, -0.225), at(half - 0.075, s + 0.395, 0.120), at(half - 0.075, *hinge)], 0.0150, ZINC, sides=6, bend=0.10, steps=2)
    b.tube(at(-half + 0.19, s + 0.265, -0.225), at(half - 0.19, s + 0.265, -0.225), 0.0205, RUBBER, sides=6)
    for k in range(3):
        x = (k - 1) * PITCH
        b.pipe([at(x, s + 0.255, -0.228), at(x, s - 0.150, -0.260), at(x, s - 0.470, -0.345)], 0.0105, ZINC, sides=5, bend=0.10, steps=2)
        b.tube(at(x - 0.165, s - 0.475, -0.350), at(x + 0.165, s - 0.475, -0.350), 0.0135, RUBBER, sides=5)
    if snow:
        for k in range(3):
            slope.snow_pad(b, (k - 1) * PITCH - 0.255, (k - 1) * PITCH + 0.255, -0.010, 0.395, s + 0.010, snow, 5.0 + k, n=4)


def disc_wheel(b: Builder, x: float, y: float, z: float, radius: float = 0.205, segments: int = 18):
    """A tower's wheel of the 1970s: a cast rim, the rubber the rope runs on inside it, a flat web set back, a hub with its bolt."""
    r = radius
    outer = [(0.0, 0.056), (0.036, 0.052), (0.046, 0.018), (r - 0.050, 0.012), (r - 0.036, 0.035), (r + 0.022, 0.035), (r, 0.013)]  # hub, web, the rim's step, its flange
    inner = [(r, -0.013), (r + 0.022, -0.035), (r - 0.044, -0.016), (0.0, -0.018)]  # towards the mast rockers and pins hide it
    way = math.copysign(1, x)
    b.lathe((x, y, z), (way, 0, 0), [*reversed(inner), *reversed(outer)], [GREY, GREY, GREY, RUBBER, GREY, GREY, GREY, GREY, GREY, STEEL], segments=segments)


def rocker(b: Builder, x: float, a, c, pin, gap: float, deep: float, material: str, own: bool = True):
    """Two side plates bent to a pin, with a wheel's axle or a smaller rocker's pin at each end. The points are (z, y). `own`: draws its
    middle pin too, which otherwise the larger rocker does that holds it."""
    e, f = min(0.046, deep * 0.55), 0.014
    for side in (-1, 1):
        ring = [(pin[0] - 0.07, pin[1] + deep), (a[0] - f, a[1] + e), (a[0] - e, a[1] + f), (a[0] - e, a[1] - f), (a[0] - f, a[1] - e), (pin[0] - 0.07, pin[1] - deep), (pin[0] + 0.07, pin[1] - deep),
                (c[0] + f, c[1] - e), (c[0] + e, c[1] - f), (c[0] + e, c[1] + f), (c[0] + f, c[1] + e), (pin[0] + 0.07, pin[1] + deep)]
        b.plate([(x + side * gap + 0.006, y, z) for z, y in ring], (-1, 0, 0), 0.012, material)
    for z, y in (a, c, pin) if own else (a, c):
        b.tube((x - gap - 0.024, y, z), (x + gap + 0.024, y, z), 0.020, STEEL, sides=6)


def wheels(b: Builder, x: float, rope: float, pin: float, count: int = 6, down: bool = False, drop: float = 0.075, material: str = GREEN, pitch: float = 0.50, radius: float = 0.205):
    """The wheels of one side, 2 to 8: hung in rockers within rockers so that each carries the same load. `down`: they press the rope down from above, where a
    line runs through a hollow; then `pin` lies over the rope. `drop`: how far under the rope the bars lie that catch it when it jumps off."""
    way, out = (1 if down else -1), math.copysign(1, x)
    axle = rope + way * radius
    at = [(k - (count - 1) / 2) * pitch for k in range(count)]

    def hang(places):
        """Draws what carries these wheels; returns where it wants to be held (z, y), and how deep the rockers are nested."""
        if len(places) == 1:
            disc_wheel(b, x, axle, places[0], radius)
            return (places[0], axle), 0
        half = len(places) // 2 + (len(places) % 2 and sum(places) < 0)  # of three, the two outer wheels are the pair
        (a, da), (c, dc) = hang(places[:half]), hang(places[half:])
        deep = max(da, dc) + 1
        z = sum(places) / len(places)
        whole = len(places) == count
        y = pin if whole else axle + way * (0.0, 0.050, 0.125, 0.200)[deep]
        rocker(b, x, a, c, (z, y), 0.050 + 0.019 * deep, 0.040 + 0.022 * deep + 0.012 * whole, material, whole)
        return (z, y), deep

    hang(at)
    if not down:
        for sz in (-1, 1):
            lift.rope_catcher(b, x, rope, axle, sz * (count / 4) * pitch, out, 0.145, max(0.9, 0.36 * count) * pitch, drop)


def grating(b: Builder, x: float, y: float, wide: float, long: float):
    """A walkway one sees the sky through: bars on edge along it, thin ones across, a flat iron round it. `y`: its top."""
    count = round(wide / 0.052)
    for k in range(1, count):
        q = x - wide / 2 + wide * k / count
        b.section((q, y - 0.013, -long / 2), (q, y - 0.013, long / 2), [(-0.0045, -0.012), (0.0045, -0.012), (0.0045, 0.012), (-0.0045, 0.012)], ZINC, caps=False)
    count = round(long / 0.30)
    for k in range(1, count):
        z = long * (k / count - 0.5)
        b.section((x - wide / 2, y - 0.006, z), (x + wide / 2, y - 0.006, z), [(-0.006, -0.005), (0.006, -0.005), (0.006, 0.005), (-0.006, 0.005)], ZINC, caps=False)
    for sx in (-1, 1):
        b.box((x + sx * wide / 2, y - 0.018, 0), (0.008, 0.040, long), ZINC)
        b.box((x, y - 0.018, sx * long / 2), (wide, 0.040, 0.008), ZINC)


def tower(b: Builder, gauge: float, rope: float, snow: float = 0.0, radius: float = 0.285, narrow: float = 0.215, count: int = 6, down: bool = False, drop: float = 0.075):
    """A round mast with a box beam on two knees, `count` wheels a side, gratings beside them, and over it the frame one lifts the rope from. `down`: the
    wheels press the rope down, and the beam lies over it. `radius` and `narrow`: the mast's at its foot and at its head."""
    h, pin = gauge / 2, rope + (0.59 if down else -0.59)
    long = max(2.90, count * 0.50 - 0.10)  # the gratings run along all the wheels
    top = pin - 0.10
    lift.cast(b, (0, (0.24 - lift.TOWER_FOUNDATION) / 2, 0), (1.35, 0.24 + lift.TOWER_FOUNDATION, 1.35), 0.04)
    with b.push((0, 0, 0)):
        b.lathe((0, 0.24, 0), (0, 1, 0), [(0.42, 0.0), (0.42, 0.028), (radius + 0.01, 0.030), (radius, 0.040)], GREEN, segments=24)
        for k in range(8):
            a = math.tau * (k + 0.5) / 8
            c, q = math.cos(a), math.sin(a)
            b.tube((c * 0.365, 0.262, q * 0.365), (c * 0.365, 0.320, q * 0.365), 0.017, ZINC, sides=6)
            with b.push((0, 0, 0), math.degrees(a) + 22.5):
                b.plate([(radius - 0.01, 0.266, -0.006), (0.40, 0.266, -0.006), (0.40, 0.290, -0.006), (radius - 0.01, 0.560, -0.006)], (0, 0, 1), 0.012, GREEN)
        b.tube((0, 0.26, 0), (0, top, 0), radius, GREEN, sides=20, radius_b=narrow)
    at = lambda y: radius + (narrow - radius) * (y - 0.26) / (top - 0.26)  # noqa: E731
    y = 0.26 + (top - 0.26) * 0.52  # where the mast's two lengths are bolted together
    r = at(y)
    b.lathe((0, y, 0), (0, 1, 0), [(r - 0.005, -0.030), (r + 0.070, -0.030), (r + 0.074, -0.026), (r + 0.074, 0.026), (r + 0.070, 0.030), (r - 0.005, 0.030)], GREEN, segments=20)
    for k in range(8):
        a = math.tau * (k + 0.5) / 8
        b.tube((math.cos(a) * (r + 0.042), y - 0.044, math.sin(a) * (r + 0.042)), (math.cos(a) * (r + 0.042), y + 0.044, math.sin(a) * (r + 0.042)), 0.012, ZINC, sides=6)
    # The beam, its knees and the plate on the mast's head.
    reach = h - 0.17
    b.box((0, top + 0.010, 0), (0.62, 0.028, 0.50), GREEN, bevel=0.004)
    b.box((0, pin + 0.035, 0), (2 * reach, 0.235, 0.200), GREEN, bevel=0.010)
    for sx in (-1, 1):
        b.tube((sx * (at(pin - 0.95) - 0.02), pin - 0.95, 0), (sx * reach * 0.60, pin - 0.075, 0), 0.055, GREEN, sides=12)
        b.box((sx * reach * 0.60, pin - 0.090, 0), (0.24, 0.020, 0.16), GREEN, bevel=0.003)
        b.box((sx * reach, pin + 0.010, 0), (0.020, 0.310, 0.320), GREEN, bevel=0.003)
        for v in (-0.105, 0.125):
            for z in (-0.125, 0.125):
                lift.bolt(b, (sx * (reach + 0.010), pin + v, z), (sx, 0, 0), 0.017)
        b.tube((sx * (reach - 0.05), pin, 0), (sx * (h + 0.135), pin, 0), 0.038, STEEL, sides=12)
        wheels(b, sx * h, rope, pin, count, down, drop)
        # The lifting frame leans outwards, a lug with two holes at its end; a grating to stand on, with a rail.
        foot, head = (sx * reach * 0.52, pin + 0.140, 0), (sx * (h - 0.16), pin + 1.57, 0)
        b.section(foot, head, lift.i_beam(0.13, 0.11, 0.008, 0.010), GREEN, up=(0, 0, 1))
        b.box((head[0] + sx * 0.10, head[1] + 0.025, 0), (0.46, 0.100, 0.075), GREEN, bevel=0.010)
        for q in (0.10, 0.24):
            for way in (-1, 1):
                b.lathe((head[0] + sx * q, head[1] + 0.020, way * 0.0375), (0, 0, way), [(0.030, 0.0), (0.030, 0.006), (0.018, 0.006), (0.018, 0.001), (0.0, 0.001)], [ZINC, ZINC, ZINC, STEEL], segments=12)
        x = sx * (h - 0.46)
        grating(b, x, pin + 0.183, 0.36, long)
        for z in ((long - 0.18) * (k / 3 - 0.5) for k in range(4)):
            b.tube((x - sx * 0.165, pin + 0.18, z), (x - sx * 0.165, pin + 1.06, z), 0.0140, ZINC, sides=6)
        for v in (0.62, 1.06):
            b.tube((x - sx * 0.165, pin + v, -long / 2 + 0.07), (x - sx * 0.165, pin + v, long / 2 - 0.07), 0.0140, ZINC, sides=6)
    b.section((-(h - 0.20), pin + 1.595, 0), (h - 0.20, pin + 1.595, 0), lift.channel(0.10, 0.05, 0.008), GREEN)
    for sx in (-1, 1):  # hoops from the ladder's head to the beam
        b.pipe([(sx * 0.17, pin - 0.10, -0.36), (sx * 0.17, pin + 1.00, -0.36), (sx * 0.17, pin + 1.00, 0.14), (sx * 0.17, pin + 0.15, 0.14)], 0.0140, ZINC, sides=6, bend=0.12, steps=3)
    with b.push_axes((0, 0, -radius - 0.115), (1, 0, 0), (0, pin, radius - narrow)):
        lift.ladder(b, 0.0, 0.0, 0.45, pin - 0.05)
    lift.tower_plates(b, 2.75, -at(2.75) - 0.190)
    if snow:
        slope.snow_line(b, (-0.95, pin + 0.155, 0), (0.95, pin + 0.155, 0), 0.17, snow * 0.5, 3.0, n=4)  # it falls through the gratings
        slope.snow_mound(b, 0.0, 0.0, 1.40, 1.30, 0.32, 5.0, below=1.2, rings=9, sides=22)


# --- the stations: a machine house on four posts over the drive, the return wheel on its carriage under the sky ------------------------------------------------------

WHEEL = 3.60  # the big wheel's plane, as at the older double chair: the guests' marks and ways stay the same
POST = 3.52  # the machine house's posts: a chair with its bar open passes 3.09 m from the wheel's axis
GUIDE = 2.70
DECK = 1.06
SLAB = 0.12
BEAMS = 4.62  # the underside of the machine house


def around(x0: float, x1: float, z0: float, z1: float, radius: float, step: float = 0.13):
    """A rectangle with round corners as (x, z, outward x, outward z), walked so that its outside lies on the right; close enough for ribs of `step`."""
    corners = ((x1 - radius, z1 - radius, 0.0), (x1 - radius, z0 + radius, -90.0), (x0 + radius, z0 + radius, -180.0), (x0 + radius, z1 - radius, -270.0))
    out = []
    for k, (cx, cz, start) in enumerate(corners):
        for q in range(9):  # the corner itself, from facing +z over +x
            a = math.radians(90.0 + start - 90.0 * q / 8)
            out.append((cx + radius * math.cos(a), cz + radius * math.sin(a), math.cos(a), math.sin(a)))
        nx, nz, n0 = corners[(k + 1) % 4]
        a = math.radians(start)
        ax, az, bx, bz = cx + radius * math.cos(a), cz + radius * math.sin(a), nx + radius * math.cos(a), nz + radius * math.sin(a)
        n = max(2, round(math.hypot(bx - ax, bz - az) / step))
        out += [(ax + (bx - ax) * q / n, az + (bz - az) * q / n, math.cos(a), math.sin(a)) for q in range(1, n)]
    return out


def ribbed(b: Builder, ring, y0: float, y1: float, material: str, deep: float = 0.030, holes=()):
    """Profiled sheet with upright ribs, bent round the corners of `ring`. `holes` are (facing x, facing z, from, to, low, high): cut out where the wall looks that way
    and its own coordinate along the wall lies between `from` and `to`."""
    line = []
    for k, (x, z, nx, nz) in enumerate(ring):
        high = deep if k % 2 else 0.0
        for side in (-1, 1):  # each rib and each pan is flat, with a slope between them
            tx, tz = nz, -nx
            line.append((x + nx * high + tx * side * 0.036, z + nz * high + tz * side * 0.036, nx, nz))
    for (xa, za, nx, nz), (xc, zc, mx, mz) in zip(line, line[1:] + line[:1]):
        spans = [(y0, y1)]
        for fx, fz, a, c, low, high in holes:
            along = (xa + xc) / 2 if abs(fz) > 0.5 else (za + zc) / 2
            if (nx + mx) / 2 * fx + (nz + mz) / 2 * fz > 0.99 and a < along < c:
                spans = [(y0, low), (high, y1)]
        for low, high in spans:
            b.poly([(xa, low, za), (xc, low, zc), (xc, high, zc), (xa, high, za)], material)


def band(b: Builder, ring, y0: float, y1: float, out: float, thick: float, material: str, soft: float = 0.03):
    """A strip round a building, `out` before its wall and with soft edges: a fascia, a gutter, a drip."""
    section = [(out - thick, y0), (out - soft, y0), (out, y0 + soft), (out, y1 - soft), (out - soft, y1), (out - thick, y1)]
    for (x, z, nx, nz), (u, w, mx, mz) in zip(ring, ring[1:] + ring[:1]):
        for (oa, ya), (oc, yc) in zip(section, section[1:]):
            b.poly([(x + nx * oa, ya, z + nz * oa), (u + mx * oa, ya, w + mz * oa), (u + mx * oc, yc, w + mz * oc), (x + nx * oc, yc, z + nz * oc)], material)


def roof_snow(b: Builder, x0: float, x1: float, z0: float, z1: float, y0: float, y1: float, depth: float, seed: float, corner: float = 0.0):
    """A night's snow on a plane roof that rises from y0 at z0 to y1 at z1: even in the middle, round at its rim, thinner towards the high side. `corner`: the
    roof's corners are this round."""
    rise = (y1 - y0) / (z1 - z0)
    n = math.hypot(1.0, rise)

    def at(u, v):
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * v
        return (x, y0 + rise * (z - z0), z), (0.0, 1.0 / n, -rise / n)

    def deep(u, v):
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * v
        rim = min(x - x0, x1 - x, z - z0, z1 - z)
        cx, cz = max(0.0, corner - min(x - x0, x1 - x)), max(0.0, corner - min(z - z0, z1 - z))
        if corner and cx and cz:
            rim = corner - math.hypot(cx, cz)
            if rim < 0:
                return 0.0
        rim *= 1.0 + 0.45 * wild(x * 2.3, z * 2.3, seed)  # uneven, and nothing at the very edge
        t = min(1.0, max(0.0, rim) / (0.55 * depth + 0.05))
        return depth * math.sqrt(max(0.0, t * (2 - t))) * (0.92 + 0.22 * wild(x * 0.9, z * 0.9, seed + 2) - 0.25 * v * (rise > 0)) + 0.002

    slope.snow_field(b, at, deep, max(10, round((x1 - x0) / 0.13)), max(10, round((z1 - z0) / 0.13)), sink=0.015)


def deck_snow(b: Builder, rect, seed: float, height=None, joined=(), reach: float = 0.13, step: float = 0.075):
    """Trodden snow on a concrete deck: it lies on the block to its edge and rounds off there, at the corners too. `rect` is the block's own (x0, z0, x1, z1).
    `joined` are the sides ("x0", "z1", ...) where a ramp's snow goes on, each with the part of the side it takes: (name, from, to)."""
    x0, z0, x1, z1 = rect
    x0, z0, x1, z1 = x0 + 0.012, z0 + 0.012, x1 - 0.012, z1 - 0.012
    height = height or (lambda x, z: DECK)

    def surface(x, z):
        far = {"x0": x - x0, "x1": x1 - x, "z0": z - z0, "z1": z1 - z}
        for name, a, c in joined:
            along = z if name[0] == "x" else x
            far[name] += 0.4 * smooth01((along - a) / 0.10) * smooth01((c - along) / 0.10)
        dx, dz, r = min(far["x0"], far["x1"]), min(far["z0"], far["z1"]), 0.16
        rim = r - math.hypot(r - dx, r - dz) if dx < r and dz < r else min(dx, dz)
        t = min(1.0, max(0.0, rim) / (reach * (1.0 + 0.5 * wild(x / 0.4, z / 0.4, seed + 4))))
        return height(x, z) + st._lumps(x, z, seed) * t - 0.004 - 0.066 * (1 - math.sqrt(t * (2 - t)))

    st._snow_field(b, x0, x1, z0, z1, surface, step)


def cabin(b: Builder, x: float, z: float, yaw: float, rng, snow: float = 0.0, floor: float = 0.0):
    """The attendant's hut: upright boards, a roof that falls one way, a wide window to the front and one to each side, a door at the back."""
    w, d, low, high = 2.30, 2.05, 2.35, 2.86
    tones = ("TrimTimber:brown0", "TrimTimber:hewn", "TrimTimber:brown0", "TrimTimber:dark0")
    with b.push((x, floor, z), yaw):
        st.block(b, 0, 0, 0.16, w + 0.14, d + 0.14)
        top = lambda q: high - (high - low) * (d / 2 - q) / d  # noqa: E731  height over z = q: the front is the high side
        for wide, turn, off, hole in ((w, 0, d / 2, (0.26, 1.04, w - 0.26, 2.05)), (d, 90, w / 2, (0.42, 1.10, d - 0.50, 1.95)), (w, 180, d / 2, None), (d, 270, w / 2, (0.50, 1.10, d - 0.42, 1.95))):
            with b.push((0, 0, 0), turn):
                n = round(wide / 0.145)
                step = wide / n
                for k in range(n):
                    a, c = -wide / 2 + step * k + 0.003, -wide / 2 + step * (k + 1) - 0.003
                    middle = (a + c) / 2
                    head = {0: high, 90: top(-middle), 180: low, 270: top(middle)}[turn] - 0.01
                    q = middle + wide / 2
                    parts = [(0.16, head)]
                    if hole and hole[0] < q < hole[2]:
                        parts = [(0.16, hole[1]), (hole[3], head)]
                    if turn == 180 and 0.55 < q < 1.42:
                        continue
                    for y0, y1 in parts:
                        kit.member(b, a, y0, c, y1, off - 0.030, off, tones[rng.randrange(4)], 0.004, edges="lr", sides="lr")
                # Dark behind the joints: up to the roof on every wall, and round the window.
                xa, xc, back = -wide / 2, wide / 2, off - 0.0325
                tops = {0: (high, high), 90: (high, low), 180: (low, low), 270: (low, high)}[turn]
                h0, h1, h2, h3 = (hole[0] - wide / 2, hole[1], hole[2] - wide / 2, hole[3]) if hole else (0.0, 0.18, 0.0, 0.18)
                for y0, y1, xb, xd in ((0.16, h1, xa, xc), (h1, h3, xa, h0), (h1, h3, h2, xc)) if hole else ((0.16, 0.18, xa, xc),):
                    b.poly([(xb, y0, back), (xd, y0, back), (xd, y1, back), (xb, y1, back)], kit.DARK[2])
                b.poly([(xa, h3, back), (xc, h3, back), (xc, tops[1] - 0.02, back), (xa, tops[0] - 0.02, back)], kit.DARK[2])
                if hole:
                    x0, y0, x1, y1 = hole[0] - wide / 2, hole[1], hole[2] - wide / 2, hole[3]
                    for q0, back in ((off - 0.030, False), (off - 0.034, True)):
                        ring = [(x0, y0, q0), (x1, y0, q0), (x1, y1, q0), (x0, y1, q0)]
                        b.poly(ring[::-1] if back else ring, "CarGlass")
                    for a, bb, c, e in ((x0 - 0.05, y0 - 0.05, x1 + 0.05, y0 + 0.01), (x0 - 0.05, y1 - 0.01, x1 + 0.05, y1 + 0.05), (x0 - 0.05, y0, x0 + 0.01, y1), (x1 - 0.01, y0, x1 + 0.05, y1), ((x0 + x1) / 2 - 0.022, y0, (x0 + x1) / 2 + 0.022, y1)):
                        b.box(((a + c) / 2, (bb + e) / 2, off - 0.012), (c - a, e - bb, 0.060), "TrimJoinery:stain", bevel=0.005)
                # Boards inside, so that the glass shows a room and no backs of boards.
                lining = [(-wide / 2 + 0.02, 0.16), (wide / 2 - 0.02, 0.16)]
                for y0, y1, xa, xc in (((0.16, hole[1], lining[0][0], lining[1][0]), (hole[3], low - 0.02, lining[0][0], lining[1][0]), (hole[1], hole[3], lining[0][0], hole[0] - wide / 2), (hole[1], hole[3], hole[2] - wide / 2, lining[1][0])) if hole else ((0.16, low - 0.02, lining[0][0], lining[1][0]),)):
                    b.poly([(xc, y0, off - 0.045), (xa, y0, off - 0.045), (xa, y1, off - 0.045), (xc, y1, off - 0.045)], "TrimTimber:brown0")
        with b.push((0, 0, 0), 180):
            for k in range(6):
                a = -0.60 + 0.145 * k
                kit.member(b, a + 0.003, 0.18, a + 0.142, 2.12, d / 2 - 0.035, d / 2 - 0.012, "TrimJoinery:green0", 0.004, edges="lr", sides="lr")
            for y in (0.50, 1.80):
                b.box((-0.17, y, d / 2 - 0.004), (0.82, 0.10, 0.022), "TrimJoinery:green1", bevel=0.004)
            b.box((-0.165, 2.24, d / 2 - 0.016), (0.95, 0.22, 0.034), "TrimTimber:hewn", bevel=0.004)
            b.tube((0.18, 1.14, d / 2 - 0.01), (0.18, 1.14, d / 2 + 0.05), 0.011, "TrimJoinery:iron", sides=6)
            b.tube((0.20, 1.14, d / 2 + 0.05), (0.07, 1.14, d / 2 + 0.05), 0.010, "TrimJoinery:iron", sides=6)
        for sx in (-1, 1):
            for sz in (-1, 1):
                b.box((sx * (w / 2 - 0.01), 0.16 + (top(sz * d / 2) - 0.16) / 2, sz * (d / 2 - 0.01)), (0.095, top(sz * d / 2) - 0.18, 0.095), "TrimTimber:hewn", bevel=0.008)
        slope_z = (high - low) / d
        o = 0.32
        lid = [(-w / 2 - 0.24, low - slope_z * o + 0.03, -d / 2 - o), (w / 2 + 0.24, low - slope_z * o + 0.03, -d / 2 - o), (w / 2 + 0.24, high + slope_z * o + 0.03, d / 2 + o), (-w / 2 - 0.24, high + slope_z * o + 0.03, d / 2 + o)]
        b.plate(lid[::-1], (0, 1, -slope_z), 0.050, "TrimTimber:hewn", bevel=0.004)
        b.plate([(px * 1.012, py + 0.052, pz * 1.012) for px, py, pz in lid[::-1]], (0, 1, -slope_z), 0.014, "TrimJoinery:zinc", bevel=0.003)
        b.box((0, 0.175, 0), (w - 0.08, 0.03, d - 0.08), RUBBER)
        b.box((0, 0.60, d / 2 - 0.34), (1.70, 0.84, 0.42), GREY, bevel=0.010)  # the desk
        with b.push_axes((0, 1.055, d / 2 - 0.36), (-1, 0, 0), (0, 0.50, 0.86)):
            b.picture(-0.21, -0.17, 0.42, 0.42, 0.024, 0.022, "TrimModern:console", ZINC, margin=0.02)
        if snow:
            roof_snow(b, -w / 2 - 0.22, w / 2 + 0.22, -d / 2 - o + 0.01, d / 2 + o - 0.01, low - slope_z * (o - 0.01) + 0.092, high + slope_z * (o - 0.01) + 0.092, snow, 21.0)


def machine_house(b: Builder, rng, z0: float, z1: float, snow: float = 0.0, wider: float = 0.0, sheet: str = RIB, round_: bool = False):
    """A flat box of profiled sheet over the wheel, on two girders and four posts; the drive stands in it, its shaft comes down through the floor.
    `round_`: with two round windows on each side and two pale stripes round it, instead of a band of windows."""
    half, post, y0, y1 = 2.45 + wider, POST + wider, BEAMS, BEAMS + 1.62
    zs = (z0 + 0.75, z1 - 0.75)
    for sx in (-1, 1):
        for z in zs:
            st.block(b, sx * post, z, 0.22, 0.86, 0.86, 0.04)
            b.section((sx * post, 0.22, z), (sx * post, y0 - 0.36, z), lift.i_beam(0.24, 0.24, 0.012, 0.018), GREEN, up=(0, 0, 1))
            b.box((sx * post, 0.232, z), (0.44, 0.024, 0.44), GREEN, bevel=0.003)
            st.anchor_bolts(b, sx * post, 0.244, z, 0.34, 0.34)
            b.section((sx * (post - 0.12), y0 - 1.10, z), (sx * (post - 0.85), y0 - 0.38, z), lift.channel(0.12, 0.05, 0.009), GREEN, up=(0, 0, 1))
    for z in zs:
        st.girder(b, -post - 0.14, post + 0.14, y0 - 0.19, z, 0.36, 0.17, GREEN, stiffeners=(-2.4, -1.2, 0.0, 1.2, 2.4))
    for x in (-2.2 - wider, -0.75, 0.75, 2.2 + wider):
        b.section((x, y0 - 0.02, z0 + 0.05), (x, y0 - 0.02, z1 - 0.05), lift.i_beam(0.12, 0.10, 0.008, 0.010), GREEN)
    long, deep = 2 * half, z1 - z0
    middle = (z0 + z1) / 2
    b.plate([(x, y0 + 0.012, z) for x, z, _, _ in around(-half, half, z0, z1, 0.42)][::-1], (0, 1, 0), 0.05, GREY)
    ring = around(-half, half, z0, z1, 0.42)
    low, high = y0 + 0.62, y0 + 1.16
    sides = [(sx, 0.0, sx * half, middle - 0.72, middle + 0.72) for sx in (-1, 1)]
    if round_:
        eyes, r, cy = [middle - 0.62, middle + 0.62], 0.27, y0 + 0.98
        holes = [(sx, 0.0, z - r, z + r, cy - r, cy + r) for sx in (-1, 1) for z in eyes]
        for ya, yc, name in ((0.05, 0.24, sheet), (0.24, 0.38, WHITE_SHEET), (0.38, 0.44, sheet), (0.44, 0.49, WHITE_SHEET), (0.49, 1.52, sheet)):
            ribbed(b, ring, y0 + ya, y0 + yc, name, holes=holes if yc > 1 else ())
        for sx in (-1, 1):
            for z in eyes:
                with kit.Wall(b, (sx * half, 0, z), 90 * sx, 0.0):
                    kit.glazing(b, -r, cy - r, r, cy + r, -0.012, "glassDark", 1, 1, backing=True)
                    b.lathe((0, cy, 0), (0, 0, 1), [(0.392, 0.004), (0.392, 0.036), (0.352, 0.058), (0.278, 0.062), (0.262, 0.052), (0.262, -0.024)], WHITE_SHEET, segments=28)
                    for k in range(8):
                        a = math.tau * (k + 0.5) / 8
                        b.tube((0.318 * math.cos(a), cy + 0.318 * math.sin(a), 0.055), (0.318 * math.cos(a), cy + 0.318 * math.sin(a), 0.067), 0.011, ZINC, sides=6)
        sides = []
    else:
        ribbed(b, ring, y0 + 0.05, y1 - 0.10, sheet, holes=[(sx, 0.0, a, c, low, high) for sx, _, _, a, c in sides])
    band(b, ring, y1 - 0.24, y1 + 0.10, 0.085, 0.16, WHITE_SHEET, 0.045)  # the fascia
    band(b, ring, y0 + 0.015, y0 + 0.095, 0.050, 0.10, ZINC, 0.012)
    for sx, _, x, a, c in sides:  # a band of windows on each side, in one frame
        with kit.Wall(b, (x, 0, c if sx > 0 else a), 90 * sx, c - a):
            wide = c - a
            kit.glazing(b, 0.0, low, wide, high, -0.012, "glassDark", 3, 1, backing=True)
            for p, q, r_, t in ((-0.05, low - 0.05, wide + 0.05, low), (-0.05, high, wide + 0.05, high + 0.05), (-0.05, low, 0.0, high), (wide, low, wide + 0.05, high)):
                b.box(((p + r_) / 2, (q + t) / 2, 0.018), (r_ - p, t - q, 0.076), ZINC, bevel=0.008)
            b.box((wide / 2, high + 0.085, 0.060), (wide + 0.22, 0.016, 0.150), ZINC, bevel=0.004)  # a drip over them
    with kit.Wall(b, (half, 0, z0), 180, long):  # the way in: a door with a round-cornered light, a landing, a ladder up to it
        b.box((1.10, y0 + 0.79, 0.030), (0.82, 1.38, 0.060), GREEN, bevel=0.014)
        b.box((1.10, y0 + 1.14, 0.062), (0.44, 0.34, 0.012), ZINC, bevel=0.005)
        kit.glazing(b, 0.91, y0 + 1.00, 1.29, y0 + 1.28, 0.0790, "glassDark", 1, 1)
        b.tube((0.80, y0 + 0.80, 0.06), (0.80, y0 + 0.80, 0.12), 0.011, ZINC, sides=8)
        b.tube((0.79, y0 + 0.80, 0.115), (0.91, y0 + 0.80, 0.115), 0.010, ZINC, sides=8)
        b.box((1.10, y0 + 0.030, 0.42), (1.10, 0.040, 0.74), ZINC, bevel=0.006)
        lift.railing(b, [(0.58, y0 + 0.05, 0.10), (0.58, y0 + 0.05, 0.76), (1.26, y0 + 0.05, 0.76)], 1.0, ZINC)
        with b.push((1.45, 0, 0.83), 0):
            lift.ladder(b, 0.0, 0.0, 0.10, y0 + 1.05)
        for x in (2.55, 3.45):  # air for the motor: two boxes of louvres
            b.box((x, y0 + 0.86, 0.045), (0.70, 0.62, 0.070), ZINC, bevel=0.012)
            for k in range(6):
                b.beam((x - 0.29, y0 + 0.64 + 0.088 * k, 0.092), (x + 0.29, y0 + 0.64 + 0.088 * k, 0.092), 0.012, 0.070, GREY, up=(0, 0.6, 0.8))
        kit.lamp(b, 1.10, y0 + 1.62, reach=0.30)
    outline = [(x + nx * 0.02, y1 + 0.045, z + nz * 0.02) for x, z, nx, nz in ring]
    b.plate(outline[::-1], (0, 1, 0), 0.045, ROOFING)
    # Rain runs off over one corner; the emergency engine's exhaust, the fan's cowl.
    gx, gz = -half + 0.123, z0 + 0.123
    b.pipe([(gx - 0.03, y1 - 0.16, gz - 0.03), (gx - 0.09, y1 - 0.30, gz - 0.09), (gx - 0.09, y0 + 0.10, gz - 0.09), (gx + 0.12, y0 - 0.20, gz + 0.12), (gx + 0.12, y0 - 0.42, gz + 0.12)], 0.045, ZINC, sides=10, bend=0.10, steps=3)
    b.pipe([(half - 0.62, y1 + 0.05, z0 + 0.62), (half - 0.62, y1 + 0.92, z0 + 0.62), (half - 0.40, y1 + 1.06, z0 + 0.62)], 0.055, STEEL, sides=12, bend=0.12, steps=4)
    b.lathe((half - 0.62, y1 + 0.085, z0 + 0.62), (0, 1, 0), [(0.13, 0.0), (0.12, 0.03), (0.062, 0.09)], ZINC, segments=16)
    b.lathe((-1.45, y1 + 0.09, middle - 0.6), (0, 1, 0), [(0.13, 0.0), (0.13, 0.30), (0.22, 0.31), (0.20, 0.42), (0.0, 0.46)], ZINC, segments=16)
    # What hangs from the floor: the bearing with the shaft, the brake's drum over it.
    st.hung_bearing(b, y0 - 0.02, WHEEL)
    b.lathe((0, y0 - 0.02, 0), (0, -1, 0), [(0.0, 0.0), (0.30, 0.0), (0.30, 0.06), (0.10, 0.09), (0.085, 0.66)], GREY, segments=20)
    if snow:
        roof_snow(b, -half + 0.02, half - 0.02, z0 + 0.02, z1 - 0.02, y1 + 0.088, y1 + 0.088, snow, 9.0, corner=0.42)
        for z in zs:
            for sx in (-1, 1):
                slope.snow_line(b, (sx * (2.62 + wider), y0 - 0.005, z), (sx * (3.60 + wider), y0 - 0.005, z), 0.14, snow * 0.35, 3.0 + sx)


def valley(snow: float = 0.0, half: float = 2.1, station: str = "TubeDoubleValley", sheet: str = RIB, round_: bool = False) -> Builder:
    """The drive: open to all sides, so that one sees the wheel turn. `half`: half the gauge; everything beside the ropes moves out with it."""
    d = half - 2.1
    b, rng = Builder(finish=True), random.Random(1970)
    z0, z1 = -2.55, 2.05
    lift.cast(b, (0, (SLAB - st.DEEP) / 2, -0.10), (6.10 + 2 * d, SLAB + st.DEEP, 5.10), 0.04)
    machine_house(b, rng, z0, z1, snow, d, sheet, round_)
    lift.bullwheel(b, WHEEL, half, spokes=8)
    st.guide_post(b, half, WHEEL, GUIDE + 0.02, SLAB, above=True, way=1, rake=-0.85, deep=1.6)
    way = st.WAYS[station]["in"]
    st.block(b, 2.20 + d, 2.72, DECK - 0.06, 2.30 + d, 1.85, 0.03)
    deck_snow(b, (1.05 + 0.5 * d, 1.795, 3.35 + 1.5 * d, 3.645), 5.0, joined=[("z0", 0.9, 9.0)])
    st.snow_ramp(b, way, (0.45, -1.75, 6.5 + d, 1.86), 0.62, 6.0)
    lift.railing(b, [(3.22 + 1.5 * d, DECK - 0.06, 1.95), (3.22 + 1.5 * d, DECK - 0.06, 3.52)])
    lift.railing(b, [(1.62, SLAB, -0.55), (1.62, SLAB, 0.40)], 1.0)
    lift.signal_post(b, 1.20 + 0.5 * d, DECK - 0.06, 3.50)
    cabin(b, 4.85 + 1.5 * d, 3.05, -90.0, rng, snow)
    st.switch_cabinet(b, -4.55 - d, -1.9, faces=90.0, snow=snow)
    with kit.Wall(b, (-2.45 - d, 0, z1), 0, 4.90 + 2 * d):
        b.picture(1.35 + d, BEAMS + 0.52, 2.20, 0.44, 0.080, 0.030, "TrimSigns:doppellift", ZINC, margin=0.030)
    with b.push((5.55 + d, 0, -0.95), 145.0):
        b.tube((0, -st.DEEP, 0), (0, 2.0, 0), 0.028, ZINC, sides=10)
        b.picture(-0.22, 1.45, 0.44, 0.4375, 0.045, 0.016, "TrimSigns:queue", ZINC, margin=0.012)
    if snow:
        slope.snow_bank(b, (-3.05 - d, -2.65, 3.05 + d, 1.90), (-5.0 - d, -4.6, 3.3 + d, 3.4), lambda side, x: 0.05 if side in ("right", "front") else 0.32, 4.0, below=2.05)
        for sx, z in ((-1, z0 + 0.75), (-1, z1 - 0.75), (1, z0 + 0.75)):
            slope.snow_mound(b, sx * (POST + d), z, 0.85, 0.80, 0.30, 11.0 + sx + z, below=1.4)
    return st.keep_clear(b, station)


def top(snow: float = 0.0, half: float = 2.1, station: str = "TubeDoubleTop") -> Builder:
    """The return: the wheel on its carriage under the sky, the weight that keeps the rope tight in its tower behind it."""
    d = half - 2.1
    b, rng = Builder(finish=True), random.Random(1971)
    lift.cast(b, (0, (SLAB - st.DEEP) / 2, 0.35), (3.30, SLAB + st.DEEP, 5.40), 0.04)
    frame = st.tension_carriage(b, 1.02, -1.75, 1.95, SLAB)
    lift.pedestal(b, WHEEL, 0.82, 0.82, frame)
    lift.bullwheel(b, WHEEL, half, spokes=8)
    st.guide_post(b, half, WHEEL, -GUIDE, SLAB, above=False, way=-1, rake=-0.70, deep=1.6)
    b.box((0, frame - 0.08, 0.98), (0.10, 0.10, 0.20), GREEN, bevel=0.01)
    st.weight_tower(b, 4.30, 4.55, frame - 0.08, 3.62, 5, 0.80)
    planks = kit.GREY * 2 + ("TrimTimber:brown0",)
    st.block(b, 2.22 + 0.5 * d, -2.28, DECK - 0.06, 2.36 + d, 2.40, 0.03)
    n = 13
    for k in range(n):
        with b.push((3.42 + d + 0.19 * (k + 0.5), (DECK - 0.03) * (1 - (k + 0.5) / n) - 0.045, -2.08)):
            b.beam((0, 0, -1.02), (0, 0, 1.02), 0.040, 0.182, planks[(k * 3) % len(planks)], up=(0.42, 1, 0), bevel=0.005)
    for z in (-2.98, -1.18):
        b.beam((3.40 + d, DECK - 0.18, z), (5.90 + d, -0.12, z), 0.13, 0.09, kit.HEWN, up=(0.4, 1, 0), bevel=0.007)
        for x in (4.05, 4.95):
            y = (DECK - 0.13) - 0.41 * (x - 3.40)
            b.box((x + d, (y - st.DEEP) / 2, z), (0.11, y + st.DEEP, 0.09), kit.HEWN)
    level = lambda x, z: DECK if x < 3.42 + d else DECK * (5.95 + d - x) / 2.53 if x < 5.95 + d else 0.0  # noqa: E731
    deck_snow(b, (1.04, -3.48, 3.40 + d, -1.08), 8.0, joined=[("x1", -3.10, -1.02)])
    st.trodden_floor(b, (3.37 + d, -3.08, 6.35 + d, -1.08), level, 8.0, rims=(0, 1, 1, 1))
    lift.railing(b, [(1.12, DECK - 0.06, -3.40), (1.12, DECK - 0.06, -2.3), (1.12, DECK - 0.06, -1.18)])
    lift.signal_post(b, 1.30, DECK - 0.06, -1.24)
    cabin(b, 4.75 + d, 1.20, 215.0, rng, snow)
    if snow:
        slope.snow_mound(b, 0.0, 4.42, 1.75, 1.25, 0.46, 7.0, below=st.DEEP * 0.4)
        slope.snow_bank(b, (-1.65, -2.30, 1.65, 3.0), (-3.4, -2.9, 2.6, 4.6), lambda side, x: 0.05 if side == "back" else 0.30, 9.0, below=2.05)
    return st.keep_clear(b, station)
