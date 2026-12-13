"""KESTREL 1950s T-bar: tubular tower, T-bar carrier, valley (drive) and top (return) stations.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_t_bar.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

GAUGE = 3.0  # rope to rope: the uphill and the returning line
TOWER_HEIGHT = 6.5
WHEEL_HEIGHT = 2.8


def tower() -> art.Builder:
    """A tapered tube mast with a symmetric crossarm carrying a sheave train under each rope."""
    b = art.Builder()
    parts.tube_tower(b, TOWER_HEIGHT, radius=0.15)
    parts.crossarm(b, TOWER_HEIGHT, GAUGE, sheaves=2, top=0.3)
    b.box((0, 2.2, -0.2), (0.35, 0.25, 0.02), "Signboard")
    return b


def carrier() -> art.Builder:
    b = art.Builder()
    parts.t_bar(b)
    return b


def station(drive: bool) -> art.Builder:
    b = art.Builder()
    parts.station(b, GAUGE, WHEEL_HEIGHT, drive, line=1 if drive else -1, house=(3.2, 3.8, 2.8), platform=3.0)
    return b


if __name__ == "__main__":
    art.run(__file__, {"TBarTower": tower(), "TBarCarrier": carrier(), "TBarValleyStation": station(True), "TBarTopStation": station(False)})
