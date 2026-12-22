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


def plank_fence(b: Builder, points, rng: random.Random, rails=(0.42, 0.86), board: float = 0.15, height: float = 1.05, side: int = 1, radius: float = 0.058, below: float = PROP_FOUNDATION, snow: float = 0.0, planks=PLANKS, post: str = POLE, iron: str = IRON):
    """Round posts with sawn planks nailed to one side of them, as beside every lift queue of the period.

    `points` are (x, z) or (x, z, ground); `side` is +1 for planks on the left of the way from point to point. A station
    passes TrimTimber's boards, so that it does not load a sheet for a few metres of fence.
    """
    posts = [(p[0], p[1], p[2] if len(p) > 2 else 0.0) for p in points]
    heads = []
    for x, z, ground in posts:
        heads.append(height + rng.uniform(-0.04, 0.07))
        round_post(b, x, z, heads[-1], radius * rng.uniform(0.9, 1.1), below, ground, (rng.uniform(-0.02, 0.02), rng.uniform(-0.02, 0.02)), post)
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
            b.beam(a, c, wide, 0.024, planks[(k + r) % len(planks)], up=(0, 1, 0), bevel=0.004)
            for t, y0 in ((over / (length + 2 * over), a), (1 - over / (length + 2 * over), c)):
                p = [a[i] + (c[i] - a[i]) * t for i in range(3)]
                for up in (-0.03, 0.03):
                    nail(b, (p[0] + nx * 0.012, p[1] + up, p[2] + nz * 0.012), (nx, 0, nz), material=iron)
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


def pictured(b: Builder, outline, material: str, rect, smooth: bool = False):
    """A flat face of any outline that shows a cell of a sheet; `rect` (x0, y0, x1, y1) is the picture's place in the outline's first two axes."""
    from kestrel_art import to_blender

    u0, v0, u1, v1 = b._band_rect(material)
    x0, y0, x1, y1 = rect
    verts = [b.bm.verts.new(to_blender(b.world(p))) for p in outline]
    face = b.bm.faces.new(verts)
    b._paint([face], material, smooth)
    b._set_uv(face, {v: (u0 + (u1 - u0) * (p[0] - x0) / (x1 - x0), v0 + (v1 - v0) * (p[1] - y0) / (y1 - y0)) for v, p in zip(verts, outline)})
    return face


def arrow(b: Builder, x: float, y: float, picture: str, point: int = 1, length: float = 0.875, height: float = 0.1875, thick: float = 0.026, front: float = 0.0):
    """A finger board facing +Z, sawn to a point; `x` is its square end. TrimSigns paints the border along the point, so a
    picture made for a point on the right (`point` +1) or the left has to be used that way. Its back is bare board."""
    tip = 0.52 * height
    end, neck = x + point * length, x + point * (length - tip)
    rim = [(x, y), (neck, y), (end, y + height / 2), (neck, y + height), (x, y + height)]
    if point < 0:
        rim = rim[::-1]
    left = min(x, end)
    pictured(b, [(px, py, front) for px, py in rim], picture, (left, y, left + length, y + height))
    b.poly([(px, py, front - thick) for px, py in rim[::-1]], PLANKS[1])
    for (xa, ya), (xb, yb) in zip(rim, rim[1:] + rim[:1]):
        b.poly([(xa, ya, front - thick), (xb, yb, front - thick), (xb, yb, front), (xa, ya, front)], LARCH)


