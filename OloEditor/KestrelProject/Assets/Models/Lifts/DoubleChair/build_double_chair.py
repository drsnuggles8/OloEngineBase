"""KESTREL 1950s double chairlift: lattice tower, two-seat chair, valley and top stations.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_double_chair.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

GAUGE = 4.2
TOWER_HEIGHT = 10.0
WHEEL_HEIGHT = 3.6


def tower() -> art.Builder:
    b = art.Builder()
    parts.lattice_tower(b, TOWER_HEIGHT, base=2.0, top=0.8, panels=7)
    parts.crossarm(b, TOWER_HEIGHT, GAUGE, sheaves=6, top=0.8)
    b.box((0, 2.6, -0.72), (0.4, 0.3, 0.02), "Signboard")
    return b


def carrier() -> art.Builder:
    b = art.Builder()
    parts.chair(b, seats=2)
    return b


def station(drive: bool) -> art.Builder:
    b = art.Builder()
    parts.station(b, GAUGE, WHEEL_HEIGHT, drive, line=1 if drive else -1, house=(4.4, 5.2, 3.4), platform=2.8)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {"DoubleChairTower": tower(), "DoubleChairCarrier": carrier(), "DoubleChairValleyStation": station(True), "DoubleChairTopStation": station(False)},
    )
