"""Builds the small gondola of 1954: cabin shut, open and under snow, and its tower. Run headless, see README.md here."""

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[3] / "Tools/ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_gondola_1954_kit as gondola  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def past_tower(z: float, swing: float = 0.0) -> art.Builder:
    """A cabin on the rope `z` metres before a tower, swung `swing` degrees towards it: for dry/touching.py against `made(gondola.tower)`."""
    import math

    b = art.Builder(finish=True)
    a = math.radians(swing)
    b.push_axes((-gondola.q.HALF, gondola.q.TOWER_ROPE, z), (math.cos(a), math.sin(a), 0), (-math.sin(a), math.cos(a), 0))
    gondola.cabin(b)
    b.pop()
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "Gondola1954Cabin": made(gondola.cabin),
        "Gondola1954CabinOpen": made(gondola.cabin, opened=95.0),
        "Gondola1954CabinSnow": made(gondola.cabin, snow=0.09),
        "Gondola1954Tower": made(gondola.tower),
        "Gondola1954TowerSnow": made(gondola.tower, 0.34),
    })
