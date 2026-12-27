"""KESTREL 1950s panorama board (#2292): the painted map of the runs under its own little roof, plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_map_board.py

It stands where people come up from the village and at the top of the lifts: two hewn posts, a boarded back, the map in a
moulded frame, a ledge to lean on and three sample markers that say which colour is how steep.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
import kestrel_slope_sheets  # noqa: E402,F401  the picture

WIDE, FOOT, HEAD = 1.62, 0.86, 2.06  # between the posts, the board's lower and upper edge
RIDGE, HALF, PITCH = 2.44, 0.34, 0.62
STAIN, TIMBER = "TrimJoinery:stain", "TrimTimber:brown0"


def map_board(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1956)
    half = WIDE / 2
    for side in (-1, 1):
        x = side * (half + 0.065)
        b.box((x, (RIDGE - 0.10 - slope.PROP_FOUNDATION) / 2, -0.03), (0.13, RIDGE - 0.10 + slope.PROP_FOUNDATION, 0.13), kit.HEWN, bevel=0.012)
        for way in (-1, 1):  # knee braces under the roof
            b.beam((x, 1.98, -0.03 + way * 0.05), (x, 2.24, -0.03 + way * 0.26), 0.060, 0.055, kit.HEWN, bevel=0.006)
    n = 6
    high = (HEAD - FOOT) / n
    for k in range(n):
        kit.plank(b, (0, FOOT + high * (k + 0.5), -0.050 + 0.012 * (k % 2)), (WIDE + 0.02, high + 0.022, 0.024), rng.choice((TIMBER, "TrimTimber:dark2")), rng, bevel=0.004)
    side = 1.04
    b.picture(-half + 0.075, FOOT + 0.08, side, side, 0.016, 0.030, "PisteMap:picture", STAIN, margin=0.045)
    for k, colour in enumerate(("Blue", "Red", "Black")):
        slope.disc(b, (half - 0.215, FOOT + 0.97 - 0.31 * k, 0.004), 0.115, f"TrimBoards:disc{colour}", back=None, segments=20)
    kit.plank(b, (0, FOOT - 0.040, 0.065), (WIDE + 0.24, 0.036, 0.20), TIMBER, rng, bevel=0.009)
    for x in (-half + 0.20, half - 0.20):
        b.beam((x, FOOT - 0.21, -0.02), (x, FOOT - 0.06, 0.13), 0.045, 0.040, kit.HEWN, bevel=0.005)
    # The roof: two boards on three small rafters, battens over the joints.
    for way in (-1, 1):
        for x in (-half - 0.065, 0.0, half + 0.065):
            b.beam((x, RIDGE - 0.075, -0.03), (x, RIDGE - 0.075 - HALF * PITCH, -0.03 + way * HALF), 0.050, 0.055, kit.HEWN, bevel=0.005)
        for k in range(2):
            a, c = HALF * 1.06 * k / 2, HALF * 1.06 * (k + 1) / 2 + 0.02
            lift = 0.012 * (1 - k)
            b.beam((-half - 0.24, RIDGE - 0.030 - (a + c) / 2 * PITCH + lift, -0.03 + way * (a + c) / 2), (half + 0.24, RIDGE - 0.030 - (a + c) / 2 * PITCH + lift, -0.03 + way * (a + c) / 2), 0.024, 0.215, kit.GREY[k], up=(0, 1, way * PITCH), bevel=0.004)
    b.beam((-half - 0.25, RIDGE + 0.004, -0.03), (half + 0.25, RIDGE + 0.004, -0.03), 0.030, 0.10, kit.GREY[0], bevel=0.006)
    if snow:
        slope.snow_gable(b, -half - 0.24, half + 0.24, -0.03, HALF + 0.03, RIDGE + 0.004, PITCH, snow * 0.42, 3.0)
        slope.snow_line(b, (-half - 0.10, FOOT - 0.020, 0.075), (half + 0.10, FOOT - 0.020, 0.075), 0.17, snow * 0.10, 2.0)
        for k, sx in enumerate((-1, 1)):
            slope.snow_mound(b, sx * (half + 0.065), -0.03, 0.46, 0.42, 0.20, 4.0 + k)
    return b


if __name__ == "__main__":
    art.run(__file__, {"MapBoard": map_board(), "MapBoardSnow": map_board(0.34)})
