"""Parts for whatever stands on or beside a piste: posts, plank fences, signs, rope and the snow on them (#2147 part 2).

The shared kits (kestrel_alpine_kit, kestrel_lift_kit, kestrel_ski_kit) are only read here; this file and
kestrel_station_kit.py hold the slopes' own parts. Conventions are the builder's: engine space, metres,
+Y up. Whatever stands on the ground reaches `PROP_FOUNDATION` below it, because the game levels nothing.
"""

from __future__ import annotations

import math
import random

import kestrel_slope_sheets  # noqa: F401  (adds the slopes' trim sheets)
from kestrel_alpine_kit import SNOW, ripple, smooth01
from kestrel_art import Builder

BLUE, RED, BLACK, WHITE, YELLOW = (f"TrimSlope:{n}" for n in ("blue", "red", "black", "white", "yellow"))
POLE, LARCH, CANE, ROPE, IRON, ZINC = (f"TrimSlope:{n}" for n in ("pole", "larch", "cane", "rope", "iron", "zinc"))
PLANKS = ("TrimSlope:plank0", "TrimSlope:plank1")
PROP_FOUNDATION = 0.44  # the validator's limit for a prop is 0.45 m


def turned(center, yaw: float, x: float, z: float) -> tuple[float, float]:
    """(x, z) of a point given in a frame at `center` turned by `yaw` degrees about +Y."""
    a = math.radians(yaw)
    return center[0] + x * math.cos(a) + z * math.sin(a), center[1] - x * math.sin(a) + z * math.cos(a)


def round_post(b: Builder, x: float, z: float, top: float, radius: float = 0.055, below: float = PROP_FOUNDATION, ground: float = 0.0, lean=(0.0, 0.0), material: str = POLE, sides: int = 9):
    """A peeled pole driven into the ground: a little thicker at the foot, its head axed to a low cone."""
    lx, lz = lean
    foot = (x - lx * (below / max(top, 0.1)), ground - below, z - lz * (below / max(top, 0.1)))
    head = (x + lx, ground + top, z + lz)
    neck = tuple(h + (f - h) * (0.55 * radius / (top + below)) for h, f in zip(head, foot))
    b.tube(foot, neck, radius * 1.06, material, sides=sides, radius_b=radius * 0.93, caps=False)
    b.tube(neck, head, radius * 0.93, material, sides=sides, radius_b=radius * 0.62)


def nail(b: Builder, at, normal, size: float = 0.007, material: str = IRON):
    """A forged nail head."""
    n = b.direction(normal).normalized()
    p = b.world(at)
    b._stack.append((b._stack[0][0], b._stack[0][1]))
    b.tube(p, p + n * 0.004, size, material, sides=5, radius_b=size * 0.7)
    b._stack.pop()


def plank_fence(b: Builder, points, rng: random.Random, rails=(0.42, 0.86), board: float = 0.15, height: float = 1.05, side: int = 1, radius: float = 0.058, below: float = PROP_FOUNDATION, snow: float = 0.0):
    """Round posts with sawn planks nailed to one side of them, as beside every lift queue of the period.

    `points` are (x, z) or (x, z, ground); `side` is +1 for planks on the left of the way from point to point.
    """
    posts = [(p[0], p[1], p[2] if len(p) > 2 else 0.0) for p in points]
    heads = []
    for x, z, ground in posts:
        heads.append(height + rng.uniform(-0.04, 0.07))
        round_post(b, x, z, heads[-1], radius * rng.uniform(0.9, 1.1), below, ground, (rng.uniform(-0.02, 0.02), rng.uniform(-0.02, 0.02)))
    for k, ((xa, za, ya), (xc, zc, yc)) in enumerate(zip(posts, posts[1:])):
        dx, dz = xc - xa, zc - za
        length = math.hypot(dx, dz)
        nx, nz = dz / length * side, -dx / length * side
        for r, level in enumerate(rails):
            out = radius + 0.012
            over = 0.10 + rng.uniform(0.0, 0.10)
            ja, jc = rng.uniform(-0.03, 0.03), rng.uniform(-0.03, 0.03)
            ux, uz = dx / length * over, dz / length * over
            a = (xa + nx * out - ux, ya + level + ja, za + nz * out - uz)
            c = (xc + nx * out + ux, yc + level + jc, zc + nz * out + uz)
            if (k + r) % 2:  # planks lap at the posts: every other one lies outside its neighbour
                a, c = tuple(v + n * 0.024 for v, n in zip(a, (nx, 0, nz))), tuple(v + n * 0.024 for v, n in zip(c, (nx, 0, nz)))
            wide = board * rng.uniform(0.88, 1.10)
            b.beam(a, c, wide, 0.024, PLANKS[(k + r) % 2], up=(0, 1, 0), bevel=0.004)
            for t, y0 in ((over / (length + 2 * over), a), (1 - over / (length + 2 * over), c)):
                p = [a[i] + (c[i] - a[i]) * t for i in range(3)]
                for up in (-0.03, 0.03):
                    nail(b, (p[0] + nx * 0.012, p[1] + up, p[2] + nz * 0.012), (nx, 0, nz))
            if snow > 0 and r == len(rails) - 1:
                snow_line(b, (a[0], a[1] + wide / 2, a[2]), (c[0], c[1] + wide / 2, c[2]), 0.044, snow, k + r)
    if snow > 0:
        for k, ((x, z, ground), head) in enumerate(zip(posts, heads)):
            snow_ball(b, x, ground + head, z, radius * 1.15, snow * 0.8, k)


def sag(a, c, drop: float, n: int = 10):
    """Points of a hanging cable or rope from a to c, `drop` below the straight line at its middle."""
    return [tuple(p + (q - p) * k / n - (4 * drop * (k / n) * (1 - k / n) if i == 1 else 0.0) for i, (p, q) in enumerate(zip(a, c))) for k in range(n + 1)]


