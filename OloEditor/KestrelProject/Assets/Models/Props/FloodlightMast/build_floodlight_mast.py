"""KESTREL floodlight mast for night skiing: two larch poles, a crossarm with three lamps, climbing irons and a switch box.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_floodlight_mast.py

See README.md beside this file for where the lamps are and where they point.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_lift_kit as lift  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP = lift.TOWER_FOUNDATION
FRAME, ROOF, STEEL = "TrimMachine:frame", "TrimMachine:roof", "TrimMachine:grouser"
POLE, IRON, ZINC = slope.POLE, slope.IRON, slope.ZINC


def flood(b: art.Builder, x: float, y: float, z: float, yaw: float, tilt: float, snow: float = 0.0):
    """A floodlight: a spun drum with cooling fins behind, a fluted face, in a yoke it can be turned in."""
    a, t = math.radians(yaw), math.radians(tilt)
    face = (math.sin(a) * math.cos(t), -math.sin(t), math.cos(a) * math.cos(t))
    r = 0.200
    b.push_axes((x, y, z), (math.cos(a), 0, -math.sin(a)), (math.sin(a) * math.sin(t), math.cos(t), math.cos(a) * math.sin(t)))
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -0.215), (0.062, -0.212), (0.066, -0.150), (0.105, -0.130), (r * 0.86, -0.040), (r, 0.052), (r * 1.06, 0.056), (r * 1.06, 0.082), (r * 0.95, 0.086)], [FRAME, FRAME, FRAME, ROOF, ROOF, FRAME, STEEL, STEEL], segments=24)
    for k in range(4):
        b.lathe((0, 0, -0.158 - 0.013 * k), (0, 0, 1), [(0.060, 0.0), (0.094, 0.0), (0.094, 0.004), (0.060, 0.004)], FRAME, segments=16)
    slope.disc(b, (0, 0, 0.078), r * 0.96, "TrimMachine:lamp", back=None, segments=24)
    for k in range(3):
        g = math.tau * (k + 0.25) / 3
        b.box((math.cos(g) * r * 1.06, math.sin(g) * r * 1.06, 0.069), (0.022, 0.022, 0.040), STEEL, bevel=0.003)
    for side in (-1, 1):
        b.lathe((side * r * 1.02, 0, 0.0), (side, 0, 0), [(0.0, 0.034), (0.020, 0.032), (0.022, 0.010), (0.022, 0.0)], IRON, segments=8)
    b.pop()
    # The yoke stands on the crossarm below the lamp.
    c, s = math.cos(a), -math.sin(a)
    w = r * 1.02 + 0.016
    b.pipe([(x - c * w, y + 0.03, z - s * w), (x - c * w, y - 0.235, z - s * w), (x + c * w, y - 0.235, z + s * w), (x + c * w, y + 0.03, z + s * w)], 0.0115, IRON, sides=7, bend=0.05, steps=2)
    b.tube((x, y - 0.31, z), (x, y - 0.22, z), 0.021, IRON, sides=8)
    if snow:
        slope.snow_line(b, (x - face[0] * 0.06, y + r * 0.80, z - face[2] * 0.06), (x + face[0] * 0.07, y + r * 0.99, z + face[2] * 0.07), 0.150, snow * 0.22, x)


def mast(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    top, spread, narrow = 9.10, 0.62, 0.34
    at = lambda y, side: side * (spread + (narrow - spread) * max(0.0, y) / top)  # noqa: E731
    for side in (-1, 1):
        x0, x1, x2 = side * spread * (1 + 0.45 * DEEP / top), at(4.4, side), at(top, side)
        b.tube((x0, -DEEP, 0), (x1, 4.4, 0), 0.135, POLE, sides=11, radius_b=0.112, caps=False)
        b.tube((x1, 4.4, 0), (x2, top, 0), 0.112, POLE, sides=11, radius_b=0.082, caps=False)
        b.lathe((x2, top - 0.005, 0), (0, 1, 0), [(0.092, -0.03), (0.102, 0.0), (0.102, 0.010), (0.0, 0.065)], ZINC, segments=12)
    # Rungs of flat iron let into both poles, and two cross braces.
    n = 23
    for k in range(n):
        y = 1.10 + 0.325 * k
        b.tube((at(y, -1), y, 0.0), (at(y, 1), y, 0.0), 0.0125, IRON, sides=5)
    for y0, y1 in ((0.55, 4.3), (4.6, 8.0)):
        for s in (-1, 1):
            b.beam((at(y0, s), y0, 0.115 * s), (at(y1, -s), y1, 0.095 * s), 0.095, 0.032, slope.PLANKS[1], up=(0, 0, 1), bevel=0.005)
    # The crossarm, a plank platform to stand on while changing a lamp, and its rail.
    arm = 8.72
    for s in (-1, 1):
        b.box((0, arm, s * 0.115), (2.50, 0.155, 0.055), slope.PLANKS[1], bevel=0.008)
        for side in (-1, 1):
            b.tube((at(arm, side), arm, -0.165), (at(arm, side), arm, 0.165), 0.010, ZINC, sides=6)
            b.beam((at(7.95, side), 7.95, s * 0.090), (side * 1.02, arm - 0.06, s * 0.100), 0.075, 0.034, slope.PLANKS[0], up=(0, 0, 1), bevel=0.005)
    for k in range(3):
        b.box((0, 7.72, -0.16 - 0.155 * k), (1.22, 0.034, 0.145), slope.PLANKS[k % 2], bevel=0.005)
    for side in (-1, 1):
        b.beam((side * 0.46, 7.670, 0.10), (side * 0.46, 7.670, -0.56), 0.080, 0.045, slope.PLANKS[0], up=(0, 1, 0), bevel=0.005)
        b.beam((side * 0.43, 7.05, -0.08), (side * 0.46, 7.64, -0.50), 0.060, 0.040, slope.PLANKS[0], up=(1, 0, 0), bevel=0.004)
        b.tube((side * 0.56, 7.70, -0.52), (side * 0.56, 8.62, -0.52), 0.014, IRON, sides=7)
    b.tube((-0.56, 8.60, -0.52), (0.56, 8.60, -0.52), 0.014, IRON, sides=7)
    lamps = ((-1.05, -32.0, 27.0), (0.0, 0.0, 34.0), (1.05, 32.0, 27.0))
    for x, yaw, tilt in lamps:
        b.box((x, arm + 0.086, 0), (0.17, 0.018, 0.30), IRON, bevel=0.003)
        flood(b, x, arm + 0.40, 0.0, yaw, tilt, snow)
    # The cable comes down the left pole to a box a man can reach.
    for (xa, *_), (xb, *_) in zip(lamps, lamps[1:]):
        slope.hang(b, (xa, arm + 0.10, -0.16), (xb, arm + 0.10, -0.16), 0.13, 0.0085, IRON, n=7, sides=5)
    b.pipe([(-0.30, arm + 0.02, -0.17), (-0.36, arm - 0.20, -0.11), (at(4.4, -1) - 0.01, 4.4, -0.122), (at(1.75, -1) - 0.01, 1.75, -0.138)], 0.0095, IRON, sides=6, bend=0.10, steps=2, caps=False)
    x = at(1.5, -1)
    b.box((x, 1.50, -0.205), (0.26, 0.36, 0.13), FRAME, bevel=0.012)
    b.box((x, 1.70, -0.215), (0.31, 0.014, 0.19), ZINC, bevel=0.003)
    b.box((x + 0.07, 1.48, -0.275), (0.022, 0.10, 0.022), STEEL, bevel=0.004)
    if snow:
        slope.snow_line(b, (-1.24, arm + 0.077, 0.115), (1.24, arm + 0.077, 0.115), 0.050, snow * 0.20, 2.0)
        slope.snow_pad(b, -0.60, 0.60, -0.545, -0.09, 7.737, snow * 0.42, 3.0, nx=12, nz=7)
        for side in (-1, 1):
            slope.snow_ball(b, at(top, side), top + 0.02, 0, 0.092, snow * 0.38, side + 2, segments=7)
            slope.snow_mound(b, side * spread, 0, 0.66, 0.62, 0.30, 4.0 + side, below=DEEP * 0.4, sides=14)
    return b


if __name__ == "__main__":
    art.run(__file__, {"FloodlightMast": mast(), "FloodlightMastSnow": mast(0.34)})
