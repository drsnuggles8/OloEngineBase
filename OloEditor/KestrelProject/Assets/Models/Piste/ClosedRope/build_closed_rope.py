"""KESTREL closed-run rope: two pickets, a line with red rags across the run, and the board that says why.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_closed_rope.py

See README.md beside this file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

HALF = 2.0  # the pickets stand 4 m apart
LINE = 1.06


def closed(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    for sx in (-1, 1):
        slope.round_post(b, sx * HALF, 0, 1.28, 0.040, lean=(sx * 0.035, 0.0), sides=8)
        b.lathe((sx * (HALF + 0.030), 1.10, 0), (0.035 * sx, 1.0, 0), [(0.0385, 0.0), (0.0405, 0.002), (0.0385, 0.085), (0.0360, 0.087)], slope.RED, segments=9)
        slope.tied(b, sx * (HALF + 0.026), LINE, 0, 0.0365, 0.009)
        # The line runs on to a peg, so that it stays taut when somebody leans on it.
        slope.hang(b, (sx * (HALF + 0.05), LINE, 0), (sx * (HALF + 0.72), 0.06, 0.05), 0.03, 0.0085, slope.ROPE, n=5, sides=5)
        b.tube((sx * (HALF + 0.76), -0.34, 0.054), (sx * (HALF + 0.70), 0.13, 0.05), 0.017, slope.POLE, sides=6, radius_b=0.014)
    a, c, drop = (-HALF + 0.03, LINE, 0.0), (HALF - 0.03, LINE, 0.0), 0.20
    slope.hang(b, a, c, drop, 0.0095, slope.ROPE, n=16, sides=5)
    at = lambda u: tuple(p + (q - p) * u - (4 * drop * u * (1 - u) if i == 1 else 0.0) for i, (p, q) in enumerate(zip(a, c)))  # noqa: E731
    for k, u in enumerate((0.09, 0.19, 0.28, 0.72, 0.81, 0.91)):
        x, y, z = at(u)
        slope.pennant(b, x, y - 0.004, z, 0.13, 0.20, seed=float(k))
    # The board hangs from the line on two loops, turned a little by the wind.
    left, right = at(0.44), at(0.56)
    with b.push((0, 0, 0), 5.0):
        top = min(left[1], right[1]) - 0.075
        b.picture(-0.3125 + 0.012, top - 0.4375 + 0.012, 0.625 - 0.024, 0.4375 - 0.024, 0.013, 0.026, "TrimSigns:closed", slope.LARCH, margin=0.014, chamfer=0.004)
        for x in (-0.24, 0.24):
            b.pipe([(x - 0.012, top - 0.01, 0.0), (x - 0.013, top + 0.070, 0.0), (x + 0.013, top + 0.070, 0.0), (x + 0.012, top - 0.01, 0.0)], 0.0055, slope.ROPE, sides=5, bend=0.012, steps=2)
        if snow:
            slope.snow_line(b, (-0.31, top + 0.002, 0), (0.31, top + 0.002, 0), 0.036, snow * 0.17, 2.0)
    if snow:
        for k, sx in enumerate((-1, 1)):
            slope.snow_ball(b, sx * (HALF + 0.035), 1.27, 0, 0.044, snow * 0.20, k)
            slope.snow_mound(b, sx * HALF, 0, 0.36, 0.33, 0.17, 3.0 + k, sides=9, rings=3)
    return b


if __name__ == "__main__":
    art.run(__file__, {"ClosedRope": closed(), "ClosedRopeSnow": closed(0.34)})
