"""KESTREL 1950s car park (kestrel.building.parking, 32 x 0.55 x 24 m).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_parking.py

A rolled-gravel bed edged with larch kerbs, its bays marked by wheel-stop logs.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402

SX, SZ = 32.0, 24.0


def parking() -> art.Builder:
    b = art.Builder()
    b.box((0, 0.15, 0), (SX - 0.6, 0.3, SZ - 0.6), "Gravel", bevel=0.05)
    for z in (-SZ / 2 + 0.2, SZ / 2 - 0.2):
        b.box((0, 0.27, z), (SX, 0.54, 0.4), "LarchBoardsDark", bevel=0.04, uv_axes=((0, 1, 0), (1, 0, 0)))
    for x in (-SX / 2 + 0.2, SX / 2 - 0.2):
        b.box((x, 0.27, 0), (0.4, 0.54, SZ - 0.8), "LarchBoardsDark", bevel=0.04, uv_axes=((0, 1, 0), (0, 0, 1)))
    # Two rows of bays, nose to nose either side of the aisle, 2.5 m wide.
    for row_z in (-SZ / 2 + 5.6, SZ / 2 - 5.6):
        for k in range(11):
            x = -SX / 2 + 2.0 + k * 2.75
            b.tube((x - 0.8, 0.38, row_z), (x + 0.8, 0.38, row_z), 0.1, "LarchBoardsDark", sides=8)
    # A field-stone island with a lamp-less bollard marks the entrance in the 1950s manner.
    for x in (-3.5, 3.5):
        b.rock((x, 0.3, SZ / 2 - 0.2), 0.28, "Fieldstone", seed=int(50 + x), squash=(1.2, 0.8, 1.0))
    return b


if __name__ == "__main__":
    art.run(__file__, {"Parking": parking()})
