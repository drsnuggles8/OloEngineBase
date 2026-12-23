"""KESTREL 1950s double chairlift: lattice tower, two-seat chair, valley and top stations.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_double_chair.py

See README.md beside this file for the attachment points.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_lift_parts as parts  # noqa: E402

GAUGE = 4.2  # rope centre to rope centre, metres
ROPE = 10.91  # rope contact on a tower
PIN = 10.32  # the crossarm and the main pins of its sheave trains
HALF = 0.36  # the mast's half width at the head
FOOT = 0.98  # and at the footings
WHEEL_HEIGHT = 3.6


def half_width(y: float) -> float:
    """The mast's half width at height y."""
    return FOOT + (HALF - FOOT) * (y - 0.20) / (PIN - 0.22)


def tower() -> art.Builder:
    """A tapering lattice mast with a sheave train of six under each rope."""
    b = art.Builder(finish=True)
    for sx in (-1, 1):
        for sz in (-1, 1):
            lift.footing(b, sx * FOOT, sz * FOOT, 0.56, 0.20)
    lift.tapered_mast(b, FOOT, HALF, 0.20, PIN - 0.02, panels=9)
    lift.tower_head(b, HALF, GAUGE, ROPE, PIN, lift.six_sheave_train, depth=0.22, drop=1.25, shoulder=0.66, line_x=1.05)
    # The mast narrows, so its ladder leans in with it.
    with b.push_axes((0, 0, -FOOT - 0.10), (1, 0, 0), (0, PIN, FOOT - HALF)):
        lift.ladder(b, 0.0, -0.03, 0.35, PIN + 0.05)
    lift.tower_plates(b, 2.75, -half_width(2.75) - 0.19)
    return b


def carrier() -> art.Builder:
    b = art.Builder(finish=True)
    lift.double_chair(b)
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
