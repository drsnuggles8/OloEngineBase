"""KESTREL small gondola of about 1956: the cabin, shut and with its door open, and the tower, bare and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gondola.py

The stations are build_gondola_stations.py's. See README.md beside this file for sources and attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_cabin_kit as cabin  # noqa: E402


def one(turn: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    cabin.gondola(b, turn)
    return b


if __name__ == "__main__":
    art.run(__file__, {"GondolaCabin": one(), "GondolaCabinOpen": one(97.0)})
