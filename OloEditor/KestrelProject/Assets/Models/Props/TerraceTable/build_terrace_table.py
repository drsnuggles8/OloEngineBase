"""KESTREL terrace table with its two benches: bare, laid for guests, and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_terrace_table.py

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

LENGTH, TOP = 1.90, 0.755
SEAT, BENCH_Z = 0.450, 0.640
OLD, NEW, HEWN = kit.GREY[0], kit.GREY[1], kit.HEWN


def trestle(b: art.Builder, x: float, z: float, wide: float, top: float, foot: float, depth: float):
    """A sawn trestle: crossed legs, a bearer under the boards."""
    for side in (-1, 1):
        b.plate([(x + side * 0.024 - 0.022, -0.02, z + side * foot - 0.046), (x + side * 0.024 - 0.022, -0.02, z + side * foot + 0.046), (x + side * 0.024 - 0.022, top, z - side * wide + 0.046), (x + side * 0.024 - 0.022, top, z - side * wide - 0.046)][:: side], (1, 0, 0), 0.044, HEWN, bevel=0.006)
    b.box((x, top - 0.040, z), (0.050, 0.078, 2 * depth), HEWN, bevel=0.007)
    b.tube((x - 0.055, top * 0.50, z), (x + 0.055, top * 0.50, z), 0.011, slope.IRON, sides=7)


def mug(b: art.Builder, x: float, z: float, y: float, yaw: float):
    """An enamelled tin mug of tea, blue with a dark rim."""
    b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.002), (0.036, 0.0), (0.039, 0.004), (0.0405, 0.078), (0.0425, 0.081), (0.0405, 0.083), (0.0385, 0.078), (0.0375, 0.060), (0.0, 0.060)], [slope.BLUE, slope.BLUE, slope.BLUE, slope.IRON, slope.IRON, slope.WHITE, slope.WHITE, "TrimTimber:dark1"], segments=16)
    with b.push((x, y, z), yaw):
        b.pipe([(0.039, 0.066, 0), (0.070, 0.066, 0), (0.070, 0.024, 0), (0.038, 0.018, 0)], 0.0042, slope.BLUE, sides=6, bend=0.018, steps=2, caps=False)


def plate(b: art.Builder, x: float, z: float, y: float, radius: float = 0.112):
    b.lathe((x, y, z), (0, 1, 0), [(0.0, 0.001), (radius * 0.60, 0.0), (radius * 0.72, 0.010), (radius, 0.018), (radius * 1.01, 0.021), (radius * 0.98, 0.021), (radius * 0.70, 0.013), (radius * 0.58, 0.004), (0.0, 0.004)], [slope.BLUE] * 3 + [slope.IRON] * 2 + [slope.BLUE] * 3, segments=22)


def table(laid: bool = False, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1955)
    half = LENGTH / 2
    n = 5
    for k in range(n):
        z = -0.375 + 0.75 * (k + 0.5) / n
        b.box((rng.uniform(-0.008, 0.008), TOP - 0.019 + rng.uniform(-0.0015, 0.0015), z), (LENGTH, 0.038, 0.75 / n - 0.005), (OLD, NEW, OLD, OLD, NEW)[k], bevel=0.006)
        for x in (-half + 0.30, half - 0.30):
            slope.nail(b, (x + 0.012 * (-1) ** k, TOP, z), (0, 1, 0), 0.0065)
    for x in (-half + 0.30, half - 0.30):
        trestle(b, x, 0.0, 0.250, TOP - 0.038, 0.285, 0.330)
    b.beam((-half + 0.30, 0.30, 0), (half - 0.30, 0.30, 0), 0.085, 0.036, HEWN, up=(0, 1, 0), bevel=0.006)
    for side in (-1, 1):
        z = side * BENCH_Z
        for k in (-0.5, 0.5):
            b.box((rng.uniform(-0.01, 0.01), SEAT - 0.018, z + k * 0.140), (LENGTH, 0.036, 0.134), OLD if (k > 0) == (side > 0) else NEW, bevel=0.006)
        for x in (-half + 0.28, half - 0.28):
            b.plate([(x - 0.021, -0.02, z - 0.155), (x - 0.021, -0.02, z - 0.055), (x - 0.021, 0.12, z), (x - 0.021, -0.02, z + 0.055), (x - 0.021, -0.02, z + 0.155), (x - 0.021, SEAT - 0.036, z + 0.125), (x - 0.021, SEAT - 0.036, z - 0.125)], (1, 0, 0), 0.042, HEWN, bevel=0.005)
        b.beam((-half + 0.28, 0.27, z), (half - 0.28, 0.27, z), 0.075, 0.030, HEWN, up=(0, 1, 0), bevel=0.005)
    if laid:
        # Somebody has just gone for more tea: enamel mugs and plates, bread on its board, a flask, salt, a pair of gloves.
        for k, (x, z, yaw) in enumerate(((-0.62, 0.21, 40), (-0.12, -0.23, 200), (0.55, 0.24, -30), (0.66, -0.16, 150))):
            mug(b, x, z, TOP, yaw)
            if k in (0, 1, 2):
                plate(b, x + (0.21 if k != 2 else -0.22), z + 0.01, TOP)
        b.box((0.16, TOP + 0.010, 0.045), (0.30, 0.020, 0.19), "TrimTimber:brown0", yaw=12, bevel=0.006)

        def loaf(u: float, v: float):
            a = math.pi * v
            c = math.sin(math.pi * u) ** 0.35
            return (0.055 + 0.205 * u, TOP + 0.020 + 0.062 * c * math.sin(a), 0.045 - 0.054 * c * math.cos(a))

        b.sheet(loaf, 8, 7, "TrimTimber:brown0", facing=(0, 1, 0))
        b.lathe((-0.34, TOP, 0.03), (0, 1, 0), [(0.0, 0.0), (0.038, 0.0), (0.040, 0.006), (0.040, 0.205), (0.034, 0.222), (0.034, 0.226), (0.036, 0.228), (0.034, 0.292), (0.030, 0.300), (0.0, 0.302)], [slope.IRON, slope.IRON, slope.RED, slope.RED, slope.ZINC, slope.ZINC, slope.ZINC, slope.ZINC, slope.ZINC], segments=18)
        for dx in (0.0, 0.055):
            b.lathe((-0.20 + dx, TOP, 0.075 - 0.4 * dx), (0, 1, 0), [(0.0, 0.0), (0.017, 0.0), (0.019, 0.040), (0.013, 0.056), (0.0, 0.060)], slope.ZINC, segments=10)
        for s in (-1, 1):  # gloves drying on the bench
            b.box((-0.30 + 0.12 * s, SEAT + 0.013, BENCH_Z - 0.01), (0.095, 0.026, 0.150), "TrimSlope:flagRed", yaw=18 * s, bevel=0.012)
            b.box((-0.30 + 0.12 * s + 0.055 * s, SEAT + 0.012, BENCH_Z + 0.025), (0.055, 0.022, 0.040), "TrimSlope:flagRed", yaw=-30 * s, bevel=0.009)
    if snow:
        slope.snow_pad(b, -half, half, -0.375, 0.375, TOP, snow * 0.42, 1.0, nx=18, nz=11)
        for side in (-1, 1):
            slope.snow_pad(b, -half, half, side * BENCH_Z - 0.14, side * BENCH_Z + 0.14, SEAT, snow * 0.36, 2.0 + side, nx=16, nz=7)
            for x in (-half + 0.28, half - 0.28):
                slope.snow_mound(b, x, side * BENCH_Z, 0.36, 0.34, 0.11, 5.0 + x + side, below=0.3)
    return b


if __name__ == "__main__":
    art.run(__file__, {"TerraceTable": table(), "TerraceTableLaid": table(laid=True), "TerraceTableSnow": table(snow=0.34)})