def hang(b: Builder, a, c, drop: float, radius: float, material: str, n: int = 10, sides: int = 6):
    b.pipe(sag(a, c, drop, n), radius, material, sides=sides, caps=False)


def arrow(b: Builder, x: float, y: float, length: float, height: float, picture: str, edge: str, point: int = 1, thick: float = 0.026, front: float = 0.0):
    """A finger board facing +Z: a rectangle that carries the lettering, with a sawn point at one end.

    `x` is its square end, `point` +1 to point towards +X, -1 towards -X. The back is bare board.
    """
    tip = 0.62 * height
    body = length - tip
    x0, x1 = (x, x + body) if point > 0 else (x - body, x)
    z = front
    b.card([(x0, y, z), (x1, y, z), (x1, y + height, z), (x0, y + height, z)], picture)
    apex = (x + point * length, y + height / 2)
    base = x1 if point > 0 else x0
    rim = [(x0, y), (x1, y), apex, (x1, y + height), (x0, y + height)] if point > 0 else [(apex[0], apex[1]), (x0, y), (x1, y), (x1, y + height), (x0, y + height)]
    tri = [(base, y, z), (apex[0], apex[1], z), (base, y + height, z)]
    b.poly(tri if point > 0 else tri[::-1], edge)
    back = [(px, py, z - thick) for px, py in rim]
    b.poly(back[::-1], PLANKS[1])
    for (xa, ya), (xb, yb) in zip(rim, rim[1:] + rim[:1]):
        b.poly([(xa, ya, z - thick), (xb, yb, z - thick), (xb, yb, z), (xa, ya, z)], LARCH)


# --- snow -----------------------------------------------------------------------------------------


def snow_line(b: Builder, a, c, width: float, depth: float, seed: float, sides: int = 5):
    """The strip of snow that stays on a rail, a rope or a beam: a half round, thinning out at its ends and in places."""
    length = math.dist(a, c)
    n = max(3, min(18, round(length / 0.16)))
    dx, dz = (c[0] - a[0]) / length, (c[2] - a[2]) / length
    flat = math.hypot(dx, dz) or 1.0
    nx, nz = dz / flat, -dx / flat

    def point(u: float, v: float):
        end = math.sqrt(max(0.0, 1 - abs(2 * u - 1) ** 9))
        t = math.pi * v
        tall = depth * end * (0.80 + 0.32 * ripple(u * length * 2.3, seed, seed))
        half = width / 2 * (0.55 + 0.45 * end) * (1.0 + 0.10 * ripple(u * length * 3.1, seed + 4, seed))
        s = -math.cos(t) * half
        return (a[0] + (c[0] - a[0]) * u + nx * s, a[1] + (c[1] - a[1]) * u - 0.003 + max(0.0, tall) * math.sin(t) ** 0.7, a[2] + (c[2] - a[2]) * u + nz * s)

    b.sheet(point, n, sides, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + u * length / 2.0, seed * 0.21 + v * (width + 1.6 * depth) / 2.0))


def snow_ball(b: Builder, x: float, y: float, z: float, radius: float, depth: float, seed: int):
    """The cap of snow on a post's head."""
    r = radius
    b.lathe((x, y - 0.012, z), (0, 1, 0), [(r * 0.93, 0.0), (r * 1.10, depth * 0.28), (r * 0.92, depth * 0.66), (r * 0.52, depth * 0.92), (0.0, depth)], SNOW, segments=8)


def snow_pad(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float, tilt: float = 0.0, nx: int = 8, nz: int = 7, over: float = 0.012):
    """The pillow on a small lid or shelf: kestrel_alpine_kit.snow_cap with enough points to stay round when it is small."""
    x0, x1, z0, z1 = x0 - over, x1 + over, z0 - over, z1 + over

    def point(u: float, v: float):
        a, c = -math.cos(math.pi * u), -math.cos(math.pi * v)  # points gather where the pillow turns over
        x, z = (x0 + x1) / 2 + a * (x1 - x0) / 2, (z0 + z1) / 2 + c * (z1 - z0) / 2
        t = depth * math.sqrt(max(0.0, 1 - abs(a) ** 4)) * math.sqrt(max(0.0, 1 - abs(c) ** 4)) * (1 + 0.16 * ripple(x * 3.0, z * 3.0, seed))
        return (x, y + tilt * (z - z0) + t - 0.004, z)

    b.sheet(point, nx, nz, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + u * (x1 - x0 + 2 * depth) / 2.0, seed * 0.21 + v * (z1 - z0 + 2 * depth) / 2.0))


def snow_mound(b: Builder, x: float, z: float, rx: float, rz: float, height: float, seed: float, below: float = PROP_FOUNDATION, rings: int = 5, sides: int = 14, reach: float = 1.0):
    """Snow heaped round something's foot. It runs on below the pivot's ground, so it meets a slope as a bank."""

    def point(u: float, v: float):
        a = math.tau * u
        wobble = 1 + 0.12 * ripple(math.cos(a) * 1.7 + x, math.sin(a) * 1.7 + z, seed)
        r = v * wobble
        up = height * (1 - smooth01(v / 0.80)) * (1 + 0.15 * ripple(math.cos(a) * v * 2 + z, math.sin(a) * v * 2, seed)) - below * max(0.0, (v - 0.62) / 0.38) ** 1.8
        return (x + math.cos(a) * rx * r * reach, up, z + math.sin(a) * rz * r * reach)

    b.sheet(point, sides, rings, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + math.cos(math.tau * u) * v * (rx + height) / 2.0, seed * 0.21 + math.sin(math.tau * u) * v * (rz + height) / 2.0))
