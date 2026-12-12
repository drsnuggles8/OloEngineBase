"""KESTREL 1950s single chairlift: tower, chair, valley (drive) station and top (return) station.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_single_chair.py

Pilot asset of #1930's art pipeline; see README.md beside this file for the attachment points.
"""

import math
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
    """A fixed-grip single chair: grip at the pivot, hanger, slatted larch seat and back."""
    b = art.Builder()
    # Grip clamp on the rope (rope runs along Z through the origin).
    b.box((0, 0.0, 0), (0.12, 0.16, 0.42), "PaintedSteelGrey", bevel=0.015)
    b.tube((0, -0.06, 0), (0, -0.25, 0), 0.03, "PaintedSteelGrey", sides=8)
    # Hanger: one bent tube, offset sideways so the seat hangs beside the line of the rope.
    b.tube((0, -0.25, 0), (0, -1.70, 0), 0.026, "PaintedSteelCream", sides=10)
    b.tube((0, -1.70, 0), (0, -1.88, 0.18), 0.026, "PaintedSteelCream", sides=10)
    b.tube((0, -1.88, 0.18), (0, -1.90, 0.62), 0.026, "PaintedSteelCream", sides=10)
    # Seat frame and larch slats.
    seat_y = -1.92
    for x in (-0.27, 0.27):
        b.tube((x, seat_y, 0.15), (x, seat_y, 0.62), 0.018, "PaintedSteelCream", sides=8)
        b.tube((x, seat_y, 0.62), (x, seat_y + 0.55, 0.70), 0.018, "PaintedSteelCream", sides=8)
        b.tube((x, seat_y + 0.25, 0.25), (x, seat_y + 0.25, 0.55), 0.014, "PaintedSteelCream", sides=6)  # armrest
    b.tube((-0.29, seat_y, 0.62), (0.29, seat_y, 0.62), 0.018, "PaintedSteelCream", sides=8)
    for k in range(5):
        z = 0.18 + k * 0.09
        b.box((0, seat_y + 0.03, z), (0.58, 0.025, 0.075), "LarchBoardsDark", bevel=0.006)
    for k in range(3):
        t = 0.18 + k * 0.15
        b.box((0, seat_y + 0.08 + t * 0.95, 0.63 + t * 0.14), (0.58, 0.075, 0.025), "LarchBoardsDark", bevel=0.006)
    # Footrest bar.
    b.tube((0, -1.75, 0.18), (0, -2.35, 0.35), 0.014, "PaintedSteelCream", sides=6)
    b.tube((-0.2, -2.35, 0.35), (0.2, -2.35, 0.35), 0.014, "PaintedSteelCream", sides=6)
    return b


def station(drive: bool) -> art.Builder:
    """Valley station (drive house beside the bullwheel) or top station (return wheel, tension)."""
    b = art.Builder()
    # Concrete-and-stone base, boarding platform of larch planks on the line side.
    b.box((0, 0.3, 0), (GAUGE + 2.8, 0.6, 3.6), "Fieldstone", bevel=0.04)
    b.box((0, 0.62, 2.6 if drive else -2.6), (GAUGE + 2.0, 0.08, 2.4), "LarchBoardsDark", bevel=0.01)
    # Steel portal carrying the wheel.
    for x in (-1.2, 1.2):
        for z in (-1.1, 1.1):
            b.beam((x, 0.6, z), (x * 0.5, WHEEL_HEIGHT + 0.5, z * 0.3), 0.16, 0.16, "PaintedSteelGreen", bevel=0.008)
    b.box((0, WHEEL_HEIGHT + 0.55, 0), (1.6, 0.25, 0.9), "PaintedSteelGreen", bevel=0.01)
    parts.bullwheel(b, WHEEL_HEIGHT, WHEEL_RADIUS)
    # Guard rails around the boarding area.
    side = 1 if drive else -1
    for x in (-(GAUGE / 2 + 0.9), GAUGE / 2 + 0.9):
        b.tube((x, 0.66, side * 1.5), (x, 1.7, side * 1.5), 0.03, "PaintedSteelGreen", sides=8)
        b.tube((x, 0.66, side * 3.7), (x, 1.7, side * 3.7), 0.03, "PaintedSteelGreen", sides=8)
        b.tube((x, 1.7, side * 1.5), (x, 1.7, side * 3.7), 0.03, "PaintedSteelGreen", sides=8)
    if drive:
        # The drive house: motor and attendant's room in a small larch-and-stone gable house.
        with b.push((-(GAUGE / 2 + 3.2), 0, -0.6)):
            parts.gable_house(b, 3.6, 4.4, 3.0, 38, overhang=0.45, windows=1)
            # Gearbox shaft running to the wheel.
            b.tube((1.7, WHEEL_HEIGHT - 1.4, 0.6), (GAUGE / 2 + 3.2 - 0.2, WHEEL_HEIGHT - 1.4, 0.6), 0.12, "PaintedSteelGrey", sides=12)
    else:
        # Tension: the wheel's carriage is pulled downhill by a concrete counterweight in a frame.
        with b.push((0, 0, -3.2)):
            for x in (-0.6, 0.6):
                b.beam((x, 0, -0.5), (x, 5.6, -0.5), 0.16, 0.16, "PaintedSteelGreen", bevel=0.008)
                b.beam((x, 0, 0.5), (x, 5.6, 0.5), 0.16, 0.16, "PaintedSteelGreen", bevel=0.008)
            b.box((0, 5.7, 0), (1.5, 0.2, 1.3), "PaintedSteelGreen", bevel=0.01)
            b.box((0, 2.4, 0), (1.0, 1.6, 0.8), "LimePlaster", bevel=0.04)
            b.tube((0, 5.6, 0.0), (0, 3.2, 0.0), 0.018, "WireRope", sides=6)
            b.tube((0, 5.8, 0), (0, WHEEL_HEIGHT, 2.9), 0.018, "WireRope", sides=6)
        # Attendant's shelter.
        with b.push((GAUGE / 2 + 2.6, 0, 0.6), yaw=90):
            parts.gable_house(b, 2.6, 3.0, 2.6, 40, overhang=0.35, windows=1)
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
