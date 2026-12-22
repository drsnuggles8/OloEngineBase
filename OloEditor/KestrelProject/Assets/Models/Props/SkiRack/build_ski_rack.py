"""KESTREL 1950s ski rack: wooden skis with cable bindings and bamboo poles on a timber rack.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ski_rack.py

The prop of the three reference assets that set the quality bar (#2147,
OloEditor/KestrelProject/docs/content/asset-quality-standard.md). See README.md beside this file.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_ski_kit as skis  # noqa: E402

LENGTH = 2.60  # the rack along x
RAIL_Y, RAIL_Z = 1.16, -0.02
OLD, GREY = "TrimSki:timber0", "TrimSki:timber1"


def rack(b: art.Builder, rng: random.Random) -> None:
    """Two trestles pegged together, a round top rail with turned pegs, and a slotted foot board."""
    for side in (-1, 1):
        x = side * (LENGTH / 2 - 0.16)
        for z, foot in ((1, 0.44), (-1, -0.42)):
            b.beam((x + side * 0.05 * z, -0.10, foot), (x, RAIL_Y + 0.10, RAIL_Z + z * 0.035), 0.078, 0.062, OLD if z > 0 else GREY, up=(1, 0, 0), bevel=0.007)
            b.box((x + side * 0.05 * z, -0.25, foot), (0.062, 0.38, 0.070), OLD if z > 0 else GREY)  # driven in: the snow is not level
        b.beam((x - side * 0.045, 0.40, 0.33), (x - side * 0.045, 0.40, -0.32), 0.085, 0.032, GREY, bevel=0.005)
        for z in (0.285, -0.275):
            b.tube((x - side * 0.075, 0.40, z), (x + side * 0.055, 0.40, z), 0.011, "TrimSki:hickory", sides=7)
    # The rail is a barked larch pole, thicker at one end, a little bent.
    b.pipe([(-LENGTH / 2, RAIL_Y + 0.004, RAIL_Z), (-0.45, RAIL_Y + 0.014, RAIL_Z + 0.006), (0.55, RAIL_Y - 0.002, RAIL_Z - 0.004), (LENGTH / 2, RAIL_Y + 0.006, RAIL_Z)], 0.043, GREY, sides=11, bend=0.5, steps=2)
    for k in range(11):
        x = -1.05 + 0.21 * k
        b.lathe((x, RAIL_Y + 0.012, RAIL_Z + 0.030), (0, 0.34, 1), [(0.0125, 0.0), (0.0125, 0.105), (0.017, 0.118), (0.014, 0.135), (0.0, 0.140)], "TrimSki:hickory", segments=8)
    b.box((0, 0.055, 0.40), (LENGTH - 0.10, 0.034, 0.20), GREY, bevel=0.006)
    b.box((0, 0.085, 0.52), (LENGTH - 0.10, 0.10, 0.030), OLD, bevel=0.006)
    b.box((0, 0.085, 0.285), (LENGTH - 0.10, 0.10, 0.026), OLD, bevel=0.006)


def lean(b: art.Builder, x: float, roll: float, foot_z: float, foot_y: float, reach: float):
    """The frame of something leaning back on the rail: +Y up its length, +Z towards the viewer."""
    dy, dz = RAIL_Y - foot_y, (RAIL_Z + 0.043 + reach) - foot_z
    up = (math.sin(roll) * math.hypot(dy, dz), dy, dz)
    return b.push_axes((x, foot_y, foot_z), (math.cos(roll), -math.sin(roll) * dy / math.hypot(dy, dz), 0), up)


def ski_rack() -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1952)
    rack(b, rng)
    foot = 0.074
    pairs = [(-0.945, 2.05, "hickory", 0.014, 0.000), (-0.525, 2.10, "redLacquer", -0.012, 0.004), (0.105, 1.95, "honey", 0.020, 0.0), (0.525, 2.05, "blueLacquer", -0.016, 0.003), (0.945, 2.10, "blackLacquer", 0.010, 0.0)]
    for x, length, lacquer, roll, slack in pairs:
        for side in (-1, 1):
            tilt = roll + side * rng.uniform(0.002, 0.012)
            with lean(b, x + side * 0.0475 - tilt * 0.55, tilt, 0.425 + rng.uniform(-0.03, 0.03), foot, 0.012):
                skis.ski(b, length, lacquer, line=lacquer != "hickory", cable_open=slack + rng.uniform(0.0, 0.004))
    for x, length, roll, side, dark in ((-0.735, 1.30, 0.030, 1, False), (-0.700, 1.30, -0.045, -1, False), (-0.300, 1.34, 0.050, 1, False), (-0.215, 1.34, -0.020, -1, False),
                                        (0.315, 1.25, 0.040, 1, True), (0.345, 1.25, -0.035, -1, True), (0.735, 1.32, 0.030, -1, False), (0.760, 1.32, -0.050, 1, False)):
        with lean(b, x - roll * 0.6, roll, 0.40 + rng.uniform(-0.02, 0.05), foot, 0.016):
            skis.pole(b, length, side, dark)
    return b


if __name__ == "__main__":
    art.run(__file__, {"SkiRack": ski_rack()})
