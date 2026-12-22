"""KESTREL wooden sleds: the low ash sled every child had, and an old one with horns and flaking green paint.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_wooden_sled.py

See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402


def runner(b: art.Builder, x: float, line, wide: float, thick: float, material: str, shoe: str):
    """A steam-bent runner along `line` ((z, y) of its middle) with a steel shoe under the part that touches the snow."""
    pts = props.eased([(x, y, z) for z, y in line], 3)
    props.bent_bar(b, pts, (1, 0, 0), wide, thick, material)
    low = [p for p in pts if p[1] < wide * 1.6]
    off = wide / 2 + 0.0020
    under = []
    for k, p in enumerate(low):
        a, c = low[max(k - 1, 0)], low[min(k + 1, len(low) - 1)]
        dy, dz = c[1] - a[1], c[2] - a[2]
        n = math.hypot(dy, dz)
        under.append((p[0], p[1] - dz / n * off, p[2] + dy / n * off))
    props.bent_bar(b, under, (1, 0, 0), 0.0045, thick * 0.86, shoe)


def davos() -> art.Builder:
    """Low and long: bent ash runners, three trestles, slats along it, a cord to pull it by."""
    b = art.Builder(finish=True)
    ash, iron = props.BEECH, props.HOOP
    b.push((0, 0, -0.135))  # the pivot is the middle of the whole, cord included
    half = 0.150
    line = [(-0.500, 0.034), (-0.440, 0.020), (0.20, 0.020), (0.36, 0.026), (0.46, 0.052), (0.525, 0.098), (0.552, 0.150), (0.540, 0.205), (0.495, 0.238)]
    for side in (-1, 1):
        runner(b, side * half, line, 0.026, 0.024, ash, iron)
    seat = 0.232
    for z in (-0.355, 0.0, 0.330):  # trestles: two splayed legs under a crosspiece
        b.box((0, seat - 0.024, z), (2 * half + 0.050, 0.026, 0.032), ash, bevel=0.004)
        for side in (-1, 1):
            b.beam((side * half, 0.034, z), (side * (half - 0.022), seat - 0.036, z), 0.026, 0.024, ash, up=(0, 0, 1), bevel=0.003)
            b.beam((side * (half - 0.010), 0.105, z), (side * (half - 0.070), seat - 0.036, z), 0.012, 0.010, iron, up=(0, 0, 1))
    b.box((0, 0.226, 0.500), (2 * half + 0.055, 0.026, 0.028), ash, bevel=0.005)
    for k in range(6):
        x = -half + 0.004 + (2 * half - 0.008) * k / 5
        z1 = 0.455 if k in (0, 5) else 0.400
        b.box((x, seat - 0.004, (z1 - 0.455) / 2), (0.034, 0.015, z1 + 0.455), ash, bevel=0.003)
        for z in (-0.355, 0.0, 0.330):
            b.lathe((x, seat + 0.0035, z), (0, 1, 0), [(0.0052, 0.0), (0.0045, 0.0012), (0.0, 0.0018)], iron, segments=6)
    b.pipe([(-half + 0.02, 0.215, 0.520), (-0.11, 0.05, 0.66), (0.02, 0.012, 0.80), (0.12, 0.012, 0.72), (0.13, 0.05, 0.63), (half - 0.02, 0.215, 0.520)], 0.0048, slope.ROPE, sides=6, bend=0.08, steps=3)
    for side in (-1, 1):
        slope.tied(b, side * (half - 0.02), 0.224, 0.505, 0.012, 0.0048, turns=2)
    b.pop()
    return b


def horned() -> art.Builder:
    """After the sled in the farmhouse museum: runners that rise into two horns, two bearers, two broad slats and the rails."""
    b = art.Builder(finish=True)
    paint, iron = "TrimJoinery:green0", "TrimJoinery:iron"
    b.push((0, 0, -0.135))
    half = 0.205
    for side in (-1, 1):
        x = side * half
        line = [(-0.545, 0.050), (-0.470, 0.026), (0.22, 0.026), (0.40, 0.036), (0.52, 0.078), (0.60, 0.150), (0.655, 0.250), (0.700, 0.370), (0.735, 0.470)]
        runner(b, x, line, 0.040, 0.034, paint, iron)
        # The rail along the top leans outwards and runs into the horn.
        b.beam((x - side * 0.012, 0.262, -0.560), (x + side * 0.002, 0.270, 0.655), 0.034, 0.040, paint, up=(0, 1, 0), bevel=0.008)
        b.lathe((x, 0.474, 0.737), (0, 0.94, 0.33), [(0.0, -0.030), (0.021, -0.026), (0.024, 0.0), (0.019, 0.020), (0.0, 0.026)], paint, segments=9)
        for z in (-0.330, 0.300):
            b.beam((x, 0.044, z), (x - side * 0.010, 0.215, z), 0.044, 0.034, paint, up=(0, 0, 1), bevel=0.005)
    for z in (-0.330, 0.300):
        b.box((0, 0.232, z), (2 * half + 0.115, 0.034, 0.044), paint, bevel=0.008)
    for x in (-0.068, 0.068):
        b.box((x, 0.260, -0.035 + 0.012 * (x > 0)), (0.064, 0.020, 1.02), paint, bevel=0.005)
        for z in (-0.330, 0.300):
            b.lathe((x, 0.270, z), (0, 1, 0), [(0.0075, 0.0), (0.0065, 0.002), (0.0, 0.003)], iron, segments=6)
    b.pipe([(-half, 0.395, 0.715), (-0.12, 0.20, 0.80), (0.0, 0.13, 0.84), (0.12, 0.20, 0.80), (half, 0.395, 0.715)], 0.0065, "TrimJoinery:stain", sides=6, bend=0.10, steps=3)
    b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {"WoodenSled": davos(), "WoodenSledHorned": horned()})
