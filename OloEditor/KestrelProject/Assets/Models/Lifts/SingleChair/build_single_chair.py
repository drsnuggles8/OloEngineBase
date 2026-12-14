"""KESTREL 1950s single chairlift: tower, chair, valley (drive) station and top (return) station.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_single_chair.py

Pilot asset of #1930's art pipeline; see README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

GAUGE = 2.4  # rope centre to rope centre, metres
TOWER_HEIGHT = 8.0  # ground to crossarm
WHEEL_HEIGHT = 3.2  # bullwheel plane above station ground
WHEEL_RADIUS = GAUGE / 2


def tower() -> art.Builder:
    b = art.Builder()
    parts.lattice_tower(b, TOWER_HEIGHT, base=1.7, top=0.7, panels=6)
    parts.crossarm(b, TOWER_HEIGHT, GAUGE, sheaves=4)
    # Tower number plate facing downhill.
    b.box((0, 2.4, -0.62), (0.4, 0.3, 0.02), "Signboard")
    return b


def chair() -> art.Builder:
    b = art.Builder()
    parts.chair(b, seats=1)
    return b


def station(drive: bool) -> art.Builder:
    """Valley station (drive house beside the bullwheel) or top station (return wheel, tension)."""
    b = art.Builder()
    parts.station(b, GAUGE, WHEEL_HEIGHT, drive, line=1 if drive else -1)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {
            "SingleChairTower": tower(),
            "SingleChairCarrier": chair(),
            "SingleChairValleyStation": station(drive=True),
            "SingleChairTopStation": station(drive=False),
        },
    )
