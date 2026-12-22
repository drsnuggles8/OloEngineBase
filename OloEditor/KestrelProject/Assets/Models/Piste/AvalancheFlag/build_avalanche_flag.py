"""KESTREL avalanche flag: a red flag on a tall pole, run up when a slope is closed for avalanche danger.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_avalanche_flag.py

See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402


def avalanche_flag(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    b.tube((0, -slope.PROP_FOUNDATION, 0), (0, 1.4, 0), 0.036, slope.POLE, sides=9, radius_b=0.032, caps=False)
    b.tube((0, 1.4, 0), (0.012, 3.55, 0), 0.032, slope.POLE, sides=9, radius_b=0.022, caps=False)
    b.lathe((0.012, 3.54, 0), (0, 1, 0), [(0.022, 0.0), (0.034, 0.004), (0.036, 0.018), (0.028, 0.036), (0.0, 0.044)], slope.RED, segments=10)
    # The halyard: through an eye under the knob, down the pole, hitched to a cleat within reach.
    b.lathe((0.038, 3.475, 0), (0, 0, 1), [(0.007, -0.004), (0.016, -0.004), (0.016, 0.004), (0.007, 0.004), (0.007, -0.004)], slope.IRON, segments=8)
    slope.hang(b, (0.046, 3.46, 0.012), (0.050, 1.24, 0.014), 0.0, 0.0035, slope.ROPE, n=3, sides=4)
    slope.hang(b, (0.046, 3.46, -0.012), (0.052, 1.24, -0.010), 0.0, 0.0035, slope.ROPE, n=3, sides=4)
    b.box((0.043, 1.20, 0), (0.026, 0.028, 0.024), slope.LARCH, bevel=0.004)
    b.box((0.058, 1.20, 0), (0.014, 0.145, 0.016), slope.LARCH, bevel=0.005)
    for k in range(3):
        b.torus((0.058, 1.185 + 0.012 * k, 0), (0.1 * (-1) ** k, 1, 0.05), 0.0125, 0.0036, slope.ROPE, segments=8, sides=4)
    slope.flag(b, (0.052, 3.44, 0.0), 0.86, 0.66, "TrimSlope:flagRed", wave=0.075, sagging=0.16, seed=0.7, nu=11, nv=6)
    for y in (3.43, 2.79):  # toggles in the hoist
        b.tube((0.052, y - 0.022, 0), (0.052, y + 0.022, 0), 0.007, slope.LARCH, sides=6)
    for k in range(6):
        a = math.tau * k / 6
        c, q = math.cos(a), math.sin(a)
        b.beam((c * 0.052, -0.30, q * 0.052), (c * 0.068, 0.07 + 0.02 * (k % 3), q * 0.068), 0.045, 0.026, slope.PLANKS[k % 2], up=(-q, 0, c), bevel=0.004)
    if snow:
        slope.snow_ball(b, 0.012, 3.575, 0, 0.034, snow * 0.14, 2)
        slope.snow_mound(b, 0, 0, 0.42, 0.40, 0.21, 6.0, sides=11, rings=4)
    return b


if __name__ == "__main__":
    art.run(__file__, {"AvalancheFlag": avalanche_flag(), "AvalancheFlagSnow": avalanche_flag(0.34)})
