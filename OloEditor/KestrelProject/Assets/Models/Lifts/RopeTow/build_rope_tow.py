"""KESTREL 1950s rope tow: line post, drive with its engine shed, return with a box of stones for a weight, and the tow handle.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_rope_tow.py

The wheels at both ends lie level on an upright axle; the first and the last post lift the returning rope overhead. The layout
follows a ski tow of 1950 (US patent 2,709,966); see README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

HALF = 0.9  # half the gauge
UPHILL, RETURN = 1.12, 2.37  # where the ropes rest on a post
HUB = 1.0  # at a station both ropes and the wheel lie at this height
RADIUS = HALF  # to the middle of the rope in its groove
GUIDE = 1.35  # the guide wheels stand this far before the axle: up to there both ropes run level
STOP, NOTICE = -0.80, -2.45  # the return's stop cord and its notice: riders let go before the notice, at z = -3.2, and leave to +x
WOOD, OLD, HEWN = kit.GREY[0], kit.GREY[1], kit.HEWN
BARK = "TrimTimber:brown0"


def pole(b: art.Builder, a, c, radius: float, taper: float = 0.88, material: str = WOOD, sides: int = 10):
    b.tube(a, c, radius, material, sides=sides, radius_b=radius * taper)


def pegged(b: art.Builder, at, axis, length: float, size: float = 0.012, material: str = lift.ZINC):
    """A threaded rod with washers and nuts through a joint."""
    ax = tuple(v / math.dist((0, 0, 0), axis) for v in axis)
    a, c = (tuple(p + s * v * length / 2 for p, v in zip(at, ax)) for s in (-1, 1))
    b.tube(a, c, size * 0.6, material, sides=6)
    for p, s in ((a, 1), (c, -1)):
        q = tuple(v + s * w * 0.018 for v, w in zip(p, ax))
        b.tube(tuple(v + s * w * 0.012 for v, w in zip(p, ax)), q, size, material, sides=6)


# The game draws all posts as one batch with one material, so a post takes everything from the slopes' own sheet.
ZINC, IRON, POLE = slope.ZINC, slope.IRON, slope.POLE


def tow_sheave(b: art.Builder, x: float, rope: float, radius: float = 0.15, out: int = 1):
    """A small cast wheel with a rubber tread in a strap fork, and the bent bar that keeps the rope in and gloves out."""
    r, y = radius, rope - radius - 0.009
    b.lathe((x, y, 0), (1, 0, 0), [(r - 0.034, -0.030), (r + 0.012, -0.034), (r + 0.024, -0.030), (r + 0.024, -0.023), (r + 0.003, -0.011), (r, -0.005), (r, 0.005), (r + 0.003, 0.011), (r + 0.024, 0.023), (r + 0.024, 0.030), (r + 0.012, 0.034), (r - 0.034, 0.030), (r - 0.026, 0.012), (r - 0.026, -0.012), (r - 0.034, -0.030)],
            [ZINC, ZINC, ZINC, ZINC, IRON, IRON, IRON, ZINC, ZINC, ZINC, ZINC, ZINC, ZINC, ZINC], segments=40)
    for k in range(5):
        a = math.tau * (k + 0.3) / 5
        c, q = math.cos(a), math.sin(a)
        b.plate([(x - 0.007, y + c * 0.020 - q * 0.021, q * 0.020 + c * 0.021), (x - 0.007, y + c * 0.020 + q * 0.021, q * 0.020 - c * 0.021), (x - 0.007, y + c * (r - 0.022) + q * 0.013, q * (r - 0.022) - c * 0.013), (x - 0.007, y + c * (r - 0.022) - q * 0.013, q * (r - 0.022) + c * 0.013)], (1, 0, 0), 0.014, ZINC, bevel=0.004)
    b.lathe((x, y, 0), (1, 0, 0), [(0.0, -0.046), (0.030, -0.046), (0.034, -0.040), (0.034, 0.040), (0.030, 0.046), (0.0, 0.046)], ZINC, segments=20)
    b.tube((x - 0.084, y, 0), (x + 0.084, y, 0), 0.011, ZINC, sides=12)
    for sx in (-1, 1):
        b.plate([(x + sx * 0.058, y - 0.190, -0.034), (x + sx * 0.058, y - 0.190, 0.034), (x + sx * 0.058, y + 0.010, 0.026), *[(x + sx * 0.058, y + 0.010 + 0.026 * math.sin(math.radians(d)), 0.026 * math.cos(math.radians(d))) for d in (45, 90, 135)], (x + sx * 0.058, y + 0.010, -0.026)], (sx, 0, 0), 0.008, IRON, bevel=0.0015)
        b.tube((x + sx * 0.067, y, 0), (x + sx * 0.072, y, 0), 0.0215, ZINC, sides=14)
        b.tube((x + sx * 0.072, y, 0), (x + sx * 0.088, y, 0), 0.0165, ZINC, sides=6)
    b.box((x, y - 0.194, 0), (0.132, 0.009, 0.074), IRON, bevel=0.002)
    b.tube((x + 0.030, y + 0.020, 0.030), (x + 0.030, y + 0.038, 0.044), 0.005, ZINC, sides=8)  # the grease nipple
    g = out * 0.082
    b.pipe([(x + g, y, 0.012), (x + g + out * 0.028, y + 0.01, -r * 0.55), (x + g + out * 0.030, y + r * 1.32, -r * 0.55), (x + g + out * 0.030, y + r * 1.32, r * 0.55), (x + g + out * 0.028, y + 0.01, r * 0.55), (x + g, y, -0.012)], 0.0065, ZINC, sides=8, bend=0.035, steps=3)


def threaded(b: art.Builder, at, axis, length: float, size: float = 0.013):
    """A threaded rod right through a joint: at both ends a square plate, a washer's edge, the nut and a bit of thread."""
    ax = tuple(v / math.dist((0, 0, 0), axis) for v in axis)
    a, c = (tuple(p + s * v * length / 2 for p, v in zip(at, ax)) for s in (-1, 1))
    b.tube(a, c, size * 0.52, ZINC, sides=8)
    for p, s in ((a, -1), (c, 1)):
        q = lambda d, p=p, s=s: tuple(v - s * w * d for v, w in zip(p, ax))  # noqa: E731
        b.beam(q(0.034), q(0.028), size * 3.5, size * 3.5, ZINC, up=(0, 1, 0) if abs(ax[1]) < 0.5 else (1, 0, 0), bevel=0.001)
        b.tube(q(0.028), q(0.013), size, ZINC, sides=6)


def timber(b: art.Builder, x0: float, x1: float, y: float, z: float, tall: float, thick: float, tone: str, cut: float = 0.05):
    """A sawn arm along X whose free ends are cut back below, as a carpenter does it so that rain drips off."""
    out = [(x0 + cut * 0.4, y - tall / 2, z - thick / 2), (x1 - cut * 0.4, y - tall / 2, z - thick / 2), (x1, y - tall / 2 + cut, z - thick / 2), (x1, y + tall / 2, z - thick / 2), (x0, y + tall / 2, z - thick / 2), (x0, y - tall / 2 + cut, z - thick / 2)]
    b.plate(out, (0, 0, 1), thick, tone, bevel=0.006)


