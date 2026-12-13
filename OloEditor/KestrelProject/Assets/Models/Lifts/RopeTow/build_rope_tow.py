"""KESTREL 1950s rope tow: timber post with pulley, drive shed and return trestle.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_rope_tow.py

A rope tow has no carriers: skiers grip the moving rope. See README.md beside this file.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

ROPE_HEIGHT = 1.0  # the uphill rope at hand height
GAUGE = 1.8


def post() -> art.Builder:
    """A larch post with a crossarm: the uphill rope runs in a low pulley, the return one high."""
    b = art.Builder()
    b.box((0, 0.0, 0), (0.6, 0.5, 0.6), "Fieldstone", bevel=0.03)
    b.box((0, 1.4, 0), (0.2, 2.8, 0.2), "LarchBoardsDark", bevel=0.02, uv_axes=((1, 0, 0), (0, 1, 0)))
    b.beam((-GAUGE / 2 - 0.1, 2.45, 0), (GAUGE / 2 + 0.1, 2.45, 0), 0.14, 0.12, "LarchBoardsDark", bevel=0.015)
    b.beam((-0.05, 1.9, 0), (-GAUGE / 2, 2.38, 0), 0.08, 0.08, "LarchBoardsDark")
    for x, y in ((GAUGE / 2, ROPE_HEIGHT), (-GAUGE / 2, 2.25)):
        b.box((x, y + 0.12, 0), (0.08, 0.3, 0.06), "GalvanisedSteel", bevel=0.005)
        parts.sheave(b, (x, y + 0.12 - 0.14, 0), radius=0.14, width=0.05)
    b.beam((0.1, ROPE_HEIGHT + 0.25, 0), (GAUGE / 2, ROPE_HEIGHT + 0.25, 0), 0.06, 0.06, "GalvanisedSteel")
    return b


def drive() -> art.Builder:
    b = art.Builder()
    parts.drive_shed(b, 2.6, 3.2, 0.55, 1.1)
    return b


def ret() -> art.Builder:
    """The top end: a timber trestle carrying the horizontal return pulley and its weight."""
    b = art.Builder()
    b.box((0, 0.15, 0), (2.6, 0.3, 1.6), "Fieldstone", bevel=0.03)
    for x in (-0.9, 0.9):
        for z in (-0.5, 0.5):
            b.box((x, 1.0, z), (0.16, 1.7, 0.16), "LarchBoardsDark", bevel=0.015, uv_axes=((1, 0, 0), (0, 1, 0)))
    b.box((0, 1.85, 0), (2.2, 0.16, 1.3), "LarchBoardsDark", bevel=0.015)
    b.torus((0, 1.98, 0), (0, 1, 0), GAUGE / 2, 0.05, "PaintedSteelGreen", segments=40, sides=8)
    b.tube((0, 1.9, 0), (0, 2.1, 0), 0.12, "PaintedSteelGreen", sides=12)
    b.box((0, 0.9, -1.2), (0.6, 0.8, 0.6), "LimePlaster", bevel=0.03)  # the tension weight
    b.tube((0, 1.3, -1.2), (0, 1.98, -0.1), 0.012, "WireRope", sides=5)
    return b


if __name__ == "__main__":
    art.run(__file__, {"RopeTowPost": post(), "RopeTowDrive": drive(), "RopeTowReturn": ret()})
