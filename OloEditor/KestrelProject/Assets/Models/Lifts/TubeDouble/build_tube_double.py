"""KESTREL double chairlift of about 1970: the chair under a bent tube and the round-masted tower. The stations are build_tube_double_stations.py's.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_tube_double.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_tubelift_kit as tube  # noqa: E402

GAUGE = 4.2  # rope centre to rope centre, metres, as on the older double chair
ROPE = 10.91  # rope contact on a tower


def tower(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    tube.tower(b, GAUGE, ROPE, snow)
    return b


def chair(open_: bool = False, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    tube.double_chair(b, open_, snow)
    return b


if __name__ == "__main__":
    art.run(__file__, {"TubeDoubleTower": tower(), "TubeDoubleTowerSnow": tower(0.42), "TubeDoubleChair": chair(), "TubeDoubleChairOpen": chair(True), "TubeDoubleChairSnow": chair(True, 0.09)})