def post(snow: float = 0.0) -> art.Builder:
    """A larch trunk with a high arm for the returning rope and a low bracket for the rope the skiers hold."""
    b = art.Builder(finish=True)
    rng = random.Random(1950)
    foot = -lift.TOWER_FOUNDATION
    slope.log(b, (0, foot, 0), (0, 2.80, 0), 0.164, 0.108, POLE, sides=20, seed=4.0, step=0.13, painted=(1.50 - foot, 1.62 - foot, slope.RED), cracks=((35, 1.45, 3.35), (160, 1.9, 3.95), (262, 0.9, 2.6)))  # the ring of paint at eye height
    b.lathe((0, 2.775, 0), (0, 1, 0), [(0.120, -0.045), (0.131, -0.044), (0.134, -0.004), (0.140, 0.004), (0.134, 0.012), (0.070, 0.044), (0.0, 0.066)], ZINC, segments=24)  # a tin hat against the rain
    for k in range(6):  # oak wedges driven round the foot
        a = math.tau * (k + 0.4 * rng.random()) / 6
        c, q = math.cos(a), math.sin(a)
        b.beam((c * 0.168, -0.40, q * 0.168), (c * 0.212, 0.10 + 0.05 * rng.random(), q * 0.212), 0.085, 0.050, slope.PLANKS[1], up=(-q, 0, c), bevel=0.010)
    # The high arm: two halved beams let into the trunk on both sides, drawn together by rods, a strut under the long side.
    arm = RETURN - 0.009 - 0.15 - 0.194 - 0.0045 - 0.045
    for sz in (-1, 1):
        timber(b, -1.17, 0.18, arm, sz * 0.140, 0.145, 0.058, slope.PLANKS[0])
        b.beam((0.012, arm - 0.64, sz * 0.112), (-0.72, arm - 0.070, sz * 0.084), 0.085, 0.052, slope.PLANKS[1], up=(0, 0, 1), bevel=0.006)
        threaded(b, (0.004, arm - 0.60, sz * 0.112), (0, 0, 1), 0.13)
    for px, py in ((-0.055, 0.035), (0.055, -0.035)):
        threaded(b, (px, arm + py, 0), (0, 0, 1), 0.40)
    threaded(b, (-0.690, arm - 0.045, 0), (0, 0, 1), 0.40)
    for px in (-1.09, -HALF + 0.10):  # packing between the two beams
        b.box((px, arm, 0), (0.055, 0.135, 0.218), slope.PLANKS[0], bevel=0.004)
    b.box((-HALF, arm + 0.078, 0), (0.150, 0.012, 0.330), ZINC, bevel=0.002)
    b.box((-HALF, arm + 0.0635, 0), (0.115, 0.018, 0.220), slope.PLANKS[0], bevel=0.003)
    for sz in (-1, 1):
        threaded(b, (-HALF + 0.045 * sz, arm + 0.02, sz * 0.140), (0, 1, 0), 0.205, 0.011)
    tow_sheave(b, -HALF, RETURN, out=-1)
    # The low bracket: one beam past the trunk and a strut under it, open on the skiers' side.
    low = UPHILL - 0.009 - 0.15 - 0.194 - 0.0045 - 0.045
    timber(b, -0.16, 1.12, low, 0.160, 0.140, 0.062, slope.PLANKS[0])
    b.beam((0.015, low - 0.44, 0.152), (0.66, low - 0.058, 0.160), 0.085, 0.052, slope.PLANKS[1], up=(0, 0, 1), bevel=0.006)
    for px, py in ((-0.045, 0.030), (0.050, -0.030)):
        threaded(b, (px, low + py, 0.020), (0, 0, 1), 0.40)
    threaded(b, (0.015, low - 0.40, 0.03), (0, 0, 1), 0.36)
    threaded(b, (0.620, low - 0.050, 0.160), (0, 0, 1), 0.15)
    b.box((HALF, low + 0.076, 0.050), (0.150, 0.016, 0.290), ZINC, bevel=0.002)
    for px in (-0.055, 0.055):  # gussets under the seat, or the pull would bend it
        b.plate([(HALF + px - 0.004, low + 0.070, 0.112), (HALF + px - 0.004, low + 0.070, -0.085), (HALF + px - 0.004, low - 0.030, 0.112)], (1, 0, 0), 0.008, ZINC, bevel=0.001)
    b.box((HALF, low + 0.02, 0.196), (0.150, 0.124, 0.010), ZINC, bevel=0.002)
    b.box((HALF, low + 0.02, 0.124), (0.150, 0.124, 0.010), ZINC, bevel=0.002)
    for px in (-0.045, 0.045):
        threaded(b, (HALF + px, low - 0.010, 0.160), (0, 0, 1), 0.155, 0.011)
    tow_sheave(b, HALF, UPHILL, out=-1)
    if snow:
        slope.snow_pad(b, -0.70, -0.15, -0.169, 0.169, arm + 0.0725, snow * 0.36, 2.0)  # the running wheel keeps its own place free
        slope.snow_line(b, (-1.17, arm + 0.0725, 0.140), (-1.02, arm + 0.0725, 0.140), 0.058, snow * 0.14, 5.0)
        slope.snow_line(b, (0.17, low + 0.070, 0.160), (0.80, low + 0.070, 0.160), 0.060, snow * 0.26, 3.0)
        slope.snow_disc(b, 0, 2.792, 0, 0.134, snow * 0.17, 2.6, over=0.030, sides=20)
        slope.snow_mound(b, 0, 0, 0.60, 0.52, 0.17, 4.0, below=lift.TOWER_FOUNDATION * 0.45)
    return b


SHED_X, SHED_Z = 0.05, -2.52  # the shed's middle
SNOW_SEED = 20.0
PAINT, CAST, WORN, RUBBER = lift.GREEN, lift.GREY, lift.STEEL, lift.RUBBER
AXLE = 0.505  # the height of the engine's shaft, and of the axle housing it enters


def ring(b: art.Builder, center, axis, radius: float, count: int, size: float, height: float = 0.014, material: str = lift.ZINC, turn: float = 0.0):
    """Bolts in a circle, their heads along `axis`."""
    b.push_axes(center, (0, 1, 0) if abs(axis[1]) < 0.5 else (1, 0, 0), axis)
    for k in range(count):
        a = math.tau * (k + turn) / count
        x, z = radius * math.cos(a), radius * math.sin(a)
        b.tube((x, 0.0, z), (x, height * 0.35, z), size * 1.55, material, sides=10)
        b.tube((x, height * 0.35, z), (x, height, z), size, material, sides=6)
        b.tube((x, height, z), (x, height * 1.5, z), size * 0.52, material, sides=8)
    b.pop()


def tow_wheel(b: art.Builder, y: float, radius: float, arms: int = 6):
    """The rope's wheel, cast in one piece: a grooved rim lined with rubber, six tapering arms with a rib, a hub bolted to the axle.

    `radius` is where the middle of the rope runs, so the rope lies in the groove with its flanges standing over it.
    """
    r = radius
    b.lathe((0, y, 0), (0, 1, 0), [(r - 0.058, -0.046), (r + 0.026, -0.046), (r + 0.036, -0.038), (r + 0.036, -0.030), (r + 0.004, -0.0135), (r - 0.0095, -0.009), (r - 0.0095, 0.009), (r + 0.004, 0.0135), (r + 0.036, 0.030), (r + 0.036, 0.038), (r + 0.026, 0.046), (r - 0.058, 0.046), (r - 0.066, 0.036), (r - 0.050, 0.020), (r - 0.050, -0.020), (r - 0.066, -0.036), (r - 0.058, -0.046)],
            [CAST, CAST, CAST, CAST, RUBBER, RUBBER, RUBBER, CAST, CAST, CAST, CAST, CAST, CAST, CAST, CAST, CAST], segments=72)
    hub = 0.115
    for k in range(arms):
        a = math.tau * (k + 0.5) / arms
        c, s = math.cos(a), math.sin(a)
        rows = [(hub - 0.02, 0.074, 0.030), (hub + 0.05, 0.056, 0.026), (0.34, 0.047, 0.022), (0.60, 0.040, 0.019), (r - 0.13, 0.038, 0.018), (r - 0.085, 0.046, 0.021), (r - 0.046, 0.070, 0.030)]

        def arm(u: float, v: float, c=c, s=s, rows=rows):
            d, w, h = rows[round(v * (len(rows) - 1))]
            t = math.tau * u
            across, up = w * math.copysign(abs(math.cos(t)) ** 0.8, math.cos(t)), h * math.copysign(abs(math.sin(t)) ** 0.8, math.sin(t))
            return (c * d - s * across, y + up, s * d + c * across)

        art_faces = b.sheet(arm, 14, len(rows) - 1, CAST)
        b.turn_out(art_faces, (c * 0.5, y, s * 0.5))
        for side in (-1, 1):  # the rib that stiffens it
            b.plate([(c * (hub + 0.01) - s * 0.007, y + side * 0.020, s * (hub + 0.01) + c * 0.007), (c * (r - 0.055) - s * 0.007, y + side * 0.014, s * (r - 0.055) + c * 0.007), (c * (r - 0.055) - s * 0.007, y + side * 0.040, s * (r - 0.055) + c * 0.007), (c * (r - 0.20) - s * 0.007, y + side * 0.034, s * (r - 0.20) + c * 0.007), (c * (hub + 0.10) - s * 0.007, y + side * 0.052, s * (hub + 0.10) + c * 0.007), (c * (hub + 0.01) - s * 0.007, y + side * 0.080, s * (hub + 0.01) + c * 0.007)], (-s, 0, c), 0.014, CAST, bevel=0.003)
    b.lathe((0, y, 0), (0, 1, 0), [(0.0, -0.100), (hub, -0.100), (hub + 0.006, -0.090), (hub - 0.004, -0.045), (hub - 0.004, 0.045), (hub + 0.006, 0.070), (hub, 0.082), (0.086, 0.086), (0.084, 0.078), (0.0, 0.078)], CAST, segments=36)


