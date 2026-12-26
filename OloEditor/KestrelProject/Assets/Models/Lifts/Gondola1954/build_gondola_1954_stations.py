"""Builds both stations of the small gondola of 1954, bare and under snow. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_gondola_1954_kit as gondola  # noqa: E402
import kestrel_station_kit as st  # noqa: E402

q = gondola.q


def valley(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    gondola.station(b, True, snow)
    return st.keep_clear(b, "Gondola1954Valley")


def top(snow: float = 0.0) -> art.Builder:
    """The top station's line runs towards -Z: the same building turned round."""
    b = art.Builder(finish=True)
    with b.push((0, 0, 0), 180):
        gondola.station(b, False, snow)
    return st.keep_clear(b, "Gondola1954Top")


def cabins(*places: float) -> art.Builder:
    """Cabins at these metres of their way through the valley station: with dry/touching.py they prove that they pass."""
    import math

    b = art.Builder(finish=True)
    line = gondola.loop(0.0, q.FRONT + 1.0)
    for s in places:
        (x, z), (nx, nz) = gondola.big.along(line, s)
        b.push_axes((x, q.ROPE, z), (-nx, 0, -nz), (0, 1, 0))
        gondola.cabin(b)
        b.pop()
    return b


def busy(snow: float = 0.0) -> art.Builder:
    b = valley(snow)
    b2 = gondola.loop(0.0, q.FRONT + 1.0)
    for s in (1.0, 6.0, 8.2, 10.4, 12.6, 20.0):
        (x, z), (nx, nz) = gondola.big.along(b2, s)
        b.push_axes((x, q.ROPE, z), (-nx, 0, -nz), (0, 1, 0))
        gondola.cabin(b)
        b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "Gondola1954ValleyStation": valley(),
        "Gondola1954ValleyStationSnow": valley(0.38),
        "Gondola1954TopStation": top(),
        "Gondola1954TopStationSnow": top(0.38),
    })
