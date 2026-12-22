"""KESTREL telephone poles: a larch pole with two crossarms, the same with a strut for a bend in the line, and one span of wire.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_telephone_pole.py

The wires run along Z. See README.md beside this file for the insulators' places and how to hang a span between two poles.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP, TOP = lift.TOWER_FOUNDATION, 7.20
ARMS = (6.92, 6.46)
SPAN, SAG = 40.0, 0.62
IRON, ZINC, POLE = slope.IRON, slope.ZINC, slope.POLE


def wires():
    """(x, y) of every wire's neck: four on each arm, the outer pair on hooks that dip below the arm's end."""
    out = []
    for y in ARMS:
        out += [(side * 0.585, y + 0.052) for side in (-1, 1)] + [(side * 0.330, y + 0.158) for side in (-1, 1)]
    return out


def pole(strut: bool = False, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    b.tube((0, -DEEP, 0), (0.01, 3.2, 0), 0.128, POLE, sides=11, radius_b=0.110, caps=False)
    b.tube((0.01, 3.2, 0), (0, TOP, 0), 0.110, POLE, sides=11, radius_b=0.084, caps=False)
    b.lathe((0, TOP - 0.004, 0), (0, 1, 0), [(0.086, -0.03), (0.098, 0.0), (0.098, 0.010), (0.0, 0.055)], ZINC, segments=12)
    for y in ARMS:
        # A rolled angle bolted through the pole, held by a strap round its back.
        b.beam((-0.50, y, 0.096), (0.50, y, 0.096), 0.060, 0.030, IRON, up=(0, 1, 0), bevel=0.004)
        b.lathe((0.0, y, 0), (0, 1, 0), [(0.088, -0.020), (0.0955, -0.020), (0.0955, 0.020), (0.088, 0.020)], IRON, segments=11)
        for side in (-1, 1):
            b.tube((side * 0.070, y, 0.075), (side * 0.070, y, 0.125), 0.009, ZINC, sides=6)
            b.pipe([(side * 0.485, y, 0.096), (side * 0.500, y - 0.075, 0.096), (side * 0.585, y - 0.075, 0.096), (side * 0.585, y - 0.015, 0.096)], 0.0105, IRON, sides=6, bend=0.036, steps=3)
            props.insulator(b, side * 0.585, y - 0.040, 0.096)
            b.tube((side * 0.330, y + 0.02, 0.096), (side * 0.330, y + 0.085, 0.096), 0.0095, IRON, sides=6)
            props.insulator(b, side * 0.330, y + 0.064, 0.096)
    # Two number plates, the wire ring that keeps the pole from splitting, and climbing irons for the lineman near the top.
    b.box((0.006, 1.92, 0.117), (0.080, 0.060, 0.004), ZINC)
    b.lathe((0.004, 2.12, 0), (0, 0, 1), [(0.0, 0.1165), (0.030, 0.1165), (0.029, 0.1195), (0.0, 0.1205)], ZINC, segments=12)
    slope.tied(b, 0.0, 6.12, 0, 0.090, 0.0035, IRON, turns=3)
    for k in range(6):
        side = (-1) ** k
        y = 4.55 + 0.27 * k
        b.pipe([(side * 0.075, y, 0), (side * 0.235, y, 0), (side * 0.235, y + 0.035, 0)], 0.0085, IRON, sides=5, bend=0.016, steps=1)
    if strut:  # where the line turns, the wires pull towards +X and the strut stands on that side
        b.tube((2.32 * (1 + DEEP / 6.0), -DEEP, 0), (0.075, 6.02, 0), 0.118, POLE, sides=10, radius_b=0.090, caps=False)
        b.beam((0.05, 6.115, 0.0), (0.155, 5.85, 0.0), 0.20, 0.012, IRON, up=(0, 0, 1))
        b.tube((0.12, 5.94, -0.125), (0.12, 5.94, 0.125), 0.011, ZINC, sides=6)
        b.beam((-0.02, 1.05, 0.125), (2.32 * (1 - 1.05 / 6.02) + 0.10, 1.05, 0.120), 0.11, 0.035, slope.PLANKS[0], up=(0, 1, 0), bevel=0.005)
    if snow:
        slope.snow_ball(b, 0, TOP + 0.015, 0, 0.090, snow * 0.40, 1)
        for y in ARMS:
            for side in (-1, 1):
                slope.snow_line(b, (side * 0.10, y + 0.030, 0.096), (side * 0.49, y + 0.030, 0.096), 0.030, snow * 0.13, y + side)
                for x, base in ((0.585, y - 0.040), (0.330, y + 0.064)):
                    b.lathe((side * x, base + 0.130, 0.096), (0, 1, 0), [(0.026, 0.0), (0.031, 0.014), (0.022, 0.034), (0.0, 0.042)], "SnowSettled", segments=7)
        slope.snow_mound(b, 0, 0, 0.66, 0.62, 0.30, 3.0, below=DEEP * 0.4)
        if strut:
            slope.snow_mound(b, 2.32, 0, 0.60, 0.58, 0.26, 6.0, below=DEEP * 0.4)
    return b


def span() -> art.Builder:
    """The wires from one pole to the next, 40 m on: the pivot is at the upper arm's height, in the plane of the
    first pole's insulators, which is 0.096 m in front of the pole's middle."""
    b = art.Builder(finish=True)
    for k, (x, y) in enumerate(wires()):
        drop = SAG * (1 + 0.035 * ((k * 5) % 3 - 1))
        a, c = (x, y - ARMS[0], 0.0), (x, y - ARMS[0], SPAN)
        slope.hang(b, a, c, drop, 0.0032, IRON, n=18, sides=3)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {"TelephonePole": pole(), "TelephonePoleSnow": pole(snow=0.34), "TelephonePoleStrut": pole(strut=True), "TelephonePoleStrutSnow": pole(strut=True, snow=0.34), "TelephoneWires": span()},
    )
