"""KESTREL fixed chairlift for three of 1973: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fixed_triple_stations.py

The tower and the chair are build_fixed_triple.py's. See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_tubelift_kit as tube  # noqa: E402

HALF = 2.4  # half the gauge


def valley(snow: float = 0.0) -> art.Builder:
    return tube.valley(snow, HALF, "FixedTripleValley", "TrimModern:plasticOrange", round_=True)


def top(snow: float = 0.0) -> art.Builder:
    return tube.top(snow, HALF, "FixedTripleTop")


if __name__ == "__main__":
    art.run(__file__, {"FixedTripleValleyStation": valley(), "FixedTripleValleyStationSnow": valley(0.38), "FixedTripleTopStation": top(), "FixedTripleTopStationSnow": top(0.38)})
