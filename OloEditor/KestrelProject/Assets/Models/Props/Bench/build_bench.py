"""KESTREL benches: the slatted bench of a village path, and a halved log on two blocks, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_bench.py

See README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP = slope.PROP_FOUNDATION
IRON = "TrimJoinery:iron"
WHITE = "TrimJoinery:white"


def slatted(snow: float = 0.0, b: art.Builder | None = None, wood: tuple = (WHITE,)) -> art.Builder:
    """After the pair at Igls: two sawn frames, whitewashed slats in seat and back, bolted through. Given a builder it is drawn into that one's frame, in
    another wood if wanted (the viewpoint's is weathered grey)."""
    b = b or art.Builder(finish=True)
    rng = random.Random(1960)
    length, half = 1.80, 0.90
    for x in (-half + 0.20, half - 0.20):
        # A frame is three pieces of plank: front leg, a back leg that runs up as the back's post, and the bearer between them.
        b.plate([(x - 0.030, -DEEP, 0.170), (x - 0.030, -DEEP, 0.255), (x - 0.030, 0.405, 0.235), (x - 0.030, 0.405, 0.165)], (1, 0, 0), 0.060, wood[0], bevel=0.006)
        b.plate([(x - 0.030, -DEEP, -0.235), (x - 0.030, -DEEP, -0.150), (x - 0.030, 0.400, -0.110), (x - 0.030, 0.860, -0.265), (x - 0.030, 0.860, -0.325), (x - 0.030, 0.380, -0.190)], (1, 0, 0), 0.060, wood[0], bevel=0.006)
        b.beam((x + 0.045, 0.372, 0.250), (x + 0.045, 0.352, -0.195), 0.080, 0.032, wood[0], up=(0, 1, 0), bevel=0.005)
        for z in (0.200, -0.140):
            b.lathe((x + 0.061, 0.365, z), (1, 0, 0), [(0.013, 0.0), (0.012, 0.004), (0.0, 0.007)], IRON, segments=8)
    for k in range(5):  # the seat falls a little to the back
        z = 0.232 - 0.092 * k
        y = 0.424 - 0.0042 * k * k * 0.9
        b.box((rng.uniform(-0.006, 0.006), y, z), (length, 0.030, 0.076), wood[k % len(wood)], bevel=0.006)
        for x in (-half + 0.20, half - 0.20):
            b.lathe((x, y + 0.015, z), (0, 1, 0), [(0.0085, 0.0), (0.0075, 0.0015), (0.0, 0.0022)], IRON, segments=6)
    for k in range(3):
        y = 0.545 + 0.120 * k
        z = -0.110 - (y - 0.40) * 0.337
        with b.push((0, y, z + 0.026)):
            b.beam((-half, 0, 0), (half, 0, 0), 0.082, 0.026, wood[(k + 1) % len(wood)], up=(0, 1, -0.337), bevel=0.006)
            for x in (-half + 0.20, half - 0.20):
                b.lathe((x, 0.004, 0.013), (0, 0.32, 1), [(0.0085, 0.0), (0.0075, 0.0015), (0.0, 0.0022)], IRON, segments=6)
    if snow:
        slope.snow_pad(b, -half, half, -0.150, 0.262, 0.434, snow * 0.34, 2.0, tilt=0.04)
        slope.snow_line(b, (-half, 0.822, -0.232), (half, 0.822, -0.232), 0.034, snow * 0.17, 3.0)
        for x in (-half + 0.20, half - 0.20):
            slope.snow_mound(b, x, 0.02, 0.48, 0.50, 0.15, 4.0 + x)
    return b


def log_bench(snow: float = 0.0) -> art.Builder:
    """A larch trunk split in two and flattened with the axe, on two blocks of the same tree: what stands beside a slope."""
    b = art.Builder(finish=True)
    half, r = 1.05, 0.175
    n = 9

    def trunk(u: float, v: float):
        a = math.pi + math.pi * u
        w = 1 + (0.05 * math.sin(5 * v + 2 * u) - 0.04 * v) * math.sin(math.pi * u)
        return ((2 * v - 1) * half, 0.440 + math.sin(a) * r * w * 0.92, math.cos(a) * r * w)

    _, v0, _, v1 = b._band_rect(kit.HEWN)
    b.sheet(trunk, n, 6, kit.HEWN, facing=(0, -1, 0), uv=lambda u, v: (v * 2 * half / 2.0, v0 + (v1 - v0) * u))
    level = (0.0, -0.007, -0.009, -0.003, 0.0)  # the seat: four flats the axe left, flush with the bark at both edges
    for k in range(4):
        z0, z1 = -r + r * k / 2, -r + r * (k + 1) / 2
        b.poly([(-half, 0.440 + level[k + 1], z1), (half, 0.440 + level[k + 1], z1), (half, 0.440 + level[k], z0), (-half, 0.440 + level[k], z0)], kit.GREY[0])
    for side in (-1, 1):
        ring = [trunk(k / n, (side + 1) / 2) for k in range(n + 1)]
        b.poly(ring if side < 0 else ring[::-1], "TrimTimber:end")
    for x in (-0.62, 0.60):
        b.tube((x, -DEEP, 0), (x, 0.300, 0), 0.150, kit.HEWN, sides=12, radius_b=0.142)
        b.box((x, 0.305, 0), (0.17, 0.030, 0.20), kit.HEWN)
    if snow:
        slope.snow_pad(b, -half + 0.01, half - 0.01, -r + 0.01, r - 0.01, 0.436, snow * 0.36, 6.0)
        for x in (-0.62, 0.60):
            slope.snow_mound(b, x, 0, 0.50, 0.48, 0.17, 7.0 + x)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Bench": slatted(), "BenchSnow": slatted(0.34), "LogBench": log_bench(), "LogBenchSnow": log_bench(0.34)})