def rime(b: art.Builder, y: float, radius: float):
    """What a wheel out in the snow carries: a crust blown on the rim's upper face, scraped off in places, and a little on every arm."""
    from kestrel_snow import smooth01, wild

    n, r0, r1 = 72, radius - 0.052, radius + 0.022
    for part in range(3):
        a0, a1 = math.tau * (part / 3 + 0.02), math.tau * (part / 3 + 0.02) + math.tau * (0.17 + 0.10 * abs(wild(part * 3.1, 1.0, 4.0)))

        def crust(u: float, v: float, a0=a0, a1=a1, part=part):
            a, c = a0 + (a1 - a0) * u, 2 * v - 1
            end = smooth01(u * 7) * smooth01((1 - u) * 7)
            high = 0.0085 * end * (1 - abs(c) ** 3) * (0.55 + 1.3 * wild(u * 9 + part, c * 0.8, 5.0)) - 0.0012
            r = (r0 + r1) / 2 + c * (r1 - r0) / 2 * (0.82 + 0.28 * wild(u * 14, c + part, 6.0))
            return (math.cos(a) * r, y + 0.046 + high, math.sin(a) * r)

        b.sheet(crust, n // 3, 4, kit.SNOW, facing=(0, 1, 0))
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        for side in (-1, 1):
            if wild(k * 1.7, side * 2.0, 8.0) > -0.12:
                p, q = 0.30 + 0.05 * k % 0.12, 0.62 + 0.10 * wild(k, side, 9.0)
                off = side * 0.024
                slope.snow_line(b, (math.cos(a) * p - math.sin(a) * off, y + 0.017, math.sin(a) * p + math.cos(a) * off), (math.cos(a) * q - math.sin(a) * off, y + 0.015, math.sin(a) * q + math.cos(a) * off), 0.026, 0.012, k + side, n=4)


def upright_axle(b: art.Builder, foot: float):
    """Half of a lorry's rear axle stood on end: the shaft from the engine enters its housing, the wheel hub on top carries the rope's wheel.

    From below: a clamp on the slab, the axle tube, the housing with its round cover, the tube again, the brake with its drum.
    """
    b.lathe((0, foot, 0), (0, 1, 0), [(0.0, 0.0), (0.150, 0.0), (0.150, 0.020), (0.085, 0.024), (0.076, 0.070), (0.060, 0.074), (0.058, 0.18), (0.070, 0.23), (0.110, 0.29), (0.0, 0.32)], [PAINT] * 9, segments=28)
    ring(b, (0, foot + 0.020, 0), (0, 1, 0), 0.118, 6, 0.011, turn=0.25)
    y = AXLE
    # The housing: a flat drum about the line's direction, blended into both tubes.
    b.lathe((0, y, 0), (0, 0, 1), [(0.0, -0.118), (0.090, -0.118), (0.128, -0.098), (0.168, -0.066), (0.178, -0.052), (0.178, 0.052), (0.186, 0.056), (0.186, 0.072), (0.176, 0.076), (0.160, 0.096), (0.110, 0.122), (0.052, 0.134), (0.0, 0.136)], PAINT, segments=40)
    ring(b, (0, y, 0.0735), (0, 0, 1), 0.178, 12, 0.0085, height=0.011, turn=0.5)
    b.lathe((0.055, y - 0.075, 0.112), (0, 0, 1), [(0.024, 0.0), (0.024, 0.014), (0.016, 0.020), (0.0, 0.020)], "TrimLift:brass", segments=12)  # the oil plug
    b.lathe((0, y, 0), (0, 1, 0), [(0.126, 0.112), (0.098, 0.138), (0.074, 0.172), (0.060, 0.205), (0.056, 0.230)], PAINT, segments=28)
    # The nose with the pinion's bearing, and the joint of the shaft.
    b.lathe((0, y, 0), (0, 0, -1), [(0.128, 0.090), (0.108, 0.140), (0.086, 0.210), (0.080, 0.255), (0.092, 0.258), (0.092, 0.278), (0.044, 0.282), (0.040, 0.300)], PAINT, segments=28)
    ring(b, (0, y, -0.278), (0, 0, -1), 0.074, 6, 0.007, height=0.009)
    for k in range(4):
        a = math.tau * (k + 0.5) / 4
        c, s = math.cos(a), math.sin(a)
        b.plate([(c * 0.076, y + s * 0.076, -0.255), (c * 0.150, y + s * 0.150, -0.075), (c * 0.110, y + s * 0.110, -0.075), (c * 0.060, y + s * 0.060, -0.255)], (-s, c, 0), 0.012, PAINT, bevel=0.003)
    # The brake: a back plate that stands still, the drum that turns with the wheel.
    b.lathe((0, 0.716, 0), (0, 1, 0), [(0.056, 0.0), (0.085, 0.004), (0.200, 0.014), (0.204, 0.020), (0.200, 0.026), (0.05, 0.026)], PAINT, segments=40)
    b.lathe((0, 0.748, 0), (0, 1, 0), [(0.186, 0.0), (0.198, 0.0), (0.200, 0.010), (0.192, 0.014), (0.192, 0.026), (0.200, 0.030), (0.200, 0.040), (0.192, 0.044), (0.192, 0.056), (0.200, 0.060), (0.198, 0.074), (0.182, 0.086), (0.126, 0.094), (0.112, 0.122), (0.112, 0.156), (0.0, 0.156)], [CAST] * 10 + ["TrimJoinery:iron"] * 5, segments=48)
    ring(b, (0, HUB + 0.082, 0), (0, 1, 0), 0.099, 8, 0.0105, height=0.018)
    b.lathe((0, HUB + 0.078, 0), (0, 1, 0), [(0.062, 0.0), (0.062, 0.040), (0.056, 0.052), (0.030, 0.060), (0.0, 0.061)], CAST, segments=24)  # the grease cap


def plain_axle(b: art.Builder, foot: float):
    """The return's axle: a bearing housing on its plate, and the flange that carries the wheel. It only turns, nothing drives it."""
    b.lathe((0, foot, 0), (0, 1, 0), [(0.0, 0.0), (0.140, 0.0), (0.140, 0.018), (0.092, 0.022), (0.084, 0.050), (0.078, 0.20), (0.086, 0.215), (0.086, 0.250), (0.070, 0.262), (0.052, 0.266)], PAINT, segments=32)
    ring(b, (0, foot + 0.018, 0), (0, 1, 0), 0.116, 6, 0.010, turn=0.25)
    for k in range(4):
        a = math.tau * (k + 0.5) / 4
        c, q = math.cos(a), math.sin(a)
        b.plate([(c * 0.074, foot + 0.018, q * 0.074), (c * 0.132, foot + 0.018, q * 0.132), (c * 0.092, foot + 0.150, q * 0.092), (c * 0.074, foot + 0.170, q * 0.074)], (-q, 0, c), 0.010, PAINT, bevel=0.002)
    b.tube((0.070, foot + 0.225, 0.045), (0.092, foot + 0.240, 0.060), 0.006, lift.ZINC, sides=8)
    b.lathe((0, 0, 0), (0, 1, 0), [(0.046, foot + 0.25), (0.046, HUB - 0.150), (0.105, HUB - 0.135), (0.112, HUB - 0.120), (0.112, HUB - 0.096), (0.0, HUB - 0.096)], WORN, segments=28)
    ring(b, (0, HUB + 0.082, 0), (0, 1, 0), 0.099, 8, 0.0105, height=0.018)
    b.lathe((0, HUB + 0.078, 0), (0, 1, 0), [(0.062, 0.0), (0.062, 0.040), (0.056, 0.052), (0.030, 0.060), (0.0, 0.061)], CAST, segments=24)


def wheel_stand(b: art.Builder, slab: float, driven: bool = True):
    """What holds the axle: a frame of angles bolted to the slab, its head clamped round the axle under the brake; and the guard round the wheel."""
    top, foot, spread, head = 0.690, slab, 0.43, 0.165
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * spread, foot + 0.012, sz * spread), (sx * head, top, sz * head), lift.angle(0.065, 0.008, flip=sx * sz > 0), PAINT, up=(0, 0, -sz))
            b.box((sx * (spread + 0.02), foot + 0.007, sz * (spread + 0.02)), (0.19, 0.014, 0.19), PAINT, bevel=0.003)
            for bx, bz in ((-0.062, 0.062), (0.062, -0.062), (0.062, 0.062)):
                px, pz = sx * (spread + 0.02 + bx), sz * (spread + 0.02 + bz)
                b.tube((px, foot + 0.014, pz), (px, foot + 0.018, pz), 0.020, lift.ZINC, sides=12)
                b.tube((px, foot + 0.018, pz), (px, foot + 0.032, pz), 0.0135, lift.ZINC, sides=6)
                b.tube((px, foot + 0.032, pz), (px, foot + 0.050, pz), 0.0075, lift.ZINC, sides=8)
    tie = 0.36  # of the way up
    r = spread + (head - spread) * tie
    y = foot + (top - foot) * tie
    for turn in range(4):
        if driven and turn == 2:  # the shaft comes in here
            continue
        with b.push((0, 0, 0), turn * 90):
            b.section((-r, y, r + 0.004), (r, y, r + 0.004), lift.angle(0.045, 0.006), PAINT, up=(0, -1, 0))
            for sx in (-1, 1):
                lift.bolt(b, (sx * (r - 0.030), y - 0.022, r + 0.011), (0, 0, 1), 0.0095)
    for sx in (-1, 1):  # the head: two plates with the axle between them, drawn together by four bolts
        b.plate([(sx * 0.010, top, -0.185), (sx * 0.190, top, -0.185), (sx * 0.190, top, 0.185), (sx * 0.010, top, 0.185), (sx * 0.010, top, 0.060), (sx * 0.060, top, 0.030), (sx * 0.060, top, -0.030), (sx * 0.010, top, -0.060)], (0, 1, 0), 0.016, PAINT, bevel=0.002)
        for sz in (-1, 1):
            b.box((sx * 0.016, top + 0.022, sz * 0.125), (0.012, 0.050, 0.090), PAINT, bevel=0.002)
            lift.bolt(b, (sx * 0.150, top + 0.008, sz * 0.150), (0, 1, 0), 0.010)
    for sz in (-1, 1):
        for dz in (-0.022, 0.022):
            b.tube((-0.040, top + 0.024, sz * 0.125 + dz), (0.040, top + 0.024, sz * 0.125 + dz), 0.008, lift.ZINC, sides=6)
    # The guard: a pipe round the back of the wheel, down into the ground at both ends. Handles that come round lean on it, and
    # nobody's sleeve gets between rope and wheel.
    g, low = RADIUS + 0.165, HUB - 0.06
    arc = [(g * math.cos(a), low, -g * math.sin(a)) for a in (math.radians(44 + 142 * k / 20) for k in range(21))]
    b.pipe([(arc[0][0] + 0.03, -0.35, arc[0][2] + 0.05), (arc[0][0] + 0.02, low - 0.04, arc[0][2] + 0.03), *arc[1:-1], (arc[-1][0] - 0.02, low - 0.04, arc[-1][2] + 0.03), (arc[-1][0] - 0.03, -0.35, arc[-1][2] + 0.05)], 0.0168, lift.ZINC, sides=10, bend=0.07, steps=3)
    for degrees in (54, 90, 126, 180):
        a = math.radians(degrees)
        c, s = math.cos(a), -math.sin(a)
        knee = (c * (g + 0.012), 0.640, s * (g + 0.012))
        b.pipe([(c * 0.19, 0.668, s * 0.19), (c * (g - 0.10), 0.640, s * (g - 0.10)), knee, (c * (g + 0.012), low + 0.016, s * (g + 0.012))], 0.0135, PAINT, sides=8, bend=0.045, steps=3)
        b.lathe((c * (g + 0.004), low, s * (g + 0.004)), (0, 1, 0), [(0.0, -0.020), (0.026, -0.016), (0.026, 0.016), (0.0, 0.020)], PAINT, segments=10)
    b.pipe([(0.200, 0.728, 0.060), (0.232, 0.728, 0.066), (0.236, 0.700, 0.066)], 0.007, lift.ZINC, sides=6, bend=0.012, steps=2)


