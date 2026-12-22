"""KESTREL lamp posts: a squared larch post with an iron swan neck for paths and slopes, and a cast-iron post with a
bishop's crook for the village, bare and snowed.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_lamp_post.py

See README.md beside this file for where the light is.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import SNOW  # noqa: E402

DEEP = lift.TOWER_FOUNDATION
IRON, ZINC, LARCH, CAST = slope.IRON, slope.ZINC, slope.LARCH, slope.IRON
WHITE, CABLE = "TrimLift:white", "TrimLift:rubber"


def shade(b: art.Builder, x: float, y: float, z: float, radius: float, snow: float = 0.0, glass: bool = True):
    """An enamelled steel shade hanging with its rim at height `y`: cast neck, green outside, white inside, a rolled rim.

    Under it an opal glass bell on three thumb screws, or the bare bulb in its porcelain socket behind a wire guard.
    """
    r = radius
    up = (0, 1, 0)
    b.lathe((x, y, z), up, [(0.0, 0.246), (0.014, 0.244), (0.020, 0.226), (0.034, 0.220), (0.036, 0.176), (0.044, 0.168), (0.046, 0.128), (0.054, 0.122)], ZINC, segments=20)
    outside = [(0.050, 0.126), (0.066, 0.116), (r * 0.42, 0.102), (r * 0.58, 0.084), (r * 0.73, 0.062), (r * 0.86, 0.036), (r * 0.95, 0.014), (r, 0.0)]
    props.spun(b, (x, y, z), up, outside, lift.GREEN, 32)
    b.lathe((x, y, z), up, [(r, 0.0), (r + 0.007, -0.002), (r + 0.007, -0.010), (r - 0.003, -0.011), (r - 0.003, -0.003)], slope.BLACK, segments=32)
    props.spun(b, (x, y, z), up, [(q - 0.003, h - 0.004) for q, h in outside[::-1]] + [(0.0, 0.118)], WHITE, 32, inside=True)
    if glass:
        b.lathe((x, y, z), up, [(0.062, 0.112), (0.078, 0.108), (0.078, 0.078), (0.070, 0.074)], ZINC, segments=20)
        for k in range(3):
            a = math.tau * (k + 0.2) / 3
            c, s = math.cos(a), math.sin(a)
            b.tube((x + c * 0.074, y + 0.092, z + s * 0.074), (x + c * 0.096, y + 0.092, z + s * 0.096), 0.0045, ZINC, sides=6)
        props.glazed(b, (x, y, z), up, [(0.068, 0.084), (0.078, 0.050), (0.092, 0.006), (0.094, -0.034), (0.080, -0.068), (0.050, -0.090), (0.0, -0.098)], segments=24)
    else:
        props.glazed(b, (x, y, z), up, [(0.030, 0.120), (0.030, 0.074), (0.024, 0.068)], segments=14)
        props.glazed(b, (x, y, z), up, [(0.015, 0.070), (0.018, 0.052), (0.036, 0.018), (0.040, -0.006), (0.031, -0.032), (0.0, -0.042)], segments=16)
        # The guard: six wires bent round two rings.
        for h, q in ((0.030, 0.078), (-0.026, 0.074)):
            b.torus((x, y + h, z), up, q, 0.0026, IRON, segments=20, sides=5)
        for k in range(6):
            a = math.tau * (k + 0.5) / 6
            c, s = math.cos(a), math.sin(a)
            b.pipe([(x + c * q, y + h, z + s * q) for q, h in ((0.062, 0.108), (0.078, 0.030), (0.074, -0.026), (0.048, -0.066), (0.0, -0.078))], 0.0024, IRON, sides=4, caps=False)
    if snow:
        b.lathe((x, y, z), up, [(r + 0.002, 0.004), (r + 0.006, 0.020), (r * 0.94, 0.050), (r * 0.80, 0.084), (r * 0.60, 0.116), (r * 0.40, 0.140), (0.048, 0.160), (0.036, 0.166)], SNOW, segments=22)


def curve(b: art.Builder, points, radius: float, material: str, sides: int = 9):
    b.pipe(points, radius, material, sides=sides)


def flat_iron(b: art.Builder, points, wide: float, thick: float, material: str = IRON):
    """A bar of flat iron bent along `points` in the plane x = constant; `wide` lies across the bend."""
    for a, c in zip(points, points[1:]):
        dy, dz = c[1] - a[1], c[2] - a[2]
        n = math.hypot(dy, dz)
        e = thick * 0.5 / n
        a2, c2 = tuple(p - (q - p) * e for p, q in zip(a, c)), tuple(q + (q - p) * e for p, q in zip(a, c))
        b.beam(a2, c2, thick, wide, material, up=(0, dz / n, -dy / n))


def wooden(snow: float = 0.0) -> art.Builder:
    """4.4 m of squared larch in an iron shoe on a small concrete block; the swan neck reaches over the path (+Z)."""
    b = art.Builder(finish=True)
    half, top = 0.072, 4.30
    # The block, the base plate with its anchors, and the shoe that keeps the wood out of the wet.
    b.box((0, (0.09 - DEEP) / 2, 0), (0.36, 0.09 + DEEP, 0.36), lift.CONCRETE, bevel=0.022)
    b.box((0, 0.098, 0), (0.25, 0.016, 0.25), IRON, bevel=0.003)
    for sx in (-1, 1):
        for sz in (-1, 1):
            lift.bolt(b, (sx * 0.099, 0.106, sz * 0.099), (0, 1, 0), 0.013, ZINC, 0.016)
        b.box((sx * (half + 0.0045), 0.36, 0), (0.009, 0.51, 0.082), IRON, bevel=0.002)
        for y in (0.24, 0.52):
            lift.bolt(b, (sx * (half + 0.009), y, 0), (sx, 0, 0), 0.014, ZINC, 0.012)
    c = 0.020  # planed arrises
    outline = [(-half + c, half), (half - c, half), (half, half - c), (half, -half + c), (half - c, -half), (-half + c, -half), (-half, -half + c), (-half, half - c)]
    b.prism([(x, z) for x, z in outline], 0.125, top, slope.PLANKS[1])
    # The zinc hat with its drip edge.
    b.box((0, top + 0.006, 0), (2 * half + 0.040, 0.012, 2 * half + 0.040), ZINC, bevel=0.003)
    w = half + 0.016
    ring = [(-w, top + 0.012, w), (w, top + 0.012, w), (w, top + 0.012, -w), (-w, top + 0.012, -w)]
    for k in range(4):
        b.poly([ring[k], ring[(k + 1) % 4], (0, top + 0.078, 0)], ZINC)
    # The swan neck: out of a flange on the post, up, over, and down to the lamp.
    z0, reach = half + 0.010, 0.98
    b.box((0, 3.52, half + 0.005), (0.085, 0.24, 0.010), IRON, bevel=0.003)
    for y in (3.44, 3.60):
        lift.bolt(b, (0, y, half + 0.010), (0, 0, 1), 0.011, ZINC, 0.010)
    neck = [(0, 3.52, z0), (0, 3.525, z0 + 0.05)]
    for k in range(1, 9):  # rising, first outwards, then steeper
        t = k / 8
        neck.append((0, 3.525 + 0.42 * t**1.5, z0 + 0.05 + 0.43 * math.sin(t * math.pi / 2) ** 1.05))
    y1, z1 = neck[-1][1], neck[-1][2]
    rad = (reach - z1) / 2
    for k in range(1, 13):  # half a circle over the top
        a = math.pi - math.pi * k / 12
        neck.append((0, y1 + math.sin(a) * rad * 1.05, z1 + rad + math.cos(a) * rad))
    neck.append((0, y1 - 0.085, reach))
    curve(b, neck, 0.0155, IRON, 9)
    rim = y1 - 0.085 - 0.240
    shade(b, 0.0, rim, reach, 0.215, snow, glass=False)
    # A scroll of flat iron props the neck from below.
    scroll = []
    for k in range(15):
        t = k / 14
        a = math.radians(-100 + 330 * t)
        q = 0.150 * (1 - 0.72 * t)
        scroll.append((0, 3.50 + math.sin(a) * q - 0.02, z0 + 0.175 + math.cos(a) * q))
    flat_iron(b, [(0, 3.28, half + 0.004), (0, 3.31, half + 0.045), *scroll], 0.024, 0.006)
    b.box((0, 3.27, half + 0.004), (0.034, 0.075, 0.008), IRON, bevel=0.002)
    # Two wires arrive on porcelain; a twisted cable goes down into the neck, another to the switch box within reach.
    for side in (-1, 1):
        b.pipe([(side * half, 4.10, -0.010), (side * 0.165, 4.10, -0.010), (side * 0.165, 4.155, -0.010)], 0.0085, IRON, sides=6, bend=0.03, steps=2)
        props.insulator(b, side * 0.165, 4.135, -0.010, 0.115)
        slope.hang(b, (side * 0.165, 4.215, 0.018), (side * 0.030, 3.70, half + 0.012), 0.10, 0.0048, CABLE, n=8, sides=5)
    b.pipe([(0.030, 3.70, half + 0.010), (0.030, 1.64, half + 0.010)], 0.0065, CABLE, sides=5, caps=False)
    b.pipe([(-0.030, 3.70, half + 0.010), (-0.026, 3.60, half + 0.020), (0.0, 3.535, z0 + 0.03)], 0.0048, CABLE, sides=5, caps=False)
    for y in (1.9, 2.4, 2.9, 3.4):
        b.box((0.030, y, half + 0.009), (0.034, 0.012, 0.014), ZINC)
    b.box((0.012, 1.52, half + 0.034), (0.120, 0.180, 0.066), lift.GREY, bevel=0.009)
    b.box((0.012, 1.615, half + 0.038), (0.140, 0.008, 0.082), ZINC, bevel=0.002)
    b.lathe((0.012, 1.52, half + 0.067), (0, 0, 1), [(0.020, 0.0), (0.020, 0.010), (0.014, 0.014), (0.0, 0.014)], "TrimLift:black", segments=12)
    b.box((0.012, 1.52, half + 0.087), (0.009, 0.034, 0.012), "TrimLift:black", bevel=0.002)
    if snow:
        slope.snow_pad(b, -w, w, -w, w, top + 0.040, snow * 0.34, 1.0, nx=8, nz=8)
        for k in (12, 14, 16):
            a, q = neck[k], neck[k + 2]
            slope.snow_line(b, (0, a[1] + 0.013, a[2]), (0, q[1] + 0.013, q[2]), 0.027, snow * 0.05, 2.0 + k)
        slope.snow_mound(b, 0, 0, 0.62, 0.60, 0.26, 3.0, below=DEEP * 0.4)
    return b


def fluted(b: art.Builder, y0: float, y1: float, r0: float, r1: float, flutes: int, depth: float, material: str = CAST):
    """A fluted shaft: `flutes` hollows, each three faces wide."""
    n = flutes * 4
    _, v0, _, v1 = b._band_rect(material)

    def point(u: float, v: float):
        a = math.tau * u
        r = r0 + (r1 - r0) * v
        k = round(u * n) % 4
        r *= 1 - depth * (0.0 if k == 0 else 1.0 if k == 2 else 0.72)
        return (math.sin(a) * r, y0 + (y1 - y0) * v, math.cos(a) * r)

    # Drawn in quarters, so that each has one side it is seen from.
    for q in range(4):
        b.sheet(lambda u, v, q=q: point((q + u) / 4, v), n // 4, 1, material, facing=(math.sin(math.tau * (q + 0.5) / 4), 0, math.cos(math.tau * (q + 0.5) / 4)), uv=lambda u, v, q=q: (v * (y1 - y0) / 2.0 + q * 0.23, v0 + (v1 - v0) * u))


def cast(snow: float = 0.0) -> art.Builder:
    """The village's post: an octagonal foot with its little door, a fluted shaft, a ladder rest, and the crook with the lamp."""
    b = art.Builder(finish=True)
    up = (0, 1, 0)
    b.box((0, (0.045 - DEEP) / 2, 0), (0.46, 0.045 + DEEP, 0.46), lift.CONCRETE, bevel=0.020)
    b.box((0, 0.056, 0), (0.355, 0.022, 0.355), CAST, bevel=0.005)
    for sx in (-1, 1):
        for sz in (-1, 1):
            lift.bolt(b, (sx * 0.150, 0.067, sz * 0.150), up, 0.014, ZINC, 0.018)
    # The foot: eight flat sides between mouldings.
    rings = [(0.066, 0.158), (0.090, 0.158), (0.108, 0.138), (0.150, 0.128), (0.640, 0.118), (0.660, 0.126), (0.690, 0.140), (0.716, 0.140), (0.735, 0.118), (0.790, 0.086)]
    for (y0, r0), (y1, r1) in zip(rings, rings[1:]):
        for k in range(8):
            a0, a1 = math.tau * (k - 0.5) / 8, math.tau * (k + 0.5) / 8
            b.poly([(math.sin(a0) * r0, y0, math.cos(a0) * r0), (math.sin(a1) * r0, y0, math.cos(a1) * r0), (math.sin(a1) * r1, y1, math.cos(a1) * r1), (math.sin(a0) * r1, y1, math.cos(a0) * r1)], CAST)
    b.plate([(-0.038, 0.210, 0.1175), (0.038, 0.210, 0.1175), (0.038, 0.545, 0.1105), (0.0, 0.590, 0.1095), (-0.038, 0.545, 0.1105)], (0, 0.02, 1), 0.012, CAST, bevel=0.003)
    b.lathe((0.022, 0.40, 0.121), (0, 0, 1), [(0.0095, 0.0), (0.0085, 0.006), (0.0, 0.007)], ZINC, segments=8)
    for k in range(1, 8):  # raised panels on the other sides
        with b.push((0, 0, 0), 45 * k):
            b.plate([(-0.030, 0.205, 0.117), (0.030, 0.205, 0.117), (0.028, 0.580, 0.1095), (-0.028, 0.580, 0.1095)], (0, 0.02, 1), 0.006, CAST, bevel=0.002)
    fluted(b, 0.850, 3.250, 0.0600, 0.0440, 12, 0.13)
    for y, r, h in ((0.785, 0.082, 0.070), (1.55, 0.066, 0.050), (3.240, 0.058, 0.080)):  # collars: a torus between two fillets
        b.lathe((0, y, 0), up, [(r * 0.74, -0.004), (r * 0.98, 0.0), (r * 0.98, h * 0.18), (r * 0.86, h * 0.26), (r * 1.10, h * 0.42), (r * 1.16, h * 0.56), (r * 1.06, h * 0.72), (r * 0.84, h * 0.80), (r * 0.84, h), (r * 0.60, h + 0.004)], CAST, segments=24)
    # The ladder rest.
    b.tube((-0.235, 3.180, 0), (0.235, 3.180, 0), 0.0125, CAST, sides=9)
    for side in (-1, 1):
        b.lathe((side * 0.232, 3.180, 0), (side, 0, 0), [(0.0, -0.004), (0.020, 0.004), (0.026, 0.018), (0.020, 0.033), (0.0, 0.040)], CAST, segments=12)
        flat_iron_side = [(side * 0.050, 3.075, 0), (side * 0.105, 3.095, 0), (side * 0.150, 3.165, 0)]
        for a, c in zip(flat_iron_side, flat_iron_side[1:]):
            b.beam(a, c, 0.008, 0.022, CAST, up=(0, 0, 1))
    # The crook: straight up, three quarters of a circle, and then a spiral that winds itself up.
    R, foot = 0.430, 3.310
    spring = 3.860
    crook = [(0, foot, 0), (0, (foot + spring) / 2, 0)]
    turns = 46
    for k in range(turns + 1):
        t = k / turns
        a = math.pi - math.radians(560) * t
        r = R * (1.0 if t < 0.30 else 1.0 - 0.80 * ((t - 0.30) / 0.70) ** 0.85)
        crook.append((0, spring + math.sin(a) * r, R + math.cos(a) * r))
    for lo, hi, thick in ((0, 13, 0.0225), (12, 25, 0.0195), (24, 37, 0.0160), (36, len(crook), 0.0125)):
        b.pipe(crook[lo:hi], thick, CAST, sides=10)
    b.lathe((-0.013, crook[-1][1], crook[-1][2]), (1, 0, 0), [(0.0, -0.012), (0.020, -0.008), (0.028, 0.013), (0.020, 0.034), (0.0, 0.038)], CAST, segments=14)
    for k, r in ((2, 0.036), (16, 0.030)):  # clasps where the castings meet
        p, q = crook[k], crook[k + 1]
        axis = tuple(v - u for u, v in zip(p, q))
        b.lathe(p, axis, [(r * 0.6, -0.022), (r, -0.016), (r * 1.08, 0.0), (r, 0.016), (r * 0.6, 0.022)], CAST, segments=14)
    # A leaf that fills the corner between shaft and crook.
    leaf = []
    for k in range(13):
        t = k / 12
        a = math.radians(-160 + 400 * t)
        q = 0.105 * (1 - 0.70 * t)
        leaf.append((0, 3.74 + math.sin(a) * q, 0.135 + math.cos(a) * q))
    flat_iron(b, [(0, 3.52, 0.020), (0, 3.60, 0.040), *leaf], 0.020, 0.008, CAST)
    # The lamp hangs where the crook is farthest out.
    z = max(p[2] for p in crook)
    y = next(p[1] for p in crook if p[2] == z)
    b.torus((0, y - 0.034, z), (1, 0, 0), 0.016, 0.0055, CAST, segments=14, sides=6)
    b.lathe((0, y - 0.122, z), up, [(0.0, 0.074), (0.009, 0.072), (0.009, -0.060), (0.022, -0.066), (0.027, -0.084), (0.018, -0.096), (0.018, -0.110)], CAST, segments=14)
    shade(b, 0.0, y - 0.232 - 0.240, z, 0.232, snow, glass=True)
    if snow:
        for k in (10, 13, 16):
            a, q = crook[k], crook[k + 3]
            slope.snow_line(b, (0, a[1] + 0.017, a[2]), (0, q[1] + 0.017, q[2]), 0.036, snow * 0.07, 3.0 + k)
        slope.snow_line(b, (-0.22, 3.192, 0), (-0.06, 3.192, 0), 0.020, snow * 0.05, 5.0)
        slope.snow_line(b, (0.06, 3.192, 0), (0.22, 3.192, 0), 0.020, snow * 0.05, 6.0)
        slope.snow_mound(b, 0, 0, 0.68, 0.64, 0.30, 5.0, below=DEEP * 0.4)
    return b


if __name__ == "__main__":
    art.run(__file__, {"LampPost": wooden(), "LampPostSnow": wooden(0.34), "LampPostCast": cast(), "LampPostCastSnow": cast(0.34)})
