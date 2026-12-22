"""KESTREL lamp posts: an enamelled shade on a larch pole, and the steel post with an opal glass of the 1960s, bare and snowed.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_lamp_post.py

See README.md beside this file for where the light is.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import SNOW  # noqa: E402

DEEP = lift.TOWER_FOUNDATION
PORCELAIN = "TrimLift:white"


def wooden(snow: float = 0.0) -> art.Builder:
    """A larch pole, an iron arm that swings out over the path, an enamelled shade with its bulb, two insulators for the wires."""
    b = art.Builder(finish=True)
    top = 5.05
    b.tube((0, -DEEP, 0), (0, 2.4, 0), 0.105, slope.POLE, sides=11, radius_b=0.092, caps=False)
    b.tube((0, 2.4, 0), (0.015, top, 0), 0.092, slope.POLE, sides=11, radius_b=0.070, caps=False)
    b.lathe((0.015, top - 0.005, 0), (0, 1, 0), [(0.080, -0.03), (0.090, 0.0), (0.090, 0.010), (0.0, 0.060)], slope.ZINC, segments=12)
    y = 4.45
    b.pipe([(0.02, y - 0.35, 0.085), (0.02, y - 0.10, 0.10), (0.02, y + 0.20, 0.40), (0.02, y + 0.22, 0.95), (0.02, y + 0.06, 1.12), (0.02, y - 0.04, 1.12)], 0.0165, slope.IRON, sides=8, bend=0.24, steps=7)
    b.pipe([(0.02, y - 0.42, 0.090), (0.02, y - 0.06, 0.42), (0.02, y + 0.20, 0.62)], 0.0095, slope.IRON, sides=6, bend=0.10, steps=2)
    for dy in (-0.40, -0.12):
        b.lathe((0.012, y + dy, 0), (0, 1, 0), [(0.080, -0.022), (0.0885, -0.022), (0.0885, 0.022), (0.080, 0.022)], slope.IRON, segments=12)
    # The shade: green outside, white inside, a porcelain neck.
    at = (0.02, y - 0.05, 1.12)
    b.lathe(at, (0, -1, 0), [(0.0, -0.050), (0.030, -0.045), (0.036, 0.010), (0.060, 0.030), (0.150, 0.085), (0.205, 0.120), (0.212, 0.132)], lift.GREEN, segments=22)
    b.lathe(at, (0, -1, 0), [(0.210, 0.131), (0.146, 0.095), (0.056, 0.042), (0.0, 0.036)], PORCELAIN, segments=22)
    props.glazed(b, at, (0, -1, 0), [(0.020, 0.036), (0.022, 0.060), (0.040, 0.098), (0.043, 0.122), (0.030, 0.150), (0.0, 0.160)], segments=12)
    # Two wires' worth of insulators, the switch box within reach, and the cable between them.
    for side in (-1, 1):
        b.pipe([(side * 0.055, top - 0.38, 0), (side * 0.165, top - 0.38, 0), (side * 0.165, top - 0.29, 0)], 0.0095, slope.IRON, sides=6, bend=0.035, steps=2)
        props.insulator(b, side * 0.165, top - 0.32, 0, 0.115)
        slope.hang(b, (side * 0.165, top - 0.245, 0.030), (0.035, y + 0.02, 0.085), 0.07, 0.0055, "TrimLift:rubber", n=6, sides=5)
    b.box((0, 1.52, 0.112), (0.145, 0.205, 0.075), lift.GREY, bevel=0.010)
    b.box((0, 1.52, 0.153), (0.030, 0.055, 0.012), "TrimLift:black", bevel=0.003)
    b.tube((0.045, 1.62, 0.100), (0.045, y - 0.42, 0.088), 0.0075, "TrimLift:rubber", sides=6, caps=False)
    b.lathe((0.006, 1.02, 0), (0, 1, 0), [(0.0985, 0.0), (0.1025, 0.002), (0.1010, 0.095), (0.0970, 0.097)], slope.WHITE, segments=12)
    if snow:
        b.lathe(at, (0, 1, 0), [(0.203, -0.116), (0.207, -0.100), (0.198, -0.076), (0.172, -0.046), (0.136, -0.018), (0.095, 0.008), (0.055, 0.030), (0.020, 0.044), (0.0, 0.046)], SNOW, segments=20)
        slope.snow_ball(b, 0.015, top + 0.02, 0, 0.082, snow * 0.36, 1)
        slope.snow_mound(b, 0, 0, 0.62, 0.60, 0.28, 3.0, below=DEEP * 0.4)
    return b


def steel(snow: float = 0.0) -> art.Builder:
    """The post of the 1965 photograph: a slim tapered tube, an opal glass that widens upwards, a flat metal hat."""
    b = art.Builder(finish=True)
    top = 4.10
    b.tube((0, -DEEP, 0), (0, 0.75, 0), 0.062, lift.GREY, sides=14, radius_b=0.060, caps=False)
    b.lathe((0, 0.75, 0), (0, 1, 0), [(0.060, 0.0), (0.063, 0.010), (0.052, 0.050), (0.046, 0.070)], lift.GREY, segments=14)
    b.tube((0, 0.80, 0), (0, top, 0), 0.046, lift.GREY, sides=14, radius_b=0.033, caps=False)
    with b.push((0, 0, 0.0)):
        b.box((0, 0.46, 0.059), (0.060, 0.190, 0.012), lift.GREY, bevel=0.004)
        for yy in (0.385, 0.535):
            lift.bolt(b, (0, yy, 0.065), (0, 0, 1), 0.007, height=0.005)
    b.lathe((0, 0.0, 0), (0, 1, 0), [(0.062, 0.05), (0.105, 0.03), (0.110, 0.0), (0.110, -0.05)], lift.GREY, segments=16)
    b.lathe((0, top, 0), (0, 1, 0), [(0.033, -0.02), (0.058, 0.0), (0.066, 0.030), (0.060, 0.045)], lift.GREY, segments=18)
    props.glazed(b, (0, top, 0), (0, 1, 0), [(0.056, 0.045), (0.066, 0.060), (0.085, 0.210), (0.104, 0.360), (0.108, 0.385), (0.100, 0.400)], segments=20)
    for k in range(3):
        a = math.tau * k / 3
        c, q = math.cos(a), math.sin(a)
        b.tube((c * 0.064, top + 0.035, q * 0.064), (c * 0.116, top + 0.415, q * 0.116), 0.0045, lift.ZINC, sides=5)
    b.lathe((0, top + 0.41, 0), (0, 1, 0), [(0.0, -0.006), (0.215, -0.004), (0.226, 0.004), (0.215, 0.012), (0.060, 0.040), (0.018, 0.048), (0.016, 0.070), (0.0, 0.074)], lift.GREY, segments=24)
    if snow:
        b.lathe((0, top + 0.418, 0), (0, 1, 0), [(0.214, 0.0), (0.224, snow * 0.07), (0.220, snow * 0.15), (0.198, snow * 0.25), (0.155, snow * 0.33), (0.090, snow * 0.38), (0.0, snow * 0.40)], SNOW, segments=20)
        slope.snow_mound(b, 0, 0, 0.55, 0.52, 0.24, 5.0, below=DEEP * 0.4)
    return b


if __name__ == "__main__":
    art.run(__file__, {"LampPost": wooden(), "LampPostSnow": wooden(0.34), "LampPostSteel": steel(), "LampPostSteelSnow": steel(0.34)})
