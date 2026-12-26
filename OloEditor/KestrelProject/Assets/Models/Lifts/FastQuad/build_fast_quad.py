"""KESTREL fast chairlift for four, about 1981: chairs with bar and hood, and the tower, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fast_quad.py

The stations are build_fast_quad_stations.py's. See README.md beside this file for sources, attachment points and how the lift works.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_fastlift_kit as fast  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def without_hood(bar: float) -> art.Builder:
    """The hooded chair but for its hood, the bar turned `bar` degrees: for Tools/ArtPipeline/dry/touching.py, which proves that the hood can turn."""
    b = art.Builder(finish=True)
    fast.grip(b)
    fast.frame(b, hooded=True)
    for x in fast.q.PLACES:
        fast.seat(b, x)
    fast.bar(b, bar, hooded=True)
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "FastQuadChair": made(fast.chair),
        "FastQuadChairOpen": made(fast.chair, bar_up=True),
        "FastQuadChairSnow": made(fast.chair, bar_up=True, snow=0.09),
        "FastQuadHoodChair": made(fast.chair, hooded=True),
        "FastQuadHoodChairOpen": made(fast.chair, bar_up=True, hooded=True, open_hood=True),
        "FastQuadTower": made(fast.tower),
        "FastQuadTowerSnow": made(fast.tower, 0.34),
    })
