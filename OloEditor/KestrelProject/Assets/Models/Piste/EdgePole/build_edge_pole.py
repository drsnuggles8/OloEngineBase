"""KESTREL piste edge pole: a bamboo cane with a red rag, set in pairs down both sides of a run.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_edge_pole.py

Hundreds stand in one view, so it has a few dozen triangles. See README.md beside this file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402


def edge_pole(colour: str, rag: str) -> art.Builder:
    b = art.Builder(finish=True)
    b.tube((0, -slope.PROP_FOUNDATION, 0), (0.004, 1.02, 0), 0.0145, slope.CANE, sides=5, radius_b=0.0125, caps=False)
    b.tube((0.004, 1.02, 0), (0.022, 1.78, 0.004), 0.0125, slope.CANE, sides=5, radius_b=0.0100, caps=False)
    b.tube((0.022, 1.78, 0.004), (0.030, 2.02, 0.006), 0.0112, colour, sides=5, radius_b=0.0088)
    # The rag: a strip torn from a flag, knotted under the painted tip and hanging out of the wind.
    for off in (0.0012, -0.0012):
        pts = [(0.024, 1.79, off), (0.030, 1.71, off), (0.205, 1.655, 0.030 + off), (0.212, 1.700, 0.022 + off), (0.110, 1.765, -0.012 + off)]
        for corners in ((0, 1, 4), (1, 2, 3), (1, 3, 4)):  # cut the same way on both sides, or they pass through each other
            piece = [pts[k] for k in corners]
            b.poly(piece if off > 0 else piece[::-1], rag)
    return b


if __name__ == "__main__":
    art.run(__file__, {"EdgePoleRed": edge_pole(slope.RED, "TrimSlope:flagRed"), "EdgePoleBlue": edge_pole(slope.BLUE, slope.BLUE)})
