"""KESTREL double chairlift of about 1970: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_tube_double_stations.py

The tower and the chair are build_tube_double.py's. See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_tubelift_kit as tube  # noqa: E402

if __name__ == "__main__":
    art.run(__file__, {"TubeDoubleValleyStation": tube.valley(), "TubeDoubleValleyStationSnow": tube.valley(0.38), "TubeDoubleTopStation": tube.top(), "TubeDoubleTopStationSnow": tube.top(0.38)})
