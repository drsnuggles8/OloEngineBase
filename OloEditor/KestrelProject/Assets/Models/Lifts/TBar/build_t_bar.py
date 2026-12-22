"""KESTREL 1950s T-bar: tubular tower, T-bar carrier, valley (drive) and top (return) stations.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_t_bar.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

GAUGE = 3.0  # rope to rope: the uphill and the returning line
ROPE = 7.41  # rope contact on a tower
PIN = 7.05  # the crossarm and the pins of its sheave trains
STRUTS = 0.80  # how far below the arm its struts start
WHEEL_HEIGHT = 2.8


def tower() -> art.Builder:
    """A tapered tube mast on one footing, with a two-sheave train under each rope."""
    b = art.Builder(finish=True)
    lift.footing(b, 0, 0, 1.05, 0.22)
    lift.tube_mast(b, 0.22, PIN + 0.10, 0.165, 0.115)
    lift.tower_head(b, 0.115, GAUGE, ROPE, PIN, lift.two_sheave_train, depth=0.16, drop=STRUTS, shoulder=0.72, line_x=0.62)
    for y, wide, high in ((PIN, 0.40, 0.26), (PIN - STRUTS, 0.38, 0.17)):  # the plates that clamp the arm and its struts to the mast
        for sz in (-1, 1):
            b.box((0, y, sz * 0.133), (wide, high, 0.014), lift.GREEN, bevel=0.003)
            for x in (-wide / 2 + 0.05, wide / 2 - 0.05):
                for up in (-high / 2 + 0.04, high / 2 - 0.04):
                    lift.bolt(b, (x, y + up, sz * 0.140), (0, 0, sz), 0.014)
    lift.ladder(b, 0.0, -0.30, 0.35, PIN + 0.02)
    lift.tower_plates(b, 2.15, -0.34)
    return b


def carrier() -> art.Builder:
    b = art.Builder(finish=True)
    lift.t_bar(b)
    return b


def station(drive: bool) -> art.Builder:
    b = art.Builder()
    parts.station(b, GAUGE, WHEEL_HEIGHT, drive, line=1 if drive else -1, house=(3.2, 3.8, 2.8), platform=3.0)
    return b


if __name__ == "__main__":
    art.run(__file__, {"TBarTower": tower(), "TBarCarrier": carrier(), "TBarValleyStation": station(True), "TBarTopStation": station(False)})