def crib(b: art.Builder, front: float, back: float, top: float, rng: random.Random):
    """What a tow on a meadow stands on: two squared beams along the line on piles, cross beams let in between, all drawn together by rods."""
    for sx in (-1, 1):
        faces = b.box((sx * 0.45, top - 0.105, (front + back) / 2), (0.215, 0.210, front - back), HEWN, bevel=0.012)
        kit.end_grain(b, faces[4:6], rng)
        for z in (back + 0.22, 0.42, front - 0.16):
            slope.log(b, (sx * 0.45, -st.DEEP, z), (sx * 0.45, top - 0.20, z), 0.105, 0.098, WOOD, sides=12, seed=z + sx, step=0.4)
    for sx in (-1, 1):  # what holds it against the ropes' pull: oak stakes driven before the beams, wired to them
        slope.log(b, (sx * 0.45, -st.DEEP, front + 0.110), (sx * 0.45, top + 0.24, front + 0.085), 0.090, 0.082, OLD, sides=14, seed=9.0 + sx, step=0.2)
        for y in (top - 0.02, top + 0.005):
            b.pipe([(sx * 0.45 - 0.125, y, front - 0.30), (sx * 0.45 - 0.105, y + 0.02, front + 0.02), (sx * 0.45 - 0.085, y + 0.03, front + 0.13), (sx * 0.45, y + 0.03, front + 0.196), (sx * 0.45 + 0.085, y + 0.03, front + 0.13), (sx * 0.45 + 0.105, y + 0.02, front + 0.02), (sx * 0.45 + 0.125, y, front - 0.30)], 0.0065, lift.STEEL, sides=6, bend=0.05, steps=3)
    for z in (back + 0.16, 0.0, 0.62, front - 0.14):
        b.box((0, top - 0.095 - (0.0 if z == 0.0 else 0.012), z), (0.684, 0.170, 0.190), OLD if z else HEWN, bevel=0.010)
        for sx in (-1, 1):  # the rod's end on the outside of the long beam
            slope.nail(b, (sx * 0.558, top - 0.105, z), (sx, 0, 0), 0.030, CAST)
            lift.bolt(b, (sx * 0.560, top - 0.105, z), (sx, 0, 0), 0.014)


def guide(b: art.Builder, z: float, top: float, way: int = 1):
    """The guide wheels: a frame on the crib that holds one small wheel over each rope. They press the ropes down to the big wheel's level,
    so that they enter its groove straight; beyond them the ropes climb. `way` is the side of the line."""
    r, y = 0.095, HUB + 0.009 + 0.095
    for sx in (-1, 1):
        x = sx * 0.45
        b.section((x, top + 0.012, z), (x, y + 0.165, z), lift.channel(0.080, 0.042, 0.007, flip=sx < 0), PAINT, up=(0, 0, 1))
        b.box((x, top + 0.007, z), (0.170, 0.014, 0.170), PAINT, bevel=0.003)
        for bx, bz in ((-0.060, 0.060), (0.060, -0.060), (-0.060, -0.060), (0.060, 0.060)):
            lift.bolt(b, (x + bx, top + 0.014, z + bz), (0, 1, 0), 0.012, height=0.016)
        # The stay: the ropes pull the axle's head up the hill, and this carries it into the crib.
        b.section((sx * 0.150, 0.672, way * 0.150), (sx * 0.440, top + 0.10, z - way * 0.045), lift.angle(0.050, 0.007, flip=sx * way > 0), PAINT, up=(0, 1, 0))
        b.section((x, y + 0.120, z - way * 0.030), (x, top + 0.015, z - way * 0.62), lift.angle(0.045, 0.006, flip=sx * way > 0), PAINT, up=(0, 1, 0))
        b.box((x, top + 0.007, z - way * 0.635), (0.120, 0.014, 0.120), PAINT, bevel=0.002)
        for bx in (-0.038, 0.038):
            lift.bolt(b, (x + bx, top + 0.014, z - way * 0.650), (0, 1, 0), 0.011, height=0.014)
        lift.bolt(b, (x + sx * 0.008, y + 0.105, z - way * 0.012), (sx, 0, 0), 0.010)
        # The wheel hangs in a fork under the cross channel, its rubber groove on the rope's back.
        w = sx * HALF
        b.lathe((w, y, z), (1, 0, 0), [(r - 0.030, -0.026), (r + 0.010, -0.030), (r + 0.020, -0.026), (r + 0.020, -0.020), (r + 0.002, -0.010), (r, -0.004), (r, 0.004), (r + 0.002, 0.010), (r + 0.020, 0.020), (r + 0.020, 0.026), (r + 0.010, 0.030), (r - 0.030, 0.026), (r - 0.024, 0.008), (r - 0.024, -0.008), (r - 0.030, -0.026)],
                [CAST, CAST, WORN, WORN, RUBBER, RUBBER, RUBBER, WORN, WORN, CAST, CAST, CAST, CAST, CAST], segments=36)
        b.lathe((w, y, z), (1, 0, 0), [(0.0, -0.036), (0.030, -0.036), (0.034, -0.026), (r - 0.026, -0.007), (r - 0.026, 0.007), (0.034, 0.026), (0.030, 0.036), (0.0, 0.036)], CAST, segments=24)
        b.tube((w - 0.066, y, z), (w + 0.066, y, z), 0.0105, lift.ZINC, sides=10)
        for side in (-1, 1):
            b.plate([(w + side * 0.046, y - 0.028, z - 0.024), (w + side * 0.046, y - 0.028, z + 0.024), (w + side * 0.046, y + 0.135, z + 0.034), (w + side * 0.046, y + 0.135, z - 0.034)], (side, 0, 0), 0.007, PAINT, bevel=0.0015)
            b.tube((w + side * 0.053, y, z), (w + side * 0.066, y, z), 0.0165, lift.ZINC, sides=6)
        for dz in (-0.022, 0.022):
            lift.bolt(b, (w, y + 0.168, z + dz), (0, 1, 0), 0.010)
        b.box((w, y + 0.139, z), (0.108, 0.010, 0.072), PAINT, bevel=0.002)
    b.section((-HALF - 0.075, y + 0.144, z + 0.036), (HALF + 0.075, y + 0.144, z + 0.036), [(0.0, 0.0), (0.072, 0.0), (0.072, 0.007), (0.007, 0.007), (0.007, 0.024), (0.0, 0.024)], PAINT, up=(0, 1, 0))
    b.box((0, y + 0.156, z), (2 * HALF + 0.15, 0.024, 0.072), PAINT, bevel=0.003)


def cardan(b: art.Builder, z0: float, z1: float, y: float = AXLE):
    """The shaft between engine and axle, a joint with its cross at each end, and the sliding piece that lets it breathe."""
    for z, out in ((z0, 1), (z1, -1)):
        b.lathe((0, y, z), (0, 0, out), [(0.0, 0.0), (0.078, 0.0), (0.078, 0.012), (0.052, 0.016), (0.040, 0.030), (0.0, 0.030)], CAST, segments=24)
        ring(b, (0, y, z + out * 0.012), (0, 0, out), 0.063, 4, 0.0065, height=0.009, turn=0.5)
        m = z + out * 0.066
        for sx in (-1, 1):
            b.beam((sx * 0.036, y, z + out * 0.022), (sx * 0.036, y, m + out * 0.022), 0.040, 0.014, CAST, up=(0, 1, 0), bevel=0.004)
            b.beam((0, y + sx * 0.036, m - out * 0.022), (0, y + sx * 0.036, m + out * 0.052), 0.040, 0.014, CAST, up=(1, 0, 0), bevel=0.004)
        b.tube((-0.050, y, m), (0.050, y, m), 0.0125, WORN, sides=12)
        b.tube((0, y - 0.050, m), (0, y + 0.050, m), 0.0125, WORN, sides=12)
        b.lathe((0, y, m + out * 0.040), (0, 0, out), [(0.0, 0.0), (0.045, 0.0), (0.045, 0.012), (0.034, 0.030), (0.0, 0.030)], CAST, segments=20)
    a, c = z0 + 0.13, z1 - 0.13
    middle = a + (c - a) * 0.62
    b.tube((0, y, a - 0.01), (0, y, middle), 0.034, PAINT, sides=18, caps=False)
    b.lathe((0, y, middle), (0, 0, 1), [(0.034, -0.012), (0.043, -0.008), (0.043, 0.030), (0.037, 0.036), (0.024, 0.040)], CAST, segments=20)
    b.tube((0, y, middle + 0.02), (0, y, c + 0.01), 0.0235, WORN, sides=16, caps=False)


