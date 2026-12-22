"""KESTREL milk cans: the forty-litre can of light metal, and a farm's cans waiting on their stand, bare and snowed.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_milk_cans.py

See README.md beside this file.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_prop_kit as props  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

TIN = props.TIN


def can(b: art.Builder, mark: str | None = None, lid_turn: float = 0.0):
    """After the seven by the farmhouse wall: a straight body on a foot ring, a short shoulder, a wide neck, a flat domed lid."""
    b.lathe((0, 0, 0), (0, 1, 0), [(0.150, 0.010), (0.172, 0.0), (0.175, 0.006), (0.175, 0.052), (0.168, 0.058), (0.166, 0.062), (0.166, 0.455), (0.169, 0.460), (0.169, 0.472), (0.164, 0.478), (0.158, 0.505), (0.137, 0.535), (0.134, 0.548), (0.134, 0.640), (0.139, 0.646)], TIN, segments=26)
    if mark:  # a dairy knows its farms by a stroke of paint on the shoulder
        b.lathe((0, 0, 0), (0, 1, 0), [(0.1655, 0.480), (0.1595, 0.506), (0.1392, 0.534)], mark, segments=26)
    b.lathe((0, 0, 0), (0, 1, 0), [(0.139, 0.640), (0.151, 0.642), (0.153, 0.652), (0.147, 0.660), (0.080, 0.672), (0.0, 0.676)], TIN, segments=26)
    with b.push((0, 0, 0), lid_turn):
        b.pipe([(-0.062, 0.668, 0), (-0.058, 0.715, 0), (0.058, 0.715, 0), (0.062, 0.668, 0)], 0.0085, TIN, sides=7, bend=0.022, steps=3)
    for side in (-1, 1):
        b.pipe([(side * 0.160, 0.420, 0), (side * 0.205, 0.430, 0), (side * 0.205, 0.525, 0), (side * 0.146, 0.528, 0)], 0.0085, TIN, sides=7, bend=0.022, steps=3)
        b.box((side * 0.168, 0.420, 0), (0.010, 0.034, 0.040), TIN, bevel=0.003)


def single() -> art.Builder:
    b = art.Builder(finish=True)
    can(b, lid_turn=30)
    return b


def cap(b: art.Builder, x: float, y: float, z: float, depth: float):
    b.lathe((x, y, z), (0, 1, 0), [(0.150, 0.0), (0.160, depth * 0.25), (0.140, depth * 0.68), (0.075, depth * 0.95), (0.0, depth)], "SnowSettled", segments=14)


def stand(snow: float = 0.0) -> art.Builder:
    """The roadside stand, at the height of the dairy's cart, with four cans."""
    b = art.Builder(finish=True)
    rng = random.Random(1950)
    half, deck = 0.92, 0.62
    for x in (-0.76, 0.76):
        for z in (-0.24, 0.24):
            slope.round_post(b, x, z, deck - 0.09, 0.060, sides=9)
        b.box((x, deck - 0.075, 0), (0.085, 0.080, 0.66), kit.HEWN, bevel=0.008)
    for k in range(4):
        z = -0.27 + 0.18 * k
        b.box((rng.uniform(-0.015, 0.015), deck - 0.018, z), (2 * half, 0.034, 0.172), kit.GREY[k % 2], bevel=0.006)
        for x in (-0.76, 0.76):
            slope.nail(b, (x, deck, z), (0, 1, 0), 0.007)
    b.beam((-0.76, 0.20, 0.26), (0.76, 0.46, 0.26), 0.10, 0.026, kit.GREY[1], up=(0, 1, 0), bevel=0.004)
    b.beam((-half, deck + 0.055, -0.335), (half, deck + 0.055, -0.335), 0.10, 0.026, kit.GREY[0], up=(0, 1, 0), bevel=0.005)
    cans = ((-0.66, -0.06, 20, "TrimSlope:yellow"), (-0.25, 0.02, -35, "TrimSlope:yellow"), (0.17, -0.07, 70, None), (0.62, 0.03, 5, "TrimSlope:red"))
    for x, z, yaw, mark in cans:
        with b.push((x, deck, z), yaw):
            can(b, mark, lid_turn=yaw * 1.7)
    if snow:
        for k, (x, z, _, _) in enumerate(cans):
            cap(b, x, deck + 0.655, z, snow * (0.36 + 0.03 * (k % 3)))
        slope.snow_line(b, (-half, deck + 0.105, -0.335), (half, deck + 0.105, -0.335), 0.034, snow * 0.18, 2.0)
        slope.snow_line(b, (-half + 0.02, deck, 0.24), (half - 0.02, deck, 0.24), 0.17, snow * 0.20, 5.0, sides=7)
        for x in (-0.76, 0.76):
            slope.snow_mound(b, x, 0.0, 0.62, 0.72, 0.24, 6.0 + x)
    return b


if __name__ == "__main__":
    art.run(__file__, {"MilkCan": single(), "MilkCanStand": stand(), "MilkCanStandSnow": stand(0.34)})