def disc(b: Builder, center, radius: float, picture: str, back: str | None = "TrimSigns:discBack", thick: float = 0.004, rim: str = IRON, segments: int = 24, dome: float = 0.05):
    """An enamelled disc facing +Z, domed by `dome` of its radius as pressed steel is; the picture fills it to the edge."""
    cx, cy, z = center
    ring = lambda r, zz: [(cx + math.cos(math.tau * (k + 0.5) / segments) * r, cy + math.sin(math.tau * (k + 0.5) / segments) * r, zz) for k in range(segments)]  # noqa: E731
    rect = (cx - radius, cy - radius, cx + radius, cy + radius)
    outer, inner = ring(radius, z), ring(radius * 0.55, z + dome * radius)
    pictured(b, inner, picture, rect)
    for k in range(segments):
        j = (k + 1) % segments
        pictured(b, [outer[k], outer[j], inner[j], inner[k]], picture, rect)
        b.poly([(*outer[k][:2], z - thick), (*outer[j][:2], z - thick), outer[j], outer[k]], rim)
    if back:
        pictured(b, [(x, y, z - thick) for x, y, _ in outer[::-1]], back, rect)


def flag(b: Builder, at, width: float, height: float, material: str, wave: float = 0.05, sagging: float = 0.12, seed: float = 1.0, nu: int = 7, nv: int = 4):
    """A cloth flag flying towards +X from its hoist at `at` (the upper corner), both sides drawn."""
    x0, y0, z0 = at

    def point(u: float, v: float, off: float = 0.0):
        swing = wave * u**0.8 * math.sin(6.5 * u + 1.1 * v + seed)
        return (x0 + width * u * (1 - 0.06 * u), y0 - height * v * (1 - 0.05 * u) - sagging * width * u**2 * (0.6 + 0.4 * v), z0 + swing + off)

    u0, v0, u1, v1 = b._band_rect(material)
    for side in (1, -1):
        b.sheet(lambda u, v, side=side: point(u, v, side * 0.0012), nu, nv, material, facing=(0, 0, side), uv=lambda u, v: (u0 + (u1 - u0) * u, v1 - (v1 - v0) * v))


def pennant(b: Builder, x: float, y: float, z: float, width: float, drop: float, material: str = "TrimSlope:flagRed", seed: float = 0.0, facing=(0, 0, 1)):
    """A rag tied on a line: a narrow triangle of cloth, both sides drawn."""
    fx, _, fz = facing
    ax, az = fz, -fx  # along the line
    s = 0.015 * math.sin(seed * 2.3)
    pts = [(x - ax * width / 2, y, z - az * width / 2), (x + fx * s, y - drop, z + fz * s), (x + ax * width / 2, y, z + az * width / 2)]
    for off, ring in ((0.001, pts), (-0.001, pts[::-1])):
        b.poly([(px + fx * off, py, pz + fz * off) for px, py, pz in ring], material)


def tied(b: Builder, x: float, y: float, z: float, radius: float, rope: float = 0.009, material: str = ROPE, turns: int = 2):
    """Turns of rope round a post."""
    for k in range(turns):
        b.torus((x, y + (k - (turns - 1) / 2) * rope * 2.0, z), (0.05 * (-1) ** k, 1, 0.04), radius + rope * 0.7, rope, material, segments=10, sides=5)


def stone(b: Builder, center, radius: float, seed: int, squash=(1.0, 0.65, 1.0)):
    """A field stone, as laid on a lid or thrown into a crate: it shows the inside of one stone of the RubbleStone map."""
    from kestrel_alpine_kit import STONES
    from kestrel_art import from_blender

    faces = b.rock(center, radius, "RubbleStone", seed, squash=squash)
    u0, v0, half = STONES[seed % len(STONES)]
    c = b.world(center)
    for f in faces:
        f.normal_update()
        n = from_blender(f.normal)
        i, j = ((2, 1), (0, 2), (0, 1))[max(range(3), key=lambda k: abs(n[k]))]
        at = {v: from_blender(v.co) - c for v in f.verts}
        b._set_uv(f, {v: (u0 + p[i] / radius * half * 0.7, 1 - v0 + p[j] / radius * half * 0.7) for v, p in at.items()})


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