def engine(b: art.Builder, x: float, y: float, z: float):
    """A petrol engine of the 1930s out of a lorry, bedded on two sleepers, radiator to the back wall. Its shaft leaves along +Z."""
    with b.push((x, y, z)):
        for sx in (-1, 1):
            b.box((sx * 0.24, 0.09, -0.05), (0.15, 0.18, 1.45), HEWN, bevel=0.010)
        b.box((0, 0.30, 0), (0.36, 0.24, 0.80), lift.GREY, bevel=0.030)  # the sump and crankcase
        b.box((0, 0.545, -0.02), (0.27, 0.27, 0.70), lift.GREY, bevel=0.018)
        b.box((0, 0.715, -0.02), (0.25, 0.075, 0.68), "TrimJoinery:iron", bevel=0.012)
        for k in range(4):  # plugs with their leads, and the manifold's four branches
            zz = -0.26 + 0.16 * k
            b.tube((0.05, 0.75, zz), (0.05, 0.81, zz), 0.011, lift.ZINC, sides=6)
            b.pipe([(0.05, 0.81, zz), (0.10, 0.88, zz), (0.15, 0.86, 0.02), (0.17, 0.62, 0.02)], 0.005, st.CABLE, sides=4, bend=0.04, steps=1, caps=False)
            b.pipe([(-0.13, 0.62, zz), (-0.22, 0.62, zz), (-0.24, 0.55, zz)], 0.022, "TrimJoinery:iron", sides=7, bend=0.03, steps=1)
        b.tube((-0.24, 0.55, -0.34), (-0.24, 0.55, 0.30), 0.032, "TrimJoinery:iron", sides=8)
        b.pipe([(-0.24, 0.55, -0.32), (-0.24, 0.55, -0.50), (-0.24, 1.30, -0.50), (-0.24, 2.98, -0.50)], 0.038, lift.STEEL, sides=16, bend=0.10, steps=3)
        b.lathe((-0.24, 2.44, -0.50), (0, 1, 0), [(0.135, 0.0), (0.120, 0.055), (0.052, 0.19), (0.046, 0.20)], lift.ZINC, segments=24)  # the flashing where it leaves the roof
        b.lathe((-0.24, 2.98, -0.50), (0, 1, 0), [(0.0, 0.052), (0.082, 0.052), (0.086, 0.058), (0.0, 0.098)], lift.STEEL, segments=24)
        for k in range(3):
            a = math.tau * k / 3
            b.beam((-0.24 + math.cos(a) * 0.036, 2.95, -0.50 + math.sin(a) * 0.036), (-0.24 + math.cos(a) * 0.055, 3.040, -0.50 + math.sin(a) * 0.055), 0.012, 0.003, lift.STEEL, up=(-math.sin(a), 0, math.cos(a)))
        b.lathe((0.17, 0.50, 0.02), (0, 1, 0), [(0.045, 0.0), (0.045, 0.07), (0.055, 0.075), (0.055, 0.13), (0.0, 0.145)], "TrimJoinery:iron", segments=10)  # distributor
        b.lathe((0.0, 0.80, 0.22), (0, 1, 0), [(0.030, -0.04), (0.030, 0.02), (0.080, 0.035), (0.080, 0.105), (0.0, 0.13)], lift.GREEN, segments=14)  # carburettor and its air cleaner
        # Radiator, its header tank and the fan.
        b.box((0, 0.56, -0.62), (0.56, 0.60, 0.075), "TrimJoinery:iron", bevel=0.008)
        for k in range(9):
            b.box((-0.24 + 0.06 * k, 0.54, -0.578), (0.012, 0.50, 0.012), lift.ZINC)
        b.box((0, 0.885, -0.62), (0.58, 0.085, 0.10), "TrimLift:brass", bevel=0.014)
        b.lathe((0, 0.925, -0.62), (0, 1, 0), [(0.028, 0.0), (0.028, 0.03), (0.036, 0.032), (0.036, 0.052), (0.0, 0.058)], "TrimLift:brass", segments=10)
        b.tube((0, 0.53, -0.38), (0, 0.53, -0.50), 0.030, lift.STEEL, sides=8)
        for k in range(4):
            a = math.tau * k / 4 + 0.3
            b.beam((0, 0.53, -0.49), (math.cos(a) * 0.20, 0.53 + math.sin(a) * 0.20, -0.485), 0.060, 0.006, lift.GREEN, up=(0.5, 0.2, 1))
        # Bell housing, gearbox with its lever, and the drum brake.
        b.lathe((0, 0.36, 0.38), (0, 0, 1), [(0.0, 0.0), (0.20, 0.0), (0.21, 0.04), (0.17, 0.14), (0.0, 0.15)], lift.GREY, segments=18)
        b.box((0, 0.34, 0.62), (0.21, 0.24, 0.30), lift.GREY, bevel=0.020)
        b.pipe([(0.02, 0.46, 0.60), (0.04, 0.72, 0.56), (0.03, 0.92, 0.64)], 0.010, lift.STEEL, sides=6, bend=0.08, steps=2)
        b.lathe((0.03, 0.935, 0.645), (0, 1, 0), [(0.0, -0.022), (0.018, -0.016), (0.024, 0.0), (0.018, 0.016), (0.0, 0.022)], "TrimLift:black", segments=9)


def shed(b: art.Builder, rng: random.Random, snow: float):
    """The engine shed: boarded, its double door standing open towards the wheel so the driver sees the line."""
    w, d, wall, ridge, plinth = 2.30, 2.15, 2.02, 2.86, 0.16
    pitch = math.degrees(math.atan2(ridge - wall, w / 2))
    roof = kit.Roof(ridge=ridge, pitch=pitch, half_width=w / 2 + 0.30, z0=-d / 2 - 0.30, z1=d / 2 + 0.34)
    kit.plinth(b, w + 0.06, d + 0.06, plinth, below=st.DEEP, seed=21)
    tones = kit.GREY * 3 + ("TrimTimber:brown0",)
    walls = {"front": kit.Wall(b, (-w / 2, 0, d / 2), 0, w), "right": kit.Wall(b, (w / 2, 0, d / 2), 90, d), "back": kit.Wall(b, (w / 2, 0, -d / 2), 180, w), "left": kit.Wall(b, (-w / 2, 0, -d / 2), 270, d)}
    x0, x1, head = 0.60, 1.60, 1.86  # the doorway: its middle is where the shaft leaves
    holes = {"front": [(x0, plinth - 0.05, x1, head)], "right": [(0.62, 1.05, 1.32, 1.65)], "back": [(0.80, 1.05, 1.50, 1.65)]}
    for name, frame in walls.items():
        gable = name in ("front", "back")
        top = (lambda x: roof.y(x - w / 2) - 0.015) if gable else (lambda x: roof.y(w / 2) - 0.015)
        with frame:
            kit.board_wall(b, frame, plinth - 0.05, top, rng, tip=0.02, board=0.23, openings=holes.get(name, ()), storey=0.0)
            seen = [(a, c, e - a, f - c) for a, c, e, f in holes.get(name, ())] if name in ("right", "back") else []
            if name == "front":  # the inside of the wall either side of the doorway
                for a, e in ((0.0, x0), (x1, w)):
                    b.poly([(e, plinth, -0.012), (a, plinth, -0.012), (a, top(a), -0.012), (e, top(e), -0.012)], tones[0])
            else:
                st.lining(b, frame.length, plinth, top, seen, rng, tones)
            for a, c, ww, hh in seen:
                kit.casement(b, a, c, ww, hh, "glassDark", rng, shutters=False, reveal=0.05, bars=1)
    b.poly([(-w / 2, plinth + 0.005, d / 2), (w / 2, plinth + 0.005, d / 2), (w / 2, plinth + 0.005, -d / 2), (-w / 2, plinth + 0.005, -d / 2)], HEWN)
    kit.roof_frame(b, roof, w / 2, -d / 2, d / 2, rng, purlins=(0.0, 0.94), rafter=0.72)
    if snow:
        for side in (-1, 1):
            edge = [roof.at(side, roof.length + 0.04, roof.z0, 0.035), roof.at(side, roof.length + 0.04, roof.z1, 0.035), roof.at(side, 0.0, roof.z1, 0.035), roof.at(side, 0.0, roof.z0, 0.035)]
            b.roof_plane(*(edge if side > 0 else [edge[1], edge[0], edge[3], edge[2]]), 0.034, "ShingleRoof")
        kit.snow_roof(b, roof, snow * 0.62, SNOW_SEED, holes=((-0.29, -0.10, 0.13),), nz=30, ns=26)
        kit.icicles(b, roof, rng, longest=0.20)
    else:
        kit.shingles(b, roof, rng)
    # Two ledged leaves folded back against the front, on strap hinges.
    with walls["front"]:
        for hinge, side, yaw in ((x0 - 0.02, -1, 9.0), (x1 + 0.02, 1, -14.0)):
            leaf = (x1 - x0) / 2
            with b.push((hinge, 0, 0.055), yaw=yaw):
                edges = [0.0, 0.115, 0.255, 0.375, leaf]
                for k, (a, c) in enumerate(zip(edges, edges[1:])):
                    foot, top_ = plinth + 0.012 + rng.uniform(0.0, 0.014), head - 0.020 - rng.uniform(0.0, 0.010)
                    b.box((side * (a + c) / 2, (foot + top_) / 2, rng.uniform(-0.001, 0.001)), (c - a - 0.005, top_ - foot, 0.026), tones[(k + (side > 0)) % 3 if k != 2 else 3], bevel=0.003)
                for y in (plinth + 0.27, head - 0.27):
                    b.box((side * leaf / 2, y - 0.012, 0.0245), (leaf - 0.05, 0.100, 0.023), tones[1], bevel=0.005)
                    reach = leaf * 0.88
                    strap = [(0.0, -0.019), (reach - 0.05, -0.013), (reach - 0.022, -0.021), (reach, 0.0), (reach - 0.022, 0.021), (reach - 0.05, 0.013), (0.0, 0.019)]
                    b.plate([(side * u, y + 0.050 + v, 0.036) for u, v in strap][:: side], (0, 0, 1), 0.007, CAST, bevel=0.0015)
                    b.box((side * leaf / 2, y + 0.050, 0.0245), (leaf - 0.05, 0.030, 0.023), tones[1], bevel=0.003)
                    for u in (0.06, 0.19, 0.32, reach - 0.028):
                        lift.bolt(b, (side * u, y + 0.050, 0.043), (0, 0, 1), 0.0075, height=0.006)
                    b.tube((0.0, y + 0.018, 0.040), (0.0, y + 0.082, 0.040), 0.013, CAST, sides=12)  # the hinge's eye on its hook
                b.beam((side * 0.045, plinth + 0.335, 0.0245), (side * (leaf - 0.045), head - 0.335, 0.0245), 0.090, 0.022, tones[0], up=(0, 0, 1), bevel=0.004)
                for y, u in ((plinth + 0.27, 0.05), (plinth + 0.27, 0.43), (head - 0.27, 0.05), (head - 0.27, 0.43), (plinth + 0.38, 0.09), (head - 0.38, 0.41)):
                    slope.nail(b, (side * u, y - 0.012, 0.036), (0, 0, 1), material="TrimJoinery:iron")
        for y in (0.98, ):  # the hasp that closes them
            b.box((x1 + leaf - 0.02, y, 0.080), (0.020, 0.10, 0.008), CAST, bevel=0.002)
        b.picture(w / 2 - 0.42, 2.06, 0.75, 0.25, 0.066, 0.024, "TrimSigns:seillift", "TrimJoinery:stain", margin=0.02)
    return walls, roof


