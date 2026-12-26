"""KESTREL gondola with cabins for eight of 1986: the cabin shut, open and under snow, and the tower, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gondola_1986.py

The stations are build_gondola_1986_stations.py's. See README.md beside this file for sources, attachment points and how the lift works.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_gondola_1986_kit as gondola  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def doors(opened: float) -> art.Builder:
    b = art.Builder(finish=True)
    for way in (-1, 1):
        gondola.leaf(b, way, opened)
    return b


def past_tower(z: float, swing: float = 0.0) -> art.Builder:
    """A cabin on the rope `z` metres before a tower, swung `swing` degrees towards it: for touching.py against `made(gondola.tower)`."""
    import math

    b = art.Builder(finish=True)
    a = math.radians(swing)
    b.push_axes((-gondola.q.HALF, gondola.q.TOWER_ROPE, z), (math.cos(a), math.sin(a), 0), (-math.sin(a), math.cos(a), 0))
    gondola.cabin(b)
    b.pop()
    return b


def without_doors() -> art.Builder:
    """The cabin but for its two leaves: for Tools/ArtPipeline/dry/touching.py, which proves that they can slide."""
    b = art.Builder(finish=True)
    for part in (gondola.grip, gondola.hanger, gondola.shell, gondola.inside, gondola.numbers):
        part(b)
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "Gondola1986Cabin": made(gondola.cabin),
        "Gondola1986CabinOpen": made(gondola.cabin, opened=1.0),
        "Gondola1986CabinSnow": made(gondola.cabin, snow=0.10),
        "Gondola1986Tower": made(gondola.tower),
        "Gondola1986TowerSnow": made(gondola.tower, 0.34),
    })