def snow_gable(b: Builder, x0: float, x1: float, z: float, half: float, ridge: float, slope: float, depth: float, seed: float, nx: int = 11, nz: int = 9):
    """Snow over a little gable roof (a notice board's, a shrine's): `half` wide each side of its ridge at height `ridge`, falling by `slope`."""
    x0, x1, half = x0 - 0.012, x1 + 0.012, half + 0.012

    def point(u: float, v: float):
        a, c = -math.cos(math.pi * u), -math.cos(math.pi * v)
        x, off = (x0 + x1) / 2 + a * (x1 - x0) / 2, c * half
        t = depth * math.sqrt(max(0.0, 1 - abs(a) ** 6)) * math.sqrt(max(0.0, 1 - abs(c) ** 4)) * (1 + 0.16 * ripple(x * 2.6, off * 4.0, seed))
        return (x, ridge - math.hypot(off, 0.02) * slope + 0.02 * slope + t - 0.004, z + off)

    b.sheet(point, nx, nz, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + u * (x1 - x0) / 2.0, seed * 0.21 + v * (2.4 * half + 2 * depth) / 2.0))


def run_out(q: float) -> float:
    """How snow falls away from 1 at q = 0 to nothing at q = 1: level at both ends and gently curved, so its edge meets the
    ground without a line. What tapers off steeper than this shows a hard rim in low sun."""
    q = min(1.0, max(0.0, q))
    return 1 - q**3 * (10 - 15 * q + 6 * q * q)


RIM = 0.007  # how far the run-out lies below the pivot's ground where it ends
# Beyond the run-out the snow goes on below the ground, gently first: (share of the way, depth). Where the ground lies a hand
# lower than the pivot, a rounded edge shows and not a step. The last point is the foundation's depth.
SKIRT = ((0.40, 0.022), (0.75, 0.070))


def snow_mound(b: Builder, x: float, z: float, rx: float, rz: float, height: float, seed: float, below: float = PROP_FOUNDATION, rings: int = 8, sides: int = 20, reach: float = 1.15, hollow: float = 0.45):
    """Snow gathered round something's foot: a round-shouldered heap with a long run-out, and a hollow the wind keeps open
    round the post itself. It bends down at its rim, below the pivot's ground, so it meets a slope as well as level snow."""
    heap = 0.74  # of the radius; the rest is skirt
    rows = [0.0, *[heap * ((k + 1) / (rings - 3)) ** 0.85 for k in range(rings - 3)], *[heap + (1 - heap) * share for share, _ in SKIRT], 1.0]
    sunk = [0.0] * (rings - 3) + [RIM, *[depth for _, depth in SKIRT], below]

    def point(u: float, v: float):
        a = math.tau * u
        t = rows[round(v * rings)]
        wobble = 1 + 0.14 * ripple(math.cos(a) * 1.1 + x, math.sin(a) * 1.1 + z, seed)
        shape = run_out(t / heap)
        shape *= 1 - hollow * math.exp(-((t / 0.24) ** 2))
        up = height * shape * (1 + 0.16 * ripple(math.cos(a) * t * 1.6 + z, math.sin(a) * t * 1.6, seed))
        up -= sunk[round(v * rings)]
        return (x + math.cos(a) * rx * t * wobble * reach, up, z + math.sin(a) * rz * t * wobble * reach)

    b.sheet(point, sides, rings, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.37 + math.cos(math.tau * u) * v * (rx + height) / 2.0, seed * 0.21 + math.sin(math.tau * u) * v * (rz + height) / 2.0))