def jerrycan(b: art.Builder, x: float, y: float, z: float, yaw: float, paint: str = "TrimLift:greenWorn"):
    """A pressed petrol can: rounded edges, the cross ribs on its sides, three handles and a clamped spout."""
    with b.push((x, y, z), yaw):
        w, h, d = 0.165, 0.435, 0.345
        b.box((0, h / 2, 0), (w, h, d), paint, bevel=0.034)
        b.lathe((0, h / 2, 0), (0, 0, 1), [(0.02, -d / 2 - 0.004), (0.02, -d / 2)], paint, segments=8)
        for sx in (-1, 1):
            for a, c in (((0.075, 0.10), (h - 0.075, -0.10)), ((0.075, -0.10), (h - 0.075, 0.10))):
                b.beam((sx * (w / 2 + 0.001), a[0], a[1]), (sx * (w / 2 + 0.001), c[0], c[1]), 0.022, 0.009, paint, up=(0, 0, 1), bevel=0.003)
        for sx in (-0.045, 0.0, 0.045):
            b.pipe([(sx, h - 0.004, -0.085), (sx, h + 0.040, -0.070), (sx, h + 0.040, 0.055), (sx, h - 0.004, 0.070)], 0.0075, paint, sides=8, bend=0.02, steps=3)
        b.lathe((0, h - 0.012, 0.118), (0, 0.80, 0.60), [(0.030, 0.0), (0.030, 0.034), (0.034, 0.036), (0.034, 0.050), (0.0, 0.054)], lift.ZINC, segments=16)


def snow_shovel(b: art.Builder, foot, head):
    """A sheet-iron shovel leaning where it was left: an ash shaft with a crosspiece, a dished blade held by a socket."""
    length = math.dist(foot, head)
    up = tuple((q - p) / length for p, q in zip(foot, head))
    side = (1.0, 0.0, 0.0)
    b.push_axes(foot, tuple(v - up[0] * w for v, w in zip(side, up)), up)
    b.tube((0, 0.34, 0.012), (0, length - 0.03, 0), 0.0165, WOOD, sides=12, radius_b=0.0150)
    b.lathe((0, length - 0.02, 0), (1, 0, 0), [(0.0, -0.070), (0.013, -0.066), (0.016, -0.03), (0.0165, 0.0), (0.016, 0.03), (0.013, 0.066), (0.0, 0.070)], WOOD, segments=12)
    dish = lambda u, v: ((u - 0.5) * (0.30 - 0.03 * v), 0.40 * v, 0.030 - 0.055 * math.sin(math.pi * u) ** 0.8 * (0.35 + 0.65 * v) + 0.05 * v * v)  # noqa: E731
    b.sheet(dish, 12, 8, WORN, facing=(0, 0, 1))
    b.sheet(lambda u, v: (dish(u, v)[0], dish(u, v)[1], dish(u, v)[2] - 0.0022), 12, 8, WORN, facing=(0, 0, -1))
    b.lathe((0, 0.30, 0.016), (0, 1, 0), [(0.004, 0.0), (0.017, 0.05), (0.0205, 0.10), (0.0205, 0.20), (0.018, 0.202)], WORN, segments=12)
    b.tube((-0.024, 0.45, 0.010), (0.024, 0.45, 0.010), 0.004, lift.ZINC, sides=6)
    b.pop()


def clods(b: art.Builder, rng: random.Random, x: float, z: float, spread: float, count: int, size: float):
    """Lumps where snow was thrown from a shovel, the small ones farthest out."""
    for _ in range(count):
        a, d = rng.uniform(0, math.tau), spread * rng.random() ** 0.6
        slope.snow_lump(b, x + math.cos(a) * d, z + math.sin(a) * d, size * (1.15 - 0.75 * d / spread) * rng.uniform(0.55, 1.1), rng.uniform(1, 90))


