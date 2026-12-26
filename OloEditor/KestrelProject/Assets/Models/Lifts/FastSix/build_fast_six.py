"""KESTREL detachable chairlift for six, about 1993: chairs and tower, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fast_six.py

The stations are build_fast_six_stations.py's. See README.md beside this file for sources, attachment points and how the lift works.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_sixlift_kit as six  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "FastSixChair": made(six.chair),
        "FastSixChairOpen": made(six.chair, bar_up=True),
        "FastSixChairSnow": made(six.chair, bar_up=True, snow=0.09),
        "FastSixTower": made(six.tower),
        "FastSixTowerSnow": made(six.tower, 0.34),
    })
