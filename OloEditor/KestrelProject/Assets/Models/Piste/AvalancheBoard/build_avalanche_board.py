"""KESTREL avalanche board: a warning on two larch posts, with a plate below it that says how great the danger is today.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_avalanche_board.py

One part for each plate (low, moderate, great), bare and snowed. See README.md beside this file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402


def board(level: str, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    half = 0.36
    for sx in (-1, 1):
        slope.round_post(b, sx * half, 0, 2.02, 0.052, lean=(sx * 0.008, 0.0), sides=10)
    # Two rails let into the posts carry the board; a little roof keeps the worst off the lettering.
    for y in (1.36, 1.72):
        b.box((0, y, 0.050), (2 * half + 0.20, 0.080, 0.026), slope.PLANKS[1], bevel=0.005)
        for sx in (-1, 1):
            for up in (-0.018, 0.018):
                b.lathe((sx * half, y + up, 0.063), (0, 0, 1), [(0.0095, 0.0), (0.0085, 0.003), (0.0, 0.005)], slope.ZINC, segments=6)
    b.picture(-0.2875 + 0.010, 1.31, 0.575 - 0.020, 0.4475 - 0.008, 0.087, 0.024, "TrimSigns:avalanche", slope.LARCH, margin=0.014, chamfer=0.004)
    for side in (-1, 1):
        z0, z1 = 0.055, 0.055 + side * 0.135
        b.beam((-half - 0.15, 1.965 - 0.028, (z0 + z1) / 2), (half + 0.15, 1.965 - 0.028, (z0 + z1) / 2), 0.020, 0.160, slope.PLANKS[0], up=(0, 1, side * 0.42), bevel=0.004)
    b.box((0, 1.977, 0.055), (2 * half + 0.32, 0.030, 0.045), slope.PLANKS[1], bevel=0.006)
    # The plate slides into two hooks, so it can be changed every morning.
    b.picture(-0.125 + 0.004, 1.100, 0.25 - 0.008, 0.125 - 0.006, 0.075, 0.005, f"TrimSigns:level{level}", slope.ZINC, margin=0.004, chamfer=0.001)
    b.box((0, 1.262, 0.050), (2 * half + 0.16, 0.055, 0.024), slope.PLANKS[1], bevel=0.005)
    for x in (-0.095, 0.095):
        b.pipe([(x, 1.262, 0.062), (x, 1.262, 0.082), (x, 1.205, 0.084), (x, 1.205, 0.074)], 0.0032, slope.IRON, sides=5, bend=0.006, steps=1)
    if snow:
        slope.snow_gable(b, -half - 0.15, half + 0.15, 0.055, 0.145, 1.990, 0.42, snow * 0.34, 3.0)
        slope.snow_line(b, (-half - 0.07, 1.2895, 0.050), (half + 0.07, 1.2895, 0.050), 0.022, snow * 0.07, 2.0)
        for k, sx in enumerate((-1, 1)):
            slope.snow_mound(b, sx * half, 0, 0.44, 0.42, 0.21, 4.0 + k, sides=10, rings=4)
    return b


if __name__ == "__main__":
    art.run(__file__, {f"AvalancheBoard{level}{'Snow' if s else ''}": board(level, s) for level in ("Low", "Mid", "High") for s in (0.0, 0.34)})