def drive(snow: float = 0.0) -> art.Builder:
    """The drive: an engine in its shed, a shaft, half a lorry axle stood on end, and the level wheel on top of it."""
    b = art.Builder(finish=True)
    rng = random.Random(1949)
    slab = 0.14
    crib(b, GUIDE + 0.20, -0.74, slab, rng)
    upright_axle(b, slab)
    tow_wheel(b, HUB, RADIUS)
    wheel_stand(b, slab)
    guide(b, GUIDE, slab)
    with b.push((SHED_X, 0, SHED_Z)):
        shed(b, rng, snow)
    ez = -2.12
    engine(b, 0.0, AXLE - 0.34, ez)
    cardan(b, ez + 0.77, -0.300)
    # Boards beside the turning shaft keep skis and trouser legs out; from above one sees it turn, and gets at its joints with the grease gun.
    for sx in (-1, 1):
        for z in (-1.18, -0.58):
            b.box((sx * 0.175, (AXLE + 0.02 - st.DEEP) / 2, z), (0.055, AXLE + 0.02 + st.DEEP, 0.075), HEWN, bevel=0.005)
        for k, y in enumerate((AXLE - 0.185, AXLE - 0.045)):
            b.box((sx * 0.213, y, -0.88 + 0.012 * k * sx), (0.022, 0.128, 0.76), WOOD if (sx + k) % 2 else OLD, bevel=0.004)
            for z in (-1.18, -0.58):
                slope.nail(b, (sx * 0.225, y, z), (sx, 0, 0), material="TrimJoinery:iron")
    # The hand brake by the door: a lever on its quadrant, a rod to the drum.
    lx, lz = 0.47, -1.18
    b.box((lx, (0.10 - st.DEEP) / 2, lz), (0.18, 0.10 + st.DEEP, 0.34), HEWN, bevel=0.010)
    for sx in (-1, 1):
        b.plate([(lx + sx * 0.015, 0.10, lz - 0.055), (lx + sx * 0.015, 0.10, lz + 0.055), (lx + sx * 0.015, 0.165, lz + 0.022), (lx + sx * 0.015, 0.165, lz - 0.022)], (1, 0, 0), 0.007, PAINT, bevel=0.0015)
        b.box((lx + sx * 0.030, 0.105, lz), (0.034, 0.008, 0.120), PAINT, bevel=0.001)
        lift.bolt(b, (lx + sx * 0.034, 0.109, lz + 0.040 * sx), (0, 1, 0), 0.007, height=0.008)
    lift.bolt(b, (lx + 0.019, 0.138, lz), (1, 0, 0), 0.009)
    teeth = [(0.300 + (0.012 if k % 2 else 0.0), 8.0 - 3.0 * k) for k in range(15)]
    sector = [(lx + 0.012, 0.138 + r * math.cos(math.radians(d)), lz + r * math.sin(math.radians(d))) for r, d in teeth] + [(lx + 0.012, 0.138 + 0.268 * math.cos(math.radians(d)), lz + 0.268 * math.sin(math.radians(d))) for d in (-34, -20, -6, 8)]
    b.plate(sector, (1, 0, 0), 0.007, CAST)
    b.beam((lx + 0.012, 0.14, lz + 0.02), (lx + 0.012, 0.138 + 0.275 * math.cos(math.radians(4)), lz + 0.275 * math.sin(math.radians(4))), 0.022, 0.007, CAST, up=(0, 0, 1))
    b.beam((lx, 0.12, lz - 0.01), (lx, 0.95, lz - 0.26), 0.034, 0.012, PAINT, up=(0, 0, 1), bevel=0.003)
    b.tube((lx, 0.92, lz - 0.251), (lx, 1.09, lz - 0.302), 0.0165, WORN, sides=12)
    b.lathe((lx, 1.09, lz - 0.302), (0, 0.957, -0.288), [(0.0165, -0.004), (0.021, 0.004), (0.017, 0.018), (0.0, 0.022)], WORN, segments=12)
    b.pipe([(lx, 0.90, lz - 0.225), (lx, 0.99, lz - 0.225), (lx, 1.06, lz - 0.255)], 0.0055, WORN, sides=6, bend=0.03, steps=2)
    b.tube((lx, 0.33, lz - 0.070), (0.236, 0.700, 0.066), 0.0080, lift.ZINC, sides=8)
    for at, sx in (((lx, 0.33, lz - 0.070), 1), ((0.236, 0.700, 0.066), 1)):
        b.lathe(at, (1, 0, 0), [(0.0, -0.016), (0.015, -0.014), (0.015, 0.014), (0.0, 0.016)], lift.ZINC, segments=10)
    # Petrol: a drum with its hand pump, two cans on a plank.
    dx, dz = -1.72, -1.24
    with b.push((dx, 0, dz)):
        st.block(b, 0, 0, 0.05, 0.72, 0.72, 0.02)
        b.lathe((0, 0.05, 0), (0, 1, 0), [(0.0, 0.012), (0.275, 0.012), (0.290, 0.0), (0.292, 0.02), (0.285, 0.04), (0.285, 0.262), (0.291, 0.274), (0.298, 0.288), (0.291, 0.302), (0.285, 0.314), (0.285, 0.562), (0.291, 0.574), (0.298, 0.588), (0.291, 0.602), (0.285, 0.614), (0.285, 0.84), (0.292, 0.86), (0.290, 0.88), (0.275, 0.868), (0.0, 0.868)], lift.ZINC, segments=48)
        b.lathe((0.13, 0.917, 0.10), (0, 1, 0), [(0.034, 0.0), (0.034, 0.010), (0.028, 0.012), (0.028, 0.024), (0.0, 0.028)], "TrimLift:brass", segments=16)
        b.lathe((-0.10, 0.917, -0.08), (0, 1, 0), [(0.040, 0.0), (0.040, 0.016), (0.024, 0.020), (0.024, 0.20), (0.034, 0.205), (0.034, 0.30), (0.012, 0.315), (0.0, 0.315)], CAST, segments=18)
        b.pipe([(-0.10, 1.17, -0.08), (-0.10, 1.17, 0.10), (-0.10, 1.10, 0.33), (-0.10, 0.86, 0.36)], 0.014, "TrimLift:rubber", sides=10, bend=0.07, steps=4)
        b.lathe((-0.10, 0.865, 0.36), (0, -1, 0), [(0.0, -0.012), (0.018, -0.012), (0.018, 0.030), (0.010, 0.036), (0.010, 0.135), (0.007, 0.137), (0.0, 0.137)], lift.ZINC, segments=12)
        b.box((-0.10, 0.80, 0.318), (0.030, 0.045, 0.060), lift.ZINC, bevel=0.003)
        b.pipe([(-0.10, 1.225, -0.08), (-0.10, 1.265, -0.08), (0.05, 1.265, -0.08), (0.05, 1.330, -0.08)], 0.008, WORN, sides=8, bend=0.014, steps=2)
        b.tube((0.05, 1.300, -0.08), (0.05, 1.390, -0.08), 0.013, HEWN, sides=10)
        for k, (cx, cz) in enumerate(((0.50, 0.08), (0.53, 0.33))):
            jerrycan(b, cx, 0.045, cz, 8.0 * (1 - 2 * k), ("TrimLift:greenWorn", CAST)[k])
        b.box((0.515, 0.0, 0.205), (0.34, 0.09, 0.60), WOOD, bevel=0.006)
    snow_shovel(b, (-1.13, 0.0, -1.06), (-1.03, 1.34, -1.40))
    fence = [(1.72, -0.42), (1.76, 0.62), (1.74, 1.62)]
    slope.plank_fence(b, fence, rng, below=st.DEEP, side=-1, snow=snow * 0.30, planks=st.PLANKS, post=kit.GREY[0], iron="TrimJoinery:iron")
    if snow:
        rime(b, HUB, RADIUS)
        slope.snow_disc(b, dx, 0.915, dz, 0.288, snow * 0.23, 8.0, over=0.022)
        for x0, x1, z0, z1, k in ((-0.55, -0.35, 0.98, 1.24, 1), (0.36, 0.55, 0.80, 1.20, 2), (0.35, 0.55, -0.72, -0.56, 3), (-0.55, -0.36, -0.10, 0.22, 4), (-0.30, 0.31, 1.33, 1.50, 5)):
            slope.snow_pad(b, x0, x1, z0, z1, slab - (0.022 if k == 5 else 0.0), snow * (0.10 + 0.03 * (k % 3)), 30.0 + k)  # leftovers on the beams
        slope.snow_heap(b, -1.62, 0.78, 0.60, 1.15, 0.34, 21.0, yaw=12.0, below=st.DEEP * 0.3)  # what was cleared from the machine
        slope.snow_heap(b, 0.0, 0.32, 0.36, 0.52, 0.17, 27.0, below=0.5, rings=9, sides=24)  # and what drifted in between the beams again
        for cx, cz, spread, count, size in ((-1.45, 0.70, 1.00, 15, 0.070), (0.35, 1.95, 0.65, 6, 0.045), (-0.95, -0.92, 0.42, 4, 0.045)):
            clods(b, rng, cx, cz, spread, count, size)
        for k, (x, z) in enumerate(fence):
            slope.snow_mound(b, x, z, 0.36, 0.40, 0.12, 12.0 + 3.3 * k, below=0.8)
        with b.push((SHED_X, 0, SHED_Z)):
            slope.snow_bank(b, (-1.20, -1.125, 1.20, 1.125), (-2.45, -2.45, 2.25, 1.55), lambda side, x: 0.03 if side == "front" else 0.13 if side == "right" else 0.27, 6.0, step=0.24, rows=13)
    return b


