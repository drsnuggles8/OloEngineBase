"""KESTREL straw bales against a fall (#2292): one bale, and a wall of them round a lift tower or a hydrant, plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_straw_bales.py

Pressed bales of the 1950s, 0.90 x 0.46 x 0.36 m, tied twice with wire. The wall is a half ring with 1.3 m of room inside, its open
side downhill: turn it so that the skiers come towards the middle of the ring.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

STRAW, WIRE = "TrimBoards:straw", "TrimBoards:iron"
LONG, DEEP, HIGH = 0.90, 0.46, 0.36


def straw(b: art.Builder, points, across, along) -> None:
    """A face with straw on it: `across` and `along` are each corner's place on the picture, 0 to 1, which shows a square of 1 x 0.34 m."""
    u0, v0, u1, v1 = b._band_rect(STRAW)
    verts = [b.bm.verts.new(art.to_blender(b.world(p))) for p in points]
    face = b.bm.faces.new(verts)
    b._paint([face], STRAW, False)
    b._set_uv(face, {v: (u0 + (u1 - u0) * a, v0 + (v1 - v0) * c) for v, a, c in zip(verts, along, across)})


def bale(b: art.Builder, rng: random.Random, loose: int = 8, plain: bool = False) -> None:
    """One bale lying along X with its foot at y = 0: bulging between its wires, stalks sticking out of the edges. `plain`: one of many."""
    cuts, full = (-0.5, -0.44, -0.30, -0.22, -0.14, 0.0, 0.14, 0.22, 0.30, 0.44, 0.5), (0.90, 0.985, 0.985, 0.93, 0.985, 1.02, 0.985, 0.93, 0.985, 0.985, 0.90)  # the wires cut in
    if plain:
        cuts, full = (-0.5, -0.44, -0.22, 0.0, 0.22, 0.44, 0.5), (0.90, 0.985, 0.93, 1.02, 0.93, 0.985, 0.90)
    ring = ((-0.5, 0.06), (-0.44, 0.0), (0.44, 0.0), (0.5, 0.06), (0.5, 0.94), (0.44, 1.0), (-0.44, 1.0), (-0.5, 0.94))
    seed = rng.uniform(0, 50)

    def at(i, j):
        z, y = ring[j % len(ring)]
        k = full[i] * (1 + 0.035 * math.sin(3.1 * i + 2.3 * (j % len(ring)) + seed))
        return (cuts[i] * LONG * (1 + 0.012 * math.sin(j + seed)), HIGH / 2 + (y - 0.5) * HIGH * k, z * DEEP * k)

    m = len(ring)
    slide = rng.uniform(0.0, 0.09)
    for j in range(m):
        # Each side of the bale starts at another height of the picture; the narrow edges between them take a strip of it.
        wide = math.dist((ring[j][0] * DEEP, ring[j][1] * HIGH), (ring[(j + 1) % m][0] * DEEP, ring[(j + 1) % m][1] * HIGH)) / 0.44
        low = (0.02, 0.0, 0.7, 0.05, 0.4, 0.0, 0.85, 0.03)[j]
        for i in range(len(cuts) - 1):
            a, c = ((q + 0.5) * 0.90 + slide for q in (cuts[i], cuts[i + 1]))
            straw(b, [at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)], (low, low, low + wide, low + wide), (a, c, c, a))
    for i, order in ((0, range(m)), (len(cuts) - 1, range(m - 1, -1, -1))):
        straw(b, [at(i, j) for j in order], [ring[j][1] * 0.95 for j in order], [0.25 + ring[j][0] * 0.45 for j in order])
    for i in (2, 4) if plain else (3, 7):
        points = [tuple(c * (1.0 if n == 0 else 1.012) + (0.0 if n != 1 else -0.002) for n, c in enumerate(at(i, j))) for j in range(m)]
        for p, q in zip(points[2:], points[3:] + points[:2]):  # not below, where nobody looks
            b.tube(p, q, 0.0032, WIRE, sides=3, caps=False)
    for _ in range(loose):
        side, x = rng.choice((-1, 1)), rng.uniform(-0.45, 0.45) * LONG
        y = rng.choice((0.02, HIGH - 0.01))
        a = rng.uniform(-0.7, 0.7)
        root = (x, y, side * DEEP * 0.485)
        tip = (x + 0.10 * math.sin(a), y + rng.uniform(-0.01, 0.06), side * (DEEP * 0.485 + 0.09 * math.cos(a)))
        for wide in (0.004, -0.004):  # a stalk is a sliver seen from both sides
            straw(b, [(root[0] - wide, root[1], root[2]), (root[0] + wide, root[1], root[2]), tip], (0.5, 0.52, 0.51), (0.3, 0.3, 0.4))


def one(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=False)
    bale(b, random.Random(3), 14)
    if snow:
        slope.snow_pad(b, -LONG / 2 + 0.02, LONG / 2 - 0.02, -DEEP / 2 + 0.02, DEEP / 2 - 0.02, HIGH - 0.004, snow * 0.30, 2.0)
    return b


def wall(snow: float = 0.0) -> art.Builder:
    """Two courses round 200 degrees of a circle, the upper one over the joints of the lower."""
    b = art.Builder(finish=False)
    rng = random.Random(8)
    radius, count = 1.30, 5
    step = math.radians(41)
    for course in range(2):
        n = count - course
        for k in range(n):
            a = (k - (n - 1) / 2) * step + rng.uniform(-0.02, 0.02)
            r = radius + DEEP / 2 + rng.uniform(-0.03, 0.03)
            y = course * (HIGH - 0.012) - (0.03 if course == 0 else 0.015)
            yaw = math.degrees(a) + rng.uniform(-3.0, 3.0)
            with b.push((r * math.sin(a), y, r * math.cos(a) - 0.75), yaw):
                bale(b, rng, 3, plain=True)
                top = course == 1 or k in (0, n - 1)
                if snow and top:
                    slope.snow_pad(b, -LONG / 2 + 0.03, LONG / 2 - 0.03, -DEEP / 2 + 0.02, DEEP / 2 - 0.02, HIGH - 0.004, snow * 0.26, 2.0 + k, n=4)
    return b


if __name__ == "__main__":
    art.run(__file__, {"StrawBale": one(), "StrawBaleSnow": one(0.34), "StrawWall": wall(), "StrawWallSnow": wall(0.34)})
