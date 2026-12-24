"""KESTREL loudspeakers: two horns on a larch pole for the slope, and one on a bracket for a station's wall.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_loudspeaker.py

See README.md beside this file for where the sound comes from.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP = lift.TOWER_FOUNDATION


def on_pole(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    top = 4.75
    b.tube((0, -DEEP, 0), (0, 2.2, 0), 0.098, slope.POLE, sides=11, radius_b=0.086, caps=False)
    b.tube((0, 2.2, 0), (0, top, 0), 0.086, slope.POLE, sides=11, radius_b=0.070, caps=False)
    b.lathe((0, top - 0.004, 0), (0, 1, 0), [(0.074, -0.03), (0.086, 0.0), (0.086, 0.010), (0.0, 0.050)], slope.ZINC, segments=12)
    arm = 4.18
    b.beam((-0.40, arm, 0.092), (0.40, arm, 0.092), 0.050, 0.030, slope.IRON, up=(0, 1, 0), bevel=0.004)
    b.lathe((0, arm, 0), (0, 1, 0), [(0.072, -0.020), (0.0795, -0.020), (0.0795, 0.020), (0.072, 0.020)], slope.IRON, segments=11)
    for side in (-1, 1):
        # Each horn stands on the arm's end by its bracket: up the slope and down it.
        yaw = 52.0 * side
        at = (side * 0.514, arm + 0.155, 0.212)
        props.horn(b, at, yaw, 9.0)
        foot = props.horn_foot(at, yaw, 9.0)
        b.tube((foot[0], arm + 0.02, foot[2]), (foot[0], foot[1] + 0.012, foot[2]), 0.013, slope.ZINC, sides=8)
        b.beam((side * 0.30, arm, 0.092), (foot[0] + side * 0.02, arm, foot[2]), 0.045, 0.028, slope.IRON, up=(0, 1, 0), bevel=0.004)
        slope.hang(b, (side * 0.30, arm + 0.10, 0.06), (side * 0.05, arm - 0.20, 0.080), 0.08, 0.005, slope.IRON, n=6, sides=5)
    b.box((0, 3.62, 0.110), (0.135, 0.185, 0.085), "TrimLift:grey", bevel=0.010)  # the transformer
    b.box((0, 3.725, 0.115), (0.165, 0.010, 0.115), slope.ZINC, bevel=0.002)
    b.tube((0.0, 3.72, 0.095), (0.0, arm - 0.03, 0.090), 0.0065, slope.IRON, sides=5, caps=False)
    b.pipe([(0.03, 3.53, 0.100), (0.03, 2.2, 0.092), (0.03, 0.05, 0.104)], 0.0065, slope.IRON, sides=5, caps=False)
    for y in (0.9, 1.7, 2.5, 3.2):
        b.box((0.03, y, 0.098), (0.045, 0.012, 0.012), slope.IRON)
    if snow:
        slope.snow_ball(b, 0, top + 0.015, 0, 0.080, snow * 0.38, 1)
        for side in (-1, 1):
            f = (side * 0.788, 0.0, 0.616)
            at = (side * 0.514, arm + 0.155, 0.212)
            slope.snow_line(b, (at[0] - f[0] * 0.02, at[1] + 0.105, at[2] - f[2] * 0.02), (at[0] + f[0] * 0.105, at[1] + 0.200, at[2] + f[2] * 0.105), 0.17, snow * 0.20, side + 2.0)
            slope.snow_line(b, (at[0] - f[0] * 0.245, at[1] + 0.088, at[2] - f[2] * 0.245), (at[0] - f[0] * 0.155, at[1] + 0.075, at[2] - f[2] * 0.155), 0.070, snow * 0.14, side + 4.0)
        slope.snow_mound(b, 0, 0, 0.60, 0.57, 0.27, 3.0, below=DEEP * 0.4)
    return b


def on_wall() -> art.Builder:
    """For a wall whose face is z = 0; the pivot is on that face, behind the bracket's plate."""
    b = art.Builder(finish=True)
    b.box((0, 0.0, 0.006), (0.11, 0.22, 0.012), lift.ZINC, bevel=0.003)
    for y in (-0.080, 0.080):
        lift.bolt(b, (0, y, 0.012), (0, 0, 1), 0.013)
    at = (0, 0.150, 0.420)
    foot = props.horn_foot(at, 0.0, 14.0)
    b.pipe([(0, 0.0, 0.010), (0, 0.0, foot[2]), (0, foot[1] + 0.010, foot[2])], 0.0135, lift.ZINC, sides=8, bend=0.035, steps=3)
    b.beam((0, -0.085, 0.012), (0, -0.008, 0.120), 0.028, 0.006, lift.ZINC, up=(1, 0, 0))
    props.horn(b, at, 0.0, 14.0)
    b.pipe([(0.0, 0.200, 0.180), (0.05, 0.09, 0.10), (0.05, -0.02, 0.02), (0.05, -0.20, 0.012)], 0.0055, "TrimLift:rubber", sides=5, bend=0.05, steps=2)
    return b


if __name__ == "__main__":
    art.run(__file__, {"LoudspeakerPole": on_pole(), "LoudspeakerPoleSnow": on_pole(0.34), "LoudspeakerWall": on_wall()})
