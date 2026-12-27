"""Builds both stations of the gondola with egg-shaped cabins of 1972, bare and under snow. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_gondola_1972_kit as gondola  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

q = gondola.q


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    gondola.station(b, True, snow)
    return st.keep_clear(b, "Gondola1972Valley")


def top(snow: float = 0.0) -> art.Builder:
    """The top station's line runs towards -Z: the same building turned round."""
    b = art.Builder(finish=True)
    with b.push((0, 0, 0), 180):
        gondola.station(b, False, snow)
    return st.keep_clear(b, "Gondola1972Top")


def cabins(*places: float) -> art.Builder:
    """Cabins at these metres of their way through the valley station: with dry/touching.py they prove that they pass."""
    import math

    b = art.Builder(finish=True)
    line = gondola.small.loop(0.0, q.FRONT + 1.0, m_=q)
    for s in places:
        (x, z), (nx, nz) = gondola.big.along(line, s)
        b.push_axes((x, q.ROPE, z), (-nx, 0, -nz), (0, 1, 0))
        gondola.cabin(b)
        b.pop()
    return b


def busy(snow: float = 0.0) -> art.Builder:
    b = valley(snow)
    b2 = gondola.small.loop(0.0, q.FRONT + 1.0, m_=q)
    for s in (1.4, 7.4, 10.0, 12.8, 15.6, 21.4):
        (x, z), (nx, nz) = gondola.big.along(b2, s)
        b.push_axes((x, q.ROPE, z), (-nx, 0, -nz), (0, 1, 0))
        gondola.cabin(b)
        b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "Gondola1972ValleyStation": valley(),
        "Gondola1972ValleyStationSnow": valley(0.40),
        "Gondola1972TopStation": top(),
        "Gondola1972TopStationSnow": top(0.40),
    })
