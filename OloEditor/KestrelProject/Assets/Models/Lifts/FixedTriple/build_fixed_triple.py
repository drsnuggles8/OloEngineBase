"""KESTREL fixed chairlift for three of 1973: the bench under a single tube and the tower with eight wheels a side. The stations are build_fixed_triple_stations.py's.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fixed_triple.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_tubelift_kit as tube  # noqa: E402

GAUGE = 4.8  # rope centre to rope centre, metres
ROPE = 11.40  # rope contact on a tower


def tower(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    tube.tower(b, GAUGE, ROPE, snow, radius=0.34, narrow=0.26, count=8)
    return b


def chair(open_: bool = False, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    tube.triple_chair(b, open_, snow)
    return b


if __name__ == "__main__":
    art.run(__file__, {"FixedTripleTower": tower(), "FixedTripleTowerSnow": tower(0.42), "FixedTripleChair": chair(), "FixedTripleChairOpen": chair(True), "FixedTripleChairSnow": chair(True, 0.09)})
