"""KESTREL flagpole: a white-painted larch pole with a turned ball, a halyard on its cleat, and the resort's own flag.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_flagpole.py

The flag flying, the flag hanging in still air, and the bare pole. See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP, TOP = lift.TOWER_FOUNDATION, 7.60
FLAG = "TrimSlope:flagResort"
WIDE, HIGH = 1.85, 1.50


def pole(b: art.Builder):
    b.tube((0, 0.55, 0), (0, 4.0, 0), 0.072, slope.WHITE, sides=12, radius_b=0.060, caps=False)
    b.tube((0, 4.0, 0), (0, TOP, 0), 0.060, slope.WHITE, sides=12, radius_b=0.042, caps=False)
    # It stands between two larch posts and can be let down over the upper bolt to have its rope changed.
    b.tube((0, 0.12, 0), (0, 0.55, 0), 0.074, slope.WHITE, sides=12, radius_b=0.072)
    for side in (-1, 1):
        b.plate([(side * 0.128 - 0.050, -DEEP, -0.075), (side * 0.128 - 0.050, -DEEP, 0.075), (side * 0.128 - 0.050, 1.12, 0.075), (side * 0.128 - 0.050, 1.17, 0.0), (side * 0.128 - 0.050, 1.12, -0.075)], (1, 0, 0), 0.100, slope.LARCH, bevel=0.008)
    for y in (0.30, 0.98):
        b.tube((-0.20, y, 0), (0.20, y, 0), 0.0115, slope.IRON, sides=7)
        for side in (-1, 1):
            lift.bolt(b, (side * 0.178, y, 0), (side, 0, 0), 0.020, slope.IRON, 0.014)
    # The truck with its sheave, and the ball.
    b.lathe((0, TOP, 0), (0, 1, 0), [(0.042, -0.02), (0.060, 0.0), (0.060, 0.030), (0.022, 0.040), (0.022, 0.060), (0.050, 0.080), (0.072, 0.120), (0.072, 0.140), (0.050, 0.180), (0.0, 0.198)], slope.YELLOW, segments=14)
    b.lathe((0.072, TOP - 0.030, 0), (0, 0, 1), [(0.0, -0.010), (0.030, -0.010), (0.024, 0.0), (0.030, 0.010), (0.0, 0.010)], slope.IRON, segments=12)
    b.pipe([(0.065, 1.36, 0.012), (0.106, 1.36, 0.012)], 0.010, slope.IRON, sides=6)
    b.tube((0.106, 1.275, 0.012), (0.106, 1.445, 0.012), 0.0095, slope.IRON, sides=7)


def halyard(b: art.Builder, hoist: float | None):
    """The rope: up from the cleat over the sheave and down to the flag's hoist, then its tail back to the cleat."""
    for z in (-0.008, 0.026):
        b.tube((0.102, 1.40, z), (0.098, TOP - 0.03, z * 0.6), 0.0042, slope.ROPE, sides=5, caps=False)
    for k in range(4):
        b.pipe([(0.106 - 0.016, 1.285 + 0.004 * k, 0.012), (0.125 + 0.003 * k, 1.36, 0.030), (0.106 - 0.016, 1.435 - 0.004 * k, 0.012)], 0.0042, slope.ROPE, sides=5, bend=0.03, steps=2)
    slope.hang(b, (0.122, 1.33, 0.02), (0.118, 1.31, 0.05), 0.42, 0.0042, slope.ROPE, n=8, sides=5)
    if hoist:
        for y in (hoist - 0.03, hoist - HIGH + 0.03):
            b.torus((0.102, y, 0.006), (1, 0.2, 0), 0.013, 0.0035, slope.IRON, segments=10, sides=5)


def flying() -> art.Builder:
    b = art.Builder(finish=True)
    pole(b)
    halyard(b, TOP - 0.12)
    slope.flag(b, (0.112, TOP - 0.12, 0.006), WIDE, HIGH, FLAG, wave=0.155, sagging=0.10, seed=0.6, nu=18, nv=8)
    return b


def calm() -> art.Builder:
    """No wind: the cloth hangs from its upper corner in folds, narrower and longer than the flag is high."""
    b = art.Builder(finish=True)
    pole(b)
    hoist = TOP - 0.12
    halyard(b, hoist)
    u0, v0, u1, v1 = b._band_rect(FLAG)

    def point(u: float, v: float, off: float = 0.0):
        reach = 0.44 * u**0.80 * (0.42 + 0.58 * v)
        fall = 0.98 * u ** 1.25 * (1 - 0.30 * v)
        fold = (0.022 + 0.085 * v) * math.sin(15.0 * u + 0.6 * v) * u**0.5
        return (0.112 + reach, hoist - HIGH * v * (1 - 0.06 * u) - fall, 0.006 + fold + off)

    for side in (1, -1):
        b.sheet(lambda u, v, side=side: point(u, v, side * 0.0016), 30, 9, FLAG, facing=(0, 0, side), uv=lambda u, v: (u0 + (u1 - u0) * u, v1 - (v1 - v0) * v))
    return b


def bare() -> art.Builder:
    b = art.Builder(finish=True)
    pole(b)
    halyard(b, None)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Flagpole": flying(), "FlagpoleCalm": calm(), "FlagpoleBare": bare()})
