"""KESTREL viewpoint: a small level place on a slope with a bench and a wooden rail, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_viewpoint.py

See README.md beside this file.
"""

import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parents[3] / "Tools" / "ArtPipeline"), str(HERE.parent / "Bench")]

import build_bench  # noqa: E402
import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_snow import wild  # noqa: E402

FLOOR = 0.40  # over the ground at the pivot: the hill behind stays below it on slopes up to 18 degrees
HALF, BACK, FRONT = 2.45, -1.15, 1.55  # the crib: half its width, from z to z; the view is towards +Z
BELOW = -1.00  # tan 18 degrees x the farthest corner, and a hand more
ROW, LOG = 0.165, 0.088  # from log to log, and a log's radius
SEAT = -0.42  # where the bench stands
RAIL = 1.02  # the rail over the floor: a sitter, eyes at 1.2 m, looks over it


def cap(b: art.Builder, a, c, radius: float, deep: float, seed: float):
    """Snow as it lies on a log: round and thick, over its shoulders on both sides, thinner to the ends, gone where someone leaned."""
    n = math.dist(a, c)
    ux, uz = (c[0] - a[0]) / n, (c[2] - a[2]) / n

    def high(t):
        end = min(1.0, min(t, 1 - t) * n / 0.10)
        return deep * (0.85 + 0.55 * wild(t * n * 1.6, 1.0, seed)) * math.sqrt(max(0.0, end))

    def at(u, v):
        t, w = u, math.radians(-78 + 156 * v)
        r = radius - 0.004 + high(t) * math.cos(w) ** 0.7 * (1 + 0.10 * wild(t * n * 7, v * 3, seed + 2))
        x, y = r * math.sin(w), r * math.cos(w)
        return a[0] + ux * t * n - uz * x, a[1] + (c[1] - a[1]) * t + y, a[2] + uz * t * n + ux * x

    b.sheet(at, max(8, round(n / 0.07)), 8, slope.SNOW, facing=(0, 1, 0))


