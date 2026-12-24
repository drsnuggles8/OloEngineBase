"""KESTREL skis stuck in the snow: a pair with its poles in each of five lacquers, and a group of three pairs.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_skis_in_snow.py

Everything is the ski rack's kit. See README.md beside this file.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_ski_kit as skis  # noqa: E402

DEEP = 0.36  # how far the tails are pushed in


def planted(b: art.Builder, x: float, z: float, yaw: float, lean: float, roll: float, depth: float = DEEP):
    """The frame of something stuck in the snow at (x, z): +Y up along it, +Z its front, leaning back by `lean` degrees."""
    a, r, s = math.radians(yaw), math.radians(lean), math.radians(roll)
    fx, fz = math.sin(a), math.cos(a)
    up = (-fx * math.sin(r) + math.cos(a) * math.sin(s), math.cos(r), -fz * math.sin(r) - math.sin(a) * math.sin(s))
    return b.push_axes((x - up[0] * depth, -up[1] * depth, z - up[2] * depth), (math.cos(a), 0, -math.sin(a)), up)


def pair(b: art.Builder, x: float, z: float, yaw: float, length: float, lacquer: str, dark: bool = False, poles: bool = True):
    c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
    at = lambda u, w: (x + c * u + s * w, z - s * u + c * w)  # noqa: E731
    for side, lean, roll in ((-1, 5.0, 0.8), (1, 7.0, -1.6)):
        with planted(b, *at(side * 0.052, 0.012 * side), yaw + side * 2.5, lean, roll, DEEP + 0.02 * side):
            skis.ski(b, length, lacquer, line=lacquer != "hickory", cable_open=0.004)
    if poles:
        for side, u, lean, roll in ((-1, -0.30, -3.0, -5.0), (1, 0.27, 6.0, 4.0)):
            with planted(b, *at(u, 0.05), yaw + 20 * side, lean, roll, 0.20):
                skis.pole(b, 1.30, side, dark)


def single(lacquer: str, length: float, dark: bool) -> art.Builder:
    b = art.Builder(finish=True)
    pair(b, 0.0, 0.0, 0.0, length, lacquer, dark)
    return b


def group() -> art.Builder:
    """Three pairs before a hut door, as skiers leave them: not in a line, one pair without its poles."""
    b = art.Builder(finish=True)
    pair(b, -0.62, 0.06, -14.0, 2.05, "redLacquer")
    pair(b, 0.02, -0.12, 6.0, 1.95, "honey", poles=False)
    pair(b, 0.66, 0.05, 21.0, 2.10, "blueLacquer", dark=True)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {
            "SkisHickory": single("hickory", 2.05, False),
            "SkisRed": single("redLacquer", 2.10, False),
            "SkisHoney": single("honey", 1.95, False),
            "SkisBlue": single("blueLacquer", 2.05, True),
            "SkisBlack": single("blackLacquer", 2.10, True),
            "SkisGroup": group(),
        },
    )
