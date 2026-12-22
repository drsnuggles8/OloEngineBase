"""KESTREL station clock: the round wall clock of a mountain station, the same with two faces on an arm, and loose hands.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_station_clock.py

The clocks show 12.40, as the photograph does. For a clock that runs, use the case without hands and turn the two hands.
See README.md beside this file for the hubs.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

RADIUS = 0.36  # the dial
BLACK, FACE = "TrimSlope:black", "TrimSigns:clock"
HUB = 0.135  # how far the dial stands from the wall


def dial(b: art.Builder, front: float):
    """A drum's face at z = `front`: dial, black rim, a pane's bevel."""
    slope.disc(b, (0, 0, front), RADIUS, FACE, back=None, segments=40, dome=0.0)
    b.lathe((0, 0, front), (0, 0, 1), [(RADIUS + 0.034, -0.050), (RADIUS + 0.036, 0.018), (RADIUS + 0.026, 0.036), (RADIUS + 0.004, 0.036), (RADIUS - 0.004, 0.004)], BLACK, segments=40)


def hand(b: art.Builder, long: float, tail: float, wide: float, z: float, turn: float):
    """A plain bar that tapers a little, turned clockwise by `turn` degrees from twelve."""
    a = math.radians(turn)
    spin = lambda x, y: (x * math.cos(a) + y * math.sin(a), -x * math.sin(a) + y * math.cos(a), z)  # noqa: E731
    b.plate([spin(*p) for p in ((-wide / 2, -tail), (wide / 2, -tail), (wide * 0.36, long), (-wide * 0.36, long))], (0, 0, 1), 0.004, BLACK)


def hands(b: art.Builder, front: float, hour: float, minute: float):
    hand(b, 0.205, 0.060, 0.036, front + 0.010, (hour % 12 + minute / 60) * 30)
    hand(b, 0.310, 0.075, 0.026, front + 0.017, minute * 6)
    b.lathe((0, 0, front), (0, 0, 1), [(0.020, 0.004), (0.020, 0.024), (0.014, 0.028), (0.0, 0.029)], BLACK, segments=14)


def on_wall(with_hands: bool = True) -> art.Builder:
    """For a wall whose face is z = 0; the pivot is on that face behind the hub."""
    b = art.Builder(finish=True)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, 0.0), (RADIUS - 0.030, 0.0), (RADIUS - 0.012, 0.004), (RADIUS + 0.034, 0.055), (RADIUS + 0.034, HUB - 0.040)], BLACK, segments=40)
    dial(b, HUB)
    if with_hands:
        hands(b, HUB, 12, 40)
    b.pipe([(0.06, -RADIUS - 0.022, 0.060), (0.06, -RADIUS - 0.10, 0.012), (0.06, -RADIUS - 0.32, 0.009)], 0.006, BLACK, sides=5, bend=0.03, steps=2)
    return b


def on_arm(snow: float = 0.0) -> art.Builder:
    """Two faces back to back, square to the wall at x = 0, on an iron arm; the clock's middle is 0.62 m out."""
    b = art.Builder(finish=True)
    out = 0.62
    b.box((0.007, 0.0, 0.0), (0.014, 0.50, 0.12), slope.IRON, bevel=0.003)
    for y in (-0.19, 0.19):
        lift.bolt(b, (0.014, y, 0), (1, 0, 0), 0.015, slope.IRON)
    for y in (-0.12, 0.12):
        b.tube((0.010, y, 0), (out - RADIUS - 0.015, y, 0), 0.0165, slope.IRON, sides=9)
    b.torus((0.115, 0.0, 0.0), (0, 0, 1), 0.098, 0.0075, slope.IRON, segments=20, sides=6)
    with b.push((out, 0, 0)):
        b.lathe((0, 0, 0), (0, 0, 1), [(RADIUS + 0.034, -0.055), (RADIUS + 0.042, -0.040), (RADIUS + 0.042, 0.040), (RADIUS + 0.034, 0.055)], BLACK, segments=40)
        dial(b, 0.095)
        hands(b, 0.095, 12, 40)
    with b.push((out, 0, 0), 180):
        dial(b, 0.095)
        hands(b, 0.095, 12, 40)
    if snow:
        r = RADIUS + 0.040
        rows = 12
        for side in (1, -1):
            def cap(u: float, v: float, side=side):
                g = math.radians(-46 + 92 * v)
                thick = snow * 0.20 * math.cos(math.radians(92 * v - 46) * 1.9) ** 0.7 if 0.02 < v < 0.98 else 0.0
                a = math.pi / 2 * u
                rr = r + max(0.0, thick) * math.cos(a)
                return (out + math.sin(g) * rr, math.cos(g) * rr, side * 0.108 * math.sin(a))

            b.sheet(cap, 4, rows, "SnowSettled", facing=(0, 1, side * 0.5), uv=lambda u, v: (v * 0.30, u * 0.10))
    return b


def loose(long: float, tail: float, wide: float) -> art.Builder:
    """A hand on its own, pointing at twelve, its hub at the pivot, lying in the plane z = 0."""
    b = art.Builder(finish=True)
    hand(b, long, tail, wide, 0.0, 0.0)
    return b


if __name__ == "__main__":
    art.run(__file__, {"StationClock": on_wall(), "StationClockArm": on_arm(), "StationClockArmSnow": on_arm(0.34), "StationClockCase": on_wall(False), "ClockHourHand": loose(0.205, 0.060, 0.036), "ClockMinuteHand": loose(0.310, 0.075, 0.026)})
