"""KESTREL detachable chairlift for six, about 1993: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fast_six_stations.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_sixlift_kit as six  # noqa: E402
import kestrel_station_kit as st  # noqa: E402


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    six.station(b, driven=True, boarding=1, snow=snow)
    return st.keep_clear(b, "FastSixValley")


def top(snow: float = 0.0) -> art.Builder:
    """The same station turned round: the line goes down towards -Z, and the side of the full chairs, +X, is at -X in the kit's frame."""
    b = art.Builder(finish=True)
    with b.push((0, 0, 0), 180):
        six.station(b, driven=False, boarding=-1, snow=snow)
    return st.keep_clear(b, "FastSixTop")


if __name__ == "__main__":
    art.run(__file__, {"FastSixValleyStation": valley(), "FastSixValleyStationSnow": valley(0.42), "FastSixTopStation": top(), "FastSixTopStationSnow": top(0.42)})
