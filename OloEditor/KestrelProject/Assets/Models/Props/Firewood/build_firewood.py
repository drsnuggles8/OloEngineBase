"""KESTREL firewood: a stack between stakes under a board lid, and the chopping place beside it, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_firewood.py

See README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP = slope.PROP_FOUNDATION
SPLIT = (slope.LARCH, slope.PLANKS[1], slope.LARCH, slope.PLANKS[0])
END = "TrimSlope:splitEnd"


def billet(b: art.Builder, a, c, size: float, rng: random.Random):
    """A split log from a to c: a wedge of the round it came from, bark side out."""
    axis = [q - p for p, q in zip(a, c)]
    length = math.sqrt(sum(v * v for v in axis))
    n = tuple(v / length for v in axis)
    helper = (0, 1, 0) if abs(n[1]) < 0.9 else (1, 0, 0)
    u = (n[1] * helper[2] - n[2] * helper[1], n[2] * helper[0] - n[0] * helper[2], n[0] * helper[1] - n[1] * helper[0])
    m = math.sqrt(sum(v * v for v in u))
    u = tuple(v / m for v in u)
    w = (n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0])
    turn, open_ = rng.uniform(0, math.tau), rng.choice((1.5, 1.7, 2.6))
    pts = [(0.0, 0.0)] + [(math.cos(turn + open_ * (k / 3 - 0.5)) * size * 1.7, math.sin(turn + open_ * (k / 3 - 0.5)) * size * 1.7) for k in range(4)]
    cx, cy = sum(p[0] for p in pts) / 5, sum(p[1] for p in pts) / 5
    ring = [tuple(a[i] + u[i] * (px - cx) + w[i] * (py - cy) for i in range(3)) for px, py in pts]
    b.plate(ring, n, length, rng.choice(SPLIT), cap_material=END)


def stack(snow: float = 0.0) -> art.Builder:
    """Two metres of beech and larch, sawn ends to the path, on two poles, with a lid of old boards against the snow."""
    b = art.Builder(finish=True)
    rng = random.Random(1949)
    length, height, depth = 2.10, 1.12, 0.40
    x0 = -length / 2
    for z in (-0.13, 0.13):  # it stands clear of the ground
        b.tube((x0 - 0.12, 0.045, z), (x0 + length + 0.12, 0.045, z), 0.058, slope.POLE, sides=8)
    r, base = 0.070, 0.105
    row, up = 0, base + r * 0.86
    while up < base + height:
        cx = x0 + r * 0.9 + (r if row % 2 else 0)
        while cx < x0 + length - r * 0.5:
            size = r * rng.uniform(0.80, 1.08)
            sides = rng.choice((3, 4, 4, 5, 6))
            turn = rng.uniform(0, math.tau)
            push = rng.uniform(-0.030, 0.035)
            outline = [(cx + math.cos(turn + math.tau * k / sides) * size * 1.08, up + math.sin(turn + math.tau * k / sides) * size, -depth / 2 + push) for k in range(sides)]
            b.plate(outline, (0, 0, 1), depth, rng.choice(SPLIT), cap_material=END)
            cx += 2 * r * rng.uniform(0.92, 1.03)
        row += 1
        up += r * 1.60
    b.box((0, base + height / 2, 0), (length - 0.02, height - 0.03, depth * 0.45), slope.IRON)  # no daylight between the logs
    top = base + height
    for side in (-1, 1):
        for z in (-0.12, 0.12):
            b.tube((side * (length / 2 + 0.055), -DEEP, z), (side * (length / 2 + 0.105), top + 0.16, z), 0.036, slope.POLE, sides=7, radius_b=0.029)
        b.tube((side * (length / 2 + 0.10), top + 0.075, -0.24), (side * (length / 2 + 0.10), top + 0.045, 0.24), 0.026, slope.POLE, sides=7)
    # The lid: three boards, weighed down with stones.
    lid = top + 0.105
    for k, z in enumerate((-0.205, 0.0, 0.205)):
        b.box((rng.uniform(-0.03, 0.03), lid - 0.016 * (k - 1) + 0.010 * (k == 1), z), (length + 0.36, 0.026, 0.215), slope.PLANKS[k % 2], yaw=rng.uniform(-0.5, 0.5), bevel=0.005)
    for k, (x, z, s) in enumerate(((-0.78, 0.02, 0.125), (0.12, -0.05, 0.110), (0.86, 0.04, 0.135))):
        slope.stone(b, (x, lid + 0.024 + s * 0.40, z), s, 40 + k, squash=(1.15, 0.60, 0.9))
    if snow:
        slope.snow_pad(b, x0 - 0.17, x0 + length + 0.17, -0.305, 0.305, lid + 0.022, snow * 0.62, 2.0, tilt=0.02, nx=20, nz=9)
        slope.snow_bank(b, (x0 - 0.10, -0.24, x0 + length + 0.10, 0.24), (x0 - 1.0, -1.05, x0 + length + 1.0, 1.10), lambda *_: 0.30, 5.0, step=0.30, rows=9, below=DEEP * 0.8)
    return b


def chopping(snow: float = 0.0) -> art.Builder:
    """The block with the axe in it, and what has been split so far lying where it fell."""
    b = art.Builder(finish=True)
    rng = random.Random(1951)
    top = 0.46
    for a, c, wide, narrow in ((-0.10, 0.10, 0.285, 0.238), (0.10, top - 0.010, 0.238, 0.231)):  # swept, so that the grain stands upright
        b.tube((0, a, 0), (0, c, 0), wide, slope.POLE, sides=16, radius_b=narrow, caps=False)
    b.lathe((0, top - 0.010, 0), (0, 1, 0), [(0.231, 0.0), (0.223, 0.010)], slope.LARCH, segments=16)
    b.poly([(math.cos(math.tau * k / 16) * 0.223, top, -math.sin(math.tau * k / 16) * 0.223) for k in range(16)], END)
    # The axe: a wedge of steel let into the block, an ash helve that rises towards +X.
    head = (0.045, top + 0.048, 0.02)
    b.plate([(-0.035, top + 0.090, 0.004), (0.075, top + 0.078, 0.004), (0.050, top - 0.020, 0.004), (-0.055, top - 0.030, 0.004)], (0, 0, 1), 0.030, slope.ZINC, bevel=0.007)
    helve = [(head[0] - 0.050, top + 0.060, 0.02), (0.20, top + 0.170, 0.02), (0.44, top + 0.275, 0.02), (0.66, top + 0.345, 0.02)]
    b.pipe(helve, 0.0155, slope.LARCH, sides=8, bend=0.10, steps=3)
    b.tube(helve[-1], (0.690, top + 0.350, 0.02), 0.0155, slope.LARCH, sides=8, radius_b=0.022)
    placed = 0
    while placed < 26:  # a loose heap to the left of the block, and strays all round
        heap = placed < 18
        x = rng.gauss(-0.86, 0.20) if heap else rng.uniform(-0.75, 0.80)
        z = rng.gauss(0.10, 0.17) if heap else rng.choice((-1, 1)) * rng.uniform(0.38, 0.68)
        lay = max(0, 2 - int(math.hypot((x + 0.86) / 0.20, (z - 0.10) / 0.17) * 1.2)) if heap else 0
        yaw = rng.uniform(0, math.tau)
        y = 0.040 + lay * 0.085
        d = (math.cos(yaw) * 0.18, rng.uniform(-0.03, 0.05) + 0.03 * lay, math.sin(yaw) * 0.18)
        if math.hypot(x, z) < 0.42 and not heap:
            continue
        billet(b, (x - d[0], max(0.030, y - d[1]), z - d[2]), (x + d[0], max(0.030, y + d[1]), z + d[2]), rng.uniform(0.050, 0.068), rng)
        placed += 1
    if snow:
        b.lathe((0, top, 0), (0, 1, 0), [(0.226, -0.004), (0.236, snow * 0.16), (0.200, snow * 0.38), (0.110, snow * 0.50), (0.0, snow * 0.54)], "SnowSettled", segments=16)
        slope.snow_mound(b, -0.86, 0.10, 0.62, 0.55, 0.30, 4.0, below=DEEP * 0.8, hollow=0.0)
        slope.snow_mound(b, 0.0, 0.0, 0.58, 0.54, 0.20, 6.0, below=DEEP * 0.8)
    return b


if __name__ == "__main__":
    art.run(__file__, {"FirewoodStack": stack(), "FirewoodStackSnow": stack(0.34), "ChoppingBlock": chopping(), "ChoppingBlockSnow": chopping(0.34)})
