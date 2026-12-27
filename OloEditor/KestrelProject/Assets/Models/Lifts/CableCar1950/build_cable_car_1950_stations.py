"""Builds both stations of the small cable car of 1950, bare and after a night's snow, and the wheel of the top one. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_cable_car_1950_station as stations  # noqa: E402
import kestrel_station_kit as st  # noqa: E402


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    stations.station(b, False, snow)
    return st.keep_clear(b, "CableCar1950Valley")


def top(snow: float = 0.0) -> art.Builder:
    """The top station's line runs towards -Z: the same frame turned round."""
    b = art.Builder(finish=True)
    with b.push((0, 0, 0), 180):
        stations.station(b, True, snow)
    return st.keep_clear(b, "CableCar1950Top")


def wheel() -> art.Builder:
    b = art.Builder(finish=True)
    stations.wheel(b)
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "CableCar1950ValleyStation": valley(),
        "CableCar1950ValleyStationSnow": valley(0.36),
        "CableCar1950TopStation": top(),
        "CableCar1950TopStationSnow": top(0.36),
        "CableCar1950HaulWheel": wheel(),
    })
