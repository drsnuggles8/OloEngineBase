"""KESTREL arrow boards without text, and the pole they are let into: the game writes number and name on them (#2186).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_arrow_board.py

One board for each colour, painted on both sides, so half a turn makes it point the other way. See README.md beside this
file for the text fields, which are also in the spec.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

LENGTH, HEIGHT, THICK = 1.10, 0.1875, 0.028
SQUARE = -0.10  # where the square end is; the pole's middle is x = 0
POLE, LARCH, ZINC = "TrimBoards:pole", "TrimBoards:larch", "TrimBoards:zinc"
TOP, RADIUS = 2.70, 0.066


def board(colour: str, snow: float = 0.0) -> art.Builder:
    """A finger board that passes through the pole; its lower edge is y = 0."""
    b = art.Builder(finish=True)
    tip = 0.52 * HEIGHT
    end, neck, z = SQUARE + LENGTH, SQUARE + LENGTH - tip, THICK / 2
    rim = [(SQUARE, 0.0), (neck, 0.0), (end, HEIGHT / 2), (neck, HEIGHT), (SQUARE, HEIGHT)]
    rect = (SQUARE, 0.0, SQUARE + LENGTH, HEIGHT)
    slope.pictured(b, [(x, y, z) for x, y in rim], f"TrimBoards:arrow{colour}", rect)
    slope.pictured(b, [(x, y, -z) for x, y in rim[::-1]], f"TrimBoards:arrow{colour}", rect)
    for (xa, ya), (xb, yb) in zip(rim, rim[1:] + rim[:1]):
        b.poly([(xa, ya, -z), (xb, yb, -z), (xb, yb, z), (xa, ya, z)], LARCH)
    for side in (-1, 1):  # screws at the ends only, clear of number and name
        for x, y in ((SQUARE + 0.022, 0.024), (SQUARE + 0.022, HEIGHT - 0.024), (end - 0.052, HEIGHT / 2)):
            b.lathe((x, y, side * z), (0, 0, side), [(0.0085, 0.0), (0.0075, 0.0018), (0.0, 0.0024)], ZINC, segments=7)
    if snow:
        slope.snow_line(b, (SQUARE + 0.005, HEIGHT + 0.004, 0), (-RADIUS - 0.004, HEIGHT + 0.004, 0), 0.030, snow * 0.09, 1.0)
        slope.snow_line(b, (RADIUS + 0.004, HEIGHT + 0.004, 0), (neck - 0.005, HEIGHT + 0.004, 0), 0.036, snow * 0.15, 2.0)
    return b


def pole(snow: float = 0.0) -> art.Builder:
    """The pole for up to five boards: 2.7 m of peeled larch."""
    b = art.Builder(finish=True)
    slope.round_post(b, 0, 0, TOP, RADIUS, material=POLE, sides=11)
    if snow:
        slope.snow_ball(b, 0, TOP - 0.01, 0, RADIUS * 1.02, snow * 0.28, 3)
        slope.snow_mound(b, 0, 0, 0.52, 0.48, 0.24, 5.0)
    return b


if __name__ == "__main__":
    parts = {f"ArrowBoard{c}{'Snow' if s else ''}": board(c, s) for c in ("Blue", "Red", "Black", "Plain") for s in (0.0, 0.34)}
    art.run(__file__, {**parts, "SignpostPole": pole(), "SignpostPoleSnow": pole(0.34)})