def viewpoint(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    # The crib: larch logs laid crosswise at the corners, as mountain roads are held, filled with stones and gravel.
    rows = math.ceil((FLOOR - BELOW) / ROW)
    for k in range(rows):
        y = FLOOR - 0.045 - ROW * k
        last = 1 if k == 0 else 0
        for z in (FRONT, BACK):
            slope.log(b, (-HALF - 0.16 - 0.05 * wild(k * 1.7, z, 2.0), y, z), (HALF + 0.16 + 0.05 * wild(k * 2.1, z, 5.0), y, z), LOG, LOG * 0.92, kit.HEWN if k % 3 else slope.POLE, sides=12 if last or k < 3 else 8, seed=3.0 + k + z, step=0.55, bow=0.004)
        for x in (-HALF, HALF):
            slope.log(b, (x, y - ROW / 2, BACK - 0.17), (x, y - ROW / 2, FRONT + 0.17), LOG, LOG * 0.94, kit.HEWN if k % 2 else slope.POLE, sides=12 if k < 3 else 8, seed=30.0 + k + x, step=0.55, bow=0.004)

    def ground(u, v):
        x, z = -HALF + 2 * HALF * u, BACK + (FRONT - BACK) * v
        edge = min(1.0, min(u, 1 - u) * 14, min(v, 1 - v) * 9)
        worn = math.exp(-((x / 1.1) ** 2) - ((z - SEAT - 0.45) / 0.35) ** 2)  # trodden hollow before the bench
        return x, FLOOR - 0.030 + 0.030 * edge + 0.012 * wild(x * 1.7, z * 1.7, 4.0) + 0.006 * wild(x * 6, z * 6, 5.0) - 0.022 * worn, z

    b.sheet(ground, 34, 20, "GravelYard", facing=(0, 1, 0))
    # The rail: peeled poles let into the crib, two rails lying in notches, tied through with bolts; at the sides it runs back to the bench.
    posts = [(-HALF + 0.10, 0.10), (-HALF + 0.10, FRONT - 0.14), (-0.80, FRONT - 0.14), (0.80, FRONT - 0.14), (HALF - 0.10, FRONT - 0.14), (HALF - 0.10, 0.10)]
    for k, (x, z) in enumerate(posts):
        slope.round_post(b, x, z, RAIL + 0.13, 0.062, below=0.55, ground=FLOOR, lean=(0.008 * wild(k * 2.0, 1.0, 3.0), 0.006 * wild(k * 3.0, 2.0, 3.0)), sides=12)
    for (xa, za), (xc, zc) in zip(posts, posts[1:]):
        dx, dz = xc - xa, zc - za
        n = math.hypot(dx, dz)
        ux, uz = dx / n, dz / n
        for h, r in ((RAIL, 0.052), (0.52, 0.043)):
            out = 0.078
            ox, oz = (-uz * out, ux * out) if (-uz * (za + zc) / 2 * 0 + ux * 0 - uz * xa + ux * za) > 0 else (uz * out, -ux * out)  # outside the posts
            drop = 0.006 * wild(xa * 3 + za, h * 2, 6.0)
            slope.log(b, (xa - ux * 0.11 + ox, FLOOR + h + drop, za - uz * 0.11 + oz), (xc + ux * 0.11 + ox, FLOOR + h - drop, zc + uz * 0.11 + oz), r, r * 0.93, slope.POLE, sides=12, seed=60 + xa + za + h, step=0.40, bow=0.005)
            for x, z in ((xa, za), (xc, zc)):
                b.tube((x + ox * 1.55, FLOOR + h, z + oz * 1.55), (x + ox * 1.86, FLOOR + h, z + oz * 1.86), 0.014, slope.IRON, sides=6)
    # A step at each open side, half a log on two stones.
    for sx in (-1, 1):
        b.box((sx * (HALF + 0.36), 0.155, -0.52), (0.30, 0.090, 0.86), kit.HEWN, bevel=0.018)
        for z in (-0.80, -0.24):
            b.box((sx * (HALF + 0.36), -0.20, z), (0.24, 0.62, 0.20), "Fieldstone", bevel=0.030)
    b.push((0, FLOOR, SEAT))
    build_bench.slatted(snow * 0.45, b, kit.GREY)  # brushed off now and then
    b.pop()
    if snow:
        s = snow * 0.30

        def deep(u, v):  # it follows the gravel: deep behind the bench, trodden thin before it, blown off in a few places
            x, z = -HALF + 2 * HALF * u, BACK + (FRONT - BACK) * v
            behind = max(0.0, 1 - math.hypot(x / 2.4, (z + 0.95) / 0.65))
            worn = math.exp(-((x / 1.35) ** 2) - ((z - SEAT - 0.55) / 0.40) ** 2)
            lie = max(0.30, 0.72 + 0.50 * wild(x * 1.1, z * 1.3, 5.0) + 0.7 * behind)
            wall = max(0.0, 1 - min(x + HALF, HALF - x, z - BACK, FRONT - z) / 0.16)  # drifted up against the logs all round
            return s * lie * (1 - 0.88 * worn) + 0.095 * wall ** 1.5 + 0.006 * wild(x * 7, z * 7, 7.0) + 0.004  # trodden before the bench, nowhere bare

        slope.snow_field(b, lambda u, v: (ground(u, v), (0.0, 1.0, 0.0)), deep, 72, 42, sink=0.020)
        for (xa, za), (xc, zc) in zip(posts, posts[1:]):
            dx, dz = xc - xa, zc - za
            n = math.hypot(dx, dz)
            side = 0.078
            ox, oz = (dz / n * side, -dx / n * side)
            if ox * (xa + xc) + oz * (za + zc) < 0:
                ox, oz = -ox, -oz
            cap(b, (xa + ox + dx / n * 0.10, FLOOR + RAIL, za + oz + dz / n * 0.10), (xc + ox - dx / n * 0.10, FLOOR + RAIL, zc + oz - dz / n * 0.10), 0.051, s * 0.85, 7.0 + xa + zc)
        for sx in (-1, 1):
            slope.snow_pad(b, *sorted((sx * (HALF + 0.22), sx * (HALF + 0.50))), -0.93, -0.11, 0.200, s * 0.8, 9.0 + sx)
            slope.snow_mound(b, sx * (HALF + 0.30), -0.50, 0.75, 1.05, 0.16, 11.0 + sx, below=1.0)
        slope.snow_mound(b, 0.0, FRONT + 0.15, 3.0, 0.60, 0.17, 14.0, below=1.0)
        slope.snow_mound(b, 0.0, BACK - 0.20, 2.9, 0.75, 0.42, 15.0, below=1.0)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Viewpoint": viewpoint(), "ViewpointSnow": viewpoint(0.34)})
