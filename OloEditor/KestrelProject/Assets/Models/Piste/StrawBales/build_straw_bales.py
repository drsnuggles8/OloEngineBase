"""KESTREL straw bales against a fall (#2292): one bale, and a wall of them round a lift tower or a hydrant, plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_straw_bales.py

Pressed bales of the 1950s, 0.90 x 0.46 x 0.36 m, tied twice with wire. The wall is a shallow bow, 4.6 m wide, that
stands uphill of a lift tower and reaches round its two upper feet; the chairlifts' towers are 2.5 m square on the ground. Its hollow side is -Z.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

STRAW, WIRE = "TrimBoards:straw", "TrimBoards:zinc"
LONG, DEEP, HIGH = 0.90, 0.46, 0.36
AHEAD = 1.60


def straw(b: art.Builder, points, across, along) -> None:
    """A face with straw on it: `across` and `along` are each corner's place on the picture, 0 to 1, which shows a square of 1 x 0.34 m."""
    u0, v0, u1, v1 = b._band_rect(STRAW)
    verts = [b.bm.verts.new(art.to_blender(b.world(p))) for p in points]
    face = b.bm.faces.new(verts)
    b._paint([face], STRAW, False)
    b._set_uv(face, {v: (u0 + (u1 - u0) * a, v0 + (v1 - v0) * c) for v, a, c in zip(verts, along, across)})


def bale(b: art.Builder, rng: random.Random, loose: int = 8, plain: bool = False) -> None:
    """One bale lying along X with its foot at y = 0: straight sides, a little cut in by its wires, stalks sticking out of the edges. `plain`: one of many."""
    cuts, full = (-0.5, -0.44, -0.30, -0.22, -0.14, 0.0, 0.14, 0.22, 0.30, 0.44, 0.5), (0.965, 1.0, 1.0, 0.962, 0.995, 1.0, 0.995, 0.962, 1.0, 1.0, 0.965)  # the wires cut in
    if plain:
        cuts, full = (-0.5, -0.44, -0.22, 0.0, 0.22, 0.44, 0.5), (0.965, 1.0, 0.968, 1.0, 0.968, 1.0, 0.965)
    ring = ((-0.5, 0.045), (-0.468, 0.0), (0.468, 0.0), (0.5, 0.045), (0.5, 0.955), (0.468, 1.0), (-0.468, 1.0), (-0.5, 0.955))
    seed = rng.uniform(0, 50)

    def at(i, j):
        z, y = ring[j % len(ring)]
        k = full[i] * (1 + 0.010 * math.sin(3.1 * i + 2.3 * (j % len(ring)) + seed))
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
        side, long = rng.choice((-1, 1)), rng.uniform(0.03, 0.085)
        lean, up = rng.uniform(-1.2, 1.2), rng.uniform(-0.25, 0.55)
        if rng.random() < 0.25:  # at an end
            root = (side * LONG * 0.488, rng.uniform(0.03, HIGH - 0.02), rng.uniform(-0.45, 0.45) * DEEP)
            way = (side * math.cos(lean), up, math.sin(lean))
        else:  # along a long edge, mostly the upper one
            root = (rng.uniform(-0.47, 0.47) * LONG, HIGH * 0.975 if rng.random() < 0.7 else rng.uniform(0.02, HIGH), side * DEEP * 0.485)
            way = (math.sin(lean), up, side * math.cos(lean))
        tip = tuple(r + long * w for r, w in zip(root, way))
        flat = math.hypot(way[0], way[2])
        for wide in (0.0022, -0.0022):  # a stalk is a sliver seen from both sides; it lies flat, so that the sky lights it
            dx, dz = -way[2] / flat * wide, way[0] / flat * wide
            straw(b, [(root[0] - dx, root[1], root[2] - dz), (root[0] + dx, root[1], root[2] + dz), tip], (0.5, 0.52, 0.51), (0.3, 0.3, 0.4))


def one(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=False)
    bale(b, random.Random(3), 60)
    if snow:
        slope.snow_pad(b, -LONG / 2 + 0.02, LONG / 2 - 0.02, -DEEP / 2 + 0.02, DEEP / 2 - 0.02, HIGH - 0.004, snow * 0.30, 2.0)
    return b


def wall(snow: float = 0.0) -> art.Builder:
    """Two courses in a bow, the upper one over the joints of the lower. Its origin is `AHEAD` metres uphill of the middle of a chairlift's tower."""
    b = art.Builder(finish=False)
    rng = random.Random(8)
    radius, count = 2.40, 5
    step = math.radians(22.5)
    for course in range(2):
        n = count - course
        for k in range(n):
            a = (k - (n - 1) / 2) * step + rng.uniform(-0.02, 0.02)
            r = radius + DEEP / 2 + rng.uniform(-0.03, 0.03)
            y = course * (HIGH - 0.012) - (0.03 if course == 0 else 0.015)
            yaw = math.degrees(a) + rng.uniform(-3.0, 3.0)
            with b.push((r * math.sin(a), y, r * math.cos(a) - 0.67 - AHEAD), yaw):
                bale(b, rng, 20, plain=True)
                top = course == 1 or k in (0, n - 1)
                if snow and top:
                    slope.snow_pad(b, -LONG / 2 + 0.03, LONG / 2 - 0.03, -DEEP / 2 + 0.02, DEEP / 2 - 0.02, HIGH - 0.004, snow * 0.26, 2.0 + k, n=4)
    return b


if __name__ == "__main__":
    art.run(__file__, {"StrawBale": one(), "StrawBaleSnow": one(0.34), "StrawWall": wall(), "StrawWallSnow": wall(0.34)})