def ret(snow: float = 0.0) -> art.Builder:
    """The return: the same wheel on a skid between logs, hauled uphill by a crate of stones on a gallows."""
    b = art.Builder(finish=True)
    rng = random.Random(1948)
    base_x = 0.0
    # The skid's bed: two logs along the line on cross sleepers that are let into the ground.
    for sx in (-1, 1):
        pole(b, (base_x + sx * 0.46, 0.20, -1.35), (base_x + sx * 0.46, 0.20, 1.55), 0.115, 0.92)
        for z in (-1.05, 1.25):  # stakes hold the logs
            for side in (-1, 1):
                pole(b, (base_x + sx * 0.46 + side * 0.165, -st.DEEP, z), (base_x + sx * 0.46 + side * 0.155, 0.40 + 0.04 * side, z), 0.045, 0.9, OLD, 8)
    for z in (-1.05, 0.10, 1.25):
        b.box((base_x, 0.03 - st.DEEP / 2 + 0.03, z), (1.55, st.DEEP + 0.06, 0.20), HEWN, bevel=0.012)
    skid = 0.42
    for sx in (-1, 1):
        b.box((base_x + sx * 0.46, 0.365, 0), (0.17, 0.11, 1.42), HEWN, bevel=0.012)
    for z in (-0.52, 0.0, 0.52):
        b.box((base_x, skid - 0.03, z), (1.16, 0.09, 0.20), WOOD, bevel=0.008)
    plain_axle(b, skid + 0.015)
    tow_wheel(b, HUB, RADIUS)
    wheel_stand(b, skid + 0.015, driven=False)
    guide(b, -GUIDE, 0.32, way=-1)
    # The gallows and its box of stones.
    z = 2.62
    for sx in (-1, 1):
        pole(b, (base_x + sx * 0.66, -st.DEEP, z), (base_x + sx * 0.58, 2.92, z), 0.095, 0.82)
        pole(b, (base_x + sx * 0.62, -st.DEEP * 0.75, z + 1.32), (base_x + sx * 0.58, 2.35, z + 0.10), 0.070, 0.85, OLD, 9)
        pegged(b, (base_x + sx * 0.58, 2.38, z + 0.08), (1, 0, 0), 0.26)
    b.box((base_x, 2.80, z), (1.72, 0.17, 0.15), HEWN, bevel=0.010)
    for sx in (-1, 1):
        pegged(b, (base_x + sx * 0.585, 2.80, z), (0, 0, 1), 0.32)
        b.beam((base_x + sx * 0.60, 2.28, z), (base_x + sx * 0.18, 2.72, z), 0.075, 0.060, HEWN, up=(0, 0, 1), bevel=0.006)
    r = 0.13
    for dy, dz in ((2.80 - 0.085 - 0.20, 0.0),):
        lift.sheave(b, (base_x, dy, z + dz), r, spokes=4, segments=18)
        for sx in (-1, 1):
            b.box((base_x + sx * 0.068, dy + 0.075, z + dz), (0.010, 0.25, 0.055), lift.GREEN)
    top_y = 2.80 - 0.085 - 0.20
    low = (base_x, 0.60, z - 0.36)
    b.box((base_x, 0.24 - st.DEEP / 2, z - 0.36), (0.30, st.DEEP + 0.48, 0.26), HEWN, bevel=0.012)
    lift.sheave(b, low, r, spokes=4, segments=18)
    for sx in (-1, 1):
        b.box((base_x + sx * 0.068, 0.55, z - 0.36), (0.010, 0.24, 0.055), lift.GREEN)
    st.rope_run(b, [(base_x, 0.60 - r, 0.66), (base_x, 0.60 - r, z - 0.36)], 0.009)
    st.rope_run(b, [(base_x, 0.60, z - 0.36 + r), (base_x, top_y, z - r)], 0.009)
    b.pipe([(base_x - 0.05, skid, 0.60), (base_x - 0.05, 0.60 - r, 0.72), (base_x + 0.05, 0.60 - r, 0.72), (base_x + 0.05, skid, 0.60)], 0.013, lift.ZINC, sides=6, bend=0.03, steps=2)
    # The crate: slatted, strapped, full of stones from the slope.
    cx, cy, cz, w, h, d = base_x, 0.92, z + r, 0.74, 0.52, 0.56
    for sx in (-1, 1):
        for k in range(3):
            b.box((cx + sx * w / 2, cy + 0.09 + 0.165 * k, cz), (0.026, 0.135, d), rng.choice((WOOD, OLD, BARK)), bevel=0.004)
    for sz in (-1, 1):
        for k in range(3):
            b.box((cx, cy + 0.09 + 0.165 * k, cz + sz * d / 2), (w + 0.05, 0.135, 0.026), rng.choice((WOOD, OLD, BARK)), bevel=0.004)
        for sx in (-1, 1):
            b.box((cx + sx * (w / 2 - 0.055), cy + h / 2, cz + sz * (d / 2 + 0.022)), (0.075, h + 0.02, 0.022), OLD, bevel=0.004)
    b.box((cx, cy + 0.01, cz), (w, 0.03, d), OLD)
    b.box((cx, cy + 0.20, cz), (w - 0.04, 0.36, d - 0.04), "BlackRubber")
    for k in range(13):
        sx, sz = (k % 4 - 1.5) / 4 * (w - 0.10), (k // 4 - 1.1) / 3.2 * (d - 0.10)
        slope.stone(b, (cx + sx + rng.uniform(-0.03, 0.03), cy + h * 0.80 + rng.uniform(0, 0.07), cz + sz), rng.uniform(0.085, 0.135), 70 + k, squash=(1.0, 0.72, 0.9))
    for sx in (-1, 1):  # the iron strap that carries it
        b.box((cx + sx * (w / 2 + 0.017), cy + h / 2 + 0.03, cz), (0.008, h + 0.12, 0.055), "TrimJoinery:iron")
        b.beam((cx + sx * (w / 2 + 0.014), cy + h + 0.08, cz), (cx, cy + h + 0.44, cz), 0.050, 0.008, "TrimJoinery:iron", up=(0, 0, 1))
    b.box((cx, cy - 0.012, cz), (w + 0.04, 0.008, 0.055), "TrimJoinery:iron")
    b.lathe((cx, cy + h + 0.47, cz), (0, 0, 1), [(0.020, -0.010), (0.044, -0.010), (0.044, 0.010), (0.020, 0.010), (0.020, -0.010)], "TrimJoinery:iron", segments=12)
    st.rope_run(b, [(cx, cy + h + 0.50, cz), (cx, top_y, cz)], 0.009)
    # Where to let go: the notice, and a cord across the track that stops the engine.
    for x in (0.68, 1.72):
        slope.round_post(b, x, STOP, 1.16, 0.050, below=st.DEEP, material=WOOD)
    slope.hang(b, (0.70, 0.84, STOP), (1.70, 0.84, STOP), 0.09, 0.007, "TrimJoinery:red", n=8, sides=5)
    for k in range(3):
        u = (k + 1) / 4
        x, y = 0.70 + 1.00 * u, 0.84 - 4 * 0.09 * u * (1 - u)
        b.sheet(lambda s, t, x=x, y=y, k=k: (x - 0.05 + 0.10 * s, y - 0.16 * t, STOP + 0.018 * math.sin(3.0 * t + 5.0 * s + k) * t), 3, 3, "TrimJoinery:red", facing=(0, 0, -1))
        b.sheet(lambda s, t, x=x, y=y, k=k: (x - 0.05 + 0.10 * s, y - 0.16 * t, STOP + 0.001 + 0.018 * math.sin(3.0 * t + 5.0 * s + k) * t), 3, 3, "TrimJoinery:red", facing=(0, 0, 1))
    slope.round_post(b, 1.96, NOTICE, 1.86, 0.055, below=st.DEEP, material=WOOD)
    with b.push((1.96, 1.42, NOTICE - 0.055), 180):
        b.picture(-0.375, 0.0, 0.75, 0.25, 0.026, 0.026, "TrimSigns:loslassen", st.PLANKS[1], margin=0.018)
    if snow:
        slope.snow_pad(b, base_x - 0.86, base_x + 0.86, z - 0.075, z + 0.075, 2.885, snow * 0.45, 3.0)
        slope.snow_pad(b, cx - w / 2, cx + w / 2, cz - d / 2, cz + d / 2, cy + h + 0.02, snow * 0.6, 4.0)
        slope.snow_mound(b, base_x, 0.1, 1.30, 1.95, 0.26, 5.0, below=st.DEEP * 0.35)
        slope.snow_mound(b, base_x, z, 1.05, 0.70, 0.30, 7.0, below=st.DEEP * 0.4)
        for k, (x, zz) in enumerate(((0.68, STOP), (1.72, STOP), (1.96, NOTICE))):
            slope.snow_mound(b, x, zz, 0.34, 0.34, 0.15, 9.0 + k, below=0.8)
            slope.snow_ball(b, x, (1.16, 1.16, 1.86)[k], zz, 0.055, snow * 0.28, k)
        slope.snow_line(b, (1.585, 1.69, NOTICE - 0.068), (2.335, 1.69, NOTICE - 0.068), 0.040, snow * 0.22, 2.0)
    return b


def handle() -> art.Builder:
    """What a skier holds: a clamp on the rope, a leather strap and a turned crossbar to sit against."""
    b = art.Builder(finish=True)
    # The clamp: two hinged jaws on the rope with a wing nut; the pivot is the rope's own middle.
    b.box((0, 0.004, 0), (0.062, 0.066, 0.16), lift.GREY, bevel=0.013)
    b.box((0, -0.045, 0), (0.044, 0.045, 0.105), lift.GREY, bevel=0.009)
    for sz in (-1, 1):
        b.lathe((0, 0.0, sz * 0.078), (0, 0, sz), [(0.0, -0.004), (0.036, -0.004), (0.030, 0.026), (0.018, 0.040), (0.0, 0.040)], lift.GREY, segments=12)
    b.tube((-0.052, 0.008, 0), (0.060, 0.008, 0), 0.0085, lift.ZINC, sides=7)
    b.beam((0.054, -0.016, -0.022), (0.054, 0.034, 0.022), 0.016, 0.007, lift.ZINC, up=(1, 0, 0), bevel=0.002)
    b.lathe((0, -0.082, 0), (1, 0, 0), [(0.012, -0.0065), (0.026, -0.0065), (0.026, 0.0065), (0.012, 0.0065), (0.012, -0.0065)], lift.ZINC, segments=14)
    # The strap: a doubled belt that hangs from the ring and turns round the bar.
    wide = 0.019
    strap = [(0.0, -0.100), (0.006, -0.16), (0.010, -0.24), (0.008, -0.33), (0.0, -0.405)]
    for side in (-1, 1):
        pts = [(side * (0.0045 + 0.0035 * math.sin(math.pi * k / 4)) + x, y) for k, (x, y) in enumerate(strap)]
        for (xa, ya), (xb, yb) in zip(pts, pts[1:]):
            b.beam((xa, ya, 0), (xb, yb, 0), 2 * wide, 0.004, "TrimLift:rubber", up=(0, 0, 1))
    b.box((0.012, -0.155, 0), (0.012, 0.022, 0.046), lift.ZINC, bevel=0.003)
    for y in (-0.135, -0.335, -0.375):
        for sz in (-0.009, 0.009):
            b.lathe((0.019, y, sz), (1, 0, 0), [(0.0045, -0.008), (0.0045, 0.0), (0.0, 0.002)], "TrimLift:brass", segments=6)
    # The bar: turned beech, thicker where the thighs rest, shod with steel rings.
    y = -0.425
    b.lathe((0, y, 0), (1, 0, 0), [(0.0, -0.235), (0.017, -0.233), (0.0205, -0.222), (0.0185, -0.19), (0.0165, -0.12), (0.019, -0.045), (0.0165, -0.030), (0.0165, 0.030), (0.019, 0.045), (0.0165, 0.12), (0.0185, 0.19), (0.0205, 0.222), (0.017, 0.233), (0.0, 0.235)], lift.SLATS[0], segments=12)
    for sx in (-1, 1):
        b.lathe((sx * 0.207, y, 0), (1, 0, 0), [(0.0195, -0.009), (0.0225, -0.009), (0.0225, 0.009), (0.0195, 0.009)], lift.ZINC, segments=12)
    b.lathe((0, y, 0), (1, 0, 0), [(0.0150, -wide - 0.002), (0.0225, -wide - 0.002), (0.0225, wide + 0.002), (0.0150, wide + 0.002)], "TrimLift:rubber", segments=12)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {"RopeTowPost": post(), "RopeTowPostSnow": post(0.34), "RopeTowDrive": drive(), "RopeTowDriveSnow": drive(0.34), "RopeTowReturn": ret(), "RopeTowReturnSnow": ret(0.34), "RopeTowHandle": handle()},
    )