def snow_bank(b: Builder, rect, limit, height, seed: float, step: float = 0.42, rows: int = 11, below: float | None = None):
    """Snow against a building, soft: a hollow the wind keeps open at the wall, a rounded crest, a long run-out to the ground.

    kestrel_alpine_kit.snow_bank with a level run-out and rounded corners. `rect` and `limit` are (x0, z0, x1, z1), the walls
    and the ground to stay inside; `height(side, x)` is the snow's height in that wall's frame, near 0 where people keep it clear. The heights
    are smoothed along the wall and the crest wanders, so no crease runs across the bank. It is one piece round all corners
    and bends down below the pivot's level at its rim, for ground that falls away.
    """
    x0, z0, x1, z1 = rect
    deep = below if below is not None else min(2.05, math.tan(math.radians(18.0)) * math.hypot(max(map(abs, limit[::2])), max(map(abs, limit[1::2]))) + 0.05)
    sides = [("front", (x0, z1), (1, 0), (0, 1), x1 - x0), ("right", (x1, z1), (0, -1), (1, 0), z1 - z0), ("back", (x1, z0), (-1, 0), (0, -1), x1 - x0), ("left", (x0, z0), (0, 1), (-1, 0), z1 - z0)]
    foot = []  # (wall point, outward direction, wanted height, the distance walked)
    walked = 0.0
    for k, (name, origin, along, out, length) in enumerate(sides):
        n = max(3, round(length / step))
        for i in range(n + 1):
            d = length * i / n
            foot.append(((origin[0] + along[0] * d, origin[1] + along[1] * d), out, height(name, d), walked + d))
        walked += length
        after = sides[(k + 1) % 4]
        corner = foot[-1][0]
        for i in range(1, 6):
            t = math.pi / 2 * i / 6
            turn = (out[0] * math.cos(t) + after[3][0] * math.sin(t), out[1] * math.cos(t) + after[3][1] * math.sin(t))
            foot.append((corner, turn, 0.5 * (height(name, length) + height(after[0], 0.0)), walked))
    total = walked

    def soft(at: float) -> float:
        weight = level = 0.0
        for _, _, h, s in foot:
            gap = abs((s - at + total / 2) % total - total / 2)
            w = math.exp(-((gap / 0.62) ** 2))
            weight, level = weight + w, level + w * h
        return level / weight

    levels = [soft(s) for *_, s in foot]
    heap = rows - 3

    def point(u: float, v: float):
        k = round(u * len(foot)) % len(foot)
        (px, pz), (nx, nz), _, s = foot[k]
        turn = math.tau * s / total
        wander = ripple(math.cos(turn) * total * 0.10, math.sin(turn) * total * 0.10, seed)
        h = max(0.015, levels[k] * (1 + 0.40 * wander))
        # An ellipse between the two sides' room at a corner: a square limit would give the bank a pointed tip there.
        wide, deep_ = (limit[2] if nx > 0 else limit[0]) - px, (limit[3] if nz > 0 else limit[1]) - pz
        room = 1.0 / math.hypot(nx / wide if abs(nx) > 1e-6 else 0.0, nz / deep_ if abs(nz) > 1e-6 else 0.0) - 0.02
        run = min(room * 0.80, (0.70 + 2.10 * h) * (1 + 0.28 * ripple(math.sin(turn) * total * 0.13, math.cos(turn) * total * 0.13, seed + 5)))
        row = round(v * rows)
        if row > heap:
            share, depth = (*SKIRT, (1.0, deep))[row - heap - 1]
            r = run + (min(room, run + 0.9) - run) * share if row < rows else room
            return (px + nx * r, -depth, pz + nz * r)
        q = (row / heap) ** 1.05
        r = run * q
        shape = run_out(q) * (1 - 0.34 * math.exp(-((r / 0.17) ** 2)))  # the hollow at the wall
        y = h * shape - RIM * q**3
        return (px + nx * r, y, pz + nz * r)

    def along(u: float, v: float) -> float:
        """The way from the wall over the bank, so the snow's grain keeps its size where the bank falls steeply."""
        k = round(u * len(foot)) % len(foot)
        at = [point(k / len(foot), j / rows) for j in range(round(v * rows) + 1)]
        return sum(math.dist(p, q) for p, q in zip(at, at[1:]))

    b.sheet(point, len(foot), rows, SNOW, facing=(0, 1, 0), uv=lambda u, v: (seed * 0.3 + u * total / 2.0, along(u, v) / 2.0))
