"""KESTREL gondola with cabins for eight of 1986: the valley (drive) and top (return) stations, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gondola_1986_stations.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_gondola_1986_kit as gondola  # noqa: E402
import kestrel_station_kit as st  # noqa: E402


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    gondola.station(b, driven=True, snow=snow)
    return st.keep_clear(b, "Gondola1986Valley")


def top(snow: float = 0.0) -> art.Builder:
    """The same station turned round: the line goes down towards -Z, so the cabins that come up, on +X, are at -X in the kit's frame."""
    b = art.Builder(finish=True)
    with b.push((0, 0, 0), 180):
        gondola.station(b, driven=False, snow=snow)
    return st.keep_clear(b, "Gondola1986Top")


def cabins(*places: float) -> art.Builder:
    """Cabins at these metres of their way through the valley station: with Tools/ArtPipeline/dry/touching.py they prove that they pass."""
    b = art.Builder(finish=True)
    for s in places:
        gondola.passing(b, s)
    return b


def busy(driven: bool = True, snow: float = 0.0) -> art.Builder:
    """The station at work, for a look with dry_run.py only."""
    b = art.Builder(finish=True)
    gondola.station(b, driven=driven, snow=snow)
    for k in range(8):
        gondola.passing(b, 13.2 + 3.6 * k)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Gondola1986ValleyStation": valley(), "Gondola1986ValleyStationSnow": valley(0.42), "Gondola1986TopStation": top(), "Gondola1986TopStationSnow": top(0.42)})
