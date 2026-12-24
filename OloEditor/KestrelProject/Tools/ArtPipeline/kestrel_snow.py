"""Settled snow on built things: roofs, sills, rails, benches, posts (#2147).

What makes it read as snow, after the photographs of Hirschegg (1952) and Sistrans (1960): its edge wanders, hangs over in one
place and has pulled back in the next; it thins out towards the edge and shows two layers where it broke; it is never higher than
what it lies on is wide; it leaves gaps where it fell or was brushed off. Never a cushion with an even rim, never a ball.

The kits pass these on (`kit.snow_cap`, `kit.snow_roof`, ...). Everything is seeded: the same call gives the same snow.
"""

from __future__ import annotations

import math
import random

from kestrel_art import Builder
from mathutils import Vector, noise

SNOW = "SnowSettled"


def smooth01(t: float) -> float:
    t = min(1.0, max(0.0, t))
    return t * t * (3 - 2 * t)


def wild(x: float, y: float, seed: float) -> float:
    """Irregular, about -0.7 to 0.7, features about one unit wide."""
    return noise.noise(Vector((x + 13.7, y - 4.1, seed * 7.31 + 0.5)))


def snow_cap(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, depth: float, seed: float, tilt: float = 0.0, n: int = 6, over: float = 0.015, whole: bool = False, step: float | None = None):
    """Snow on a ledge from (x0, z0) to (x1, z1) at height `y`: a sill, a rail, a bench, a post's head, a chimney's hood.

    `tilt` is the ledge's fall along Z. `over` is how far the snow may hang over. `n` of 4 or less is for scenery: half the cells.
    `whole`: without gaps, for what a shovel or a broom left in one line. `step`: the length of a cell along the ledge.
    """
    swap = (z1 - z0) > (x1 - x0)  # work along the longer side
    long, wide = (z1 - z0, x1 - x0) if swap else (x1 - x0, z1 - z0)
    rng = random.Random(round(seed * 9973) + round(long * 1000))
    depth = min(depth, 0.70 * wide + 0.010) * (1.0 if whole else rng.uniform(0.62, 1.12))  # sun, wind and sleeves have been at it
    step = step or (0.074 if n > 4 else 0.16)
    count = max(5, min(56, math.ceil(long / step) + 2))
    gaps = [(rng.uniform(0.18, 0.82) * long, rng.uniform(0.06, 0.24)) for _ in range(0 if whole else int(long / 1.7)) if rng.random() < 0.6]
    run = [rng.uniform(0.8, 2.2) * max(0.05, min(depth * 1.8, long * 0.3)) for _ in range(2)]  # how the two ends run out

    def height(d: float) -> float:
        t = depth * (0.80 + 0.42 * wild(d / 0.55, 0.0, seed) + 0.22 * wild(d / 0.17, 3.0, seed))
        for q in (min(1.0, max(0.0, d) / run[0]), min(1.0, max(0.0, long - d) / run[1])):
            t *= q * (2 - q)
        for middle, half in gaps:
            t *= smooth01((abs(d - middle) - half) / (0.08 + 2.2 * depth))
        return max(0.0, t)

    # Across: from under the back rim, over the back, the crest and the front, to under the front rim. (place, height, lump)
    across = [(-0.62, 0.0, 0.0), (-1.0, 0.20, 0.3), (-0.86, 0.66, 0.8), (-0.46, 1.0, 1.0), (0.02, 0.90, 1.0), (0.45, 0.68, 1.0), (0.80, 0.36, 0.8), (1.0, 0.10, 0.3), (0.62, 0.0, 0.0)]
    if n <= 4:
        across = [across[k] for k in (0, 1, 2, 4, 6, 7, 8)]

    def point(u: float, v: float):
        d = long * (0.5 - 0.5 * math.copysign(abs(math.cos(math.pi * u)) ** 0.80, math.cos(math.pi * u)))  # denser at the ends
        c, share, lump = across[round(v * (len(across) - 1))]
        t = height(d)
        side = 1.0 if c > 0 else -1.0
        hang = over * (0.35 + 1.5 * wild(d / 0.28, side * 2.0, seed + 1)) - 0.10 * wide * max(0.0, wild(d / 0.40, side * 5.0, seed + 2))
        hang *= min(1.0, t / (0.5 * depth + 1e-6))
        if whole:
            hang -= 0.30 * wide * max(0.0, 0.15 + wild(d / 0.8, side * 7.0, seed + 6))
        if abs(c) == 1.0:
            hang += 0.030 * wild(d / 0.095, side * 9.0, seed + 7) + 0.022 * wild(d / 0.043, side * 9.0, seed + 8)
        rim = wide / 2 + hang
        q = c * rim if abs(c) > 0.7 else c * wide / 2
        if share == 0.0:  # under the rim, back on the ledge
            q = side * max(0.12 * wide, min(wide / 2 - 0.006, rim - 0.45 * t - 0.012))
        up = t * share * (1 + 0.16 * lump * wild(d / 0.075, q / 0.06, seed + 3))
        if abs(c) == 1.0:
            up -= 0.45 * max(0.0, hang) + 0.10 * t * max(0.0, wild(d / 0.2, side, seed + 4))  # what hangs over, sags
        up -= 0.014 * (1 - smooth01(t / 0.016))  # where nothing lies the sheet is under the ledge
        along, off = d - long / 2, q
        px, pz = ((x0 + x1) / 2 + off, (z0 + z1) / 2 + along) if swap else ((x0 + x1) / 2 + along, (z0 + z1) / 2 + off)
        return (px, y + tilt * (pz - z0) + up - 0.003, pz)

    b.sheet(point, count, len(across) - 1, SNOW, facing=(0, 1, 0))


def snow_film(b: Builder, x0: float, x1: float, z0: float, z1: float, y: float, seed: float, cover: float = 0.5, lanes=(), step: float = 0.085, thick: float = 0.020, material: str = "SnowPacked"):
    """What boots leave on stone: a pressed film of snow and ice that breaks up into patches. `cover` is the share of the surface it
    hides; along `lanes` (x, half width) it is worn through. It is one sheet that dips in and out of the stone, so its patches have the
    ragged edges snow has, never an outline."""
    nx, nz = max(4, round((x1 - x0) / step)), max(3, round((z1 - z0) / step))
    middle, small = (smooth01((size / step - 1.8) / 1.6) for size in (0.17, 0.06))  # what is finer than the cells would tear the edges

    def point(u: float, v: float):
        x, z = x0 + (x1 - x0) * u, z0 + (z1 - z0) * v
        up = (cover - 0.5) * 1.15 + 0.95 * wild(x / 0.55, z / 0.40, seed) + 0.60 * middle * wild(x / 0.17, z / 0.15, seed + 1) + 0.30 * small * wild(x / 0.06, z / 0.06, seed + 2)
        for at, half in lanes:
            up -= 0.55 * smooth01(1.4 - abs(x - at) / half)
        up += 0.45 * smooth01(1 - (z - z0) / 0.16)  # nobody treads close to the wall
        rim = min(x - x0, x1 - x, z1 - z)
        up -= 1.5 * smooth01(1 - rim / (0.10 + 0.11 * (0.7 + wild(x / 0.24, z / 0.24, seed + 5))))
        if min(u, 1 - u, 1 - v) < 1e-6 or v < 1e-6:
            up = -1.0
        return (x, y + thick * (math.sin(min(1.0, up) * math.pi / 2) if up > 0 else max(-0.8, 1.6 * up)), z)  # steep where it leaves the stone, then level

    b.sheet(point, nx, nz, material, facing=(0, 1, 0))


def snow_dust(b: Builder, foot_a, foot_b, top_a, top_b, seed: float, cover: float = 0.4, thick: float = 0.055, step: float = 0.32):
    """What stays on a steep shingled face: patches caught in the courses, more towards its foot. The face runs from its foot (left to
    right seen from outside) to its top edge. One sheet that dips in and out of the shingles, like `snow_film`."""
    fa, fb, ta, tb = (Vector(p) for p in (foot_a, foot_b, top_a, top_b))
    out = (fb - fa).cross((ta + tb) / 2 - (fa + fb) / 2).normalized()
    high = ((ta + tb) / 2 - (fa + fb) / 2).length
    nx, ny = max(3, round(max((fb - fa).length, (tb - ta).length) / step)), max(3, round(high / step))

    def point(u: float, v: float):
        p = fa.lerp(fb, u).lerp(ta.lerp(tb, u), v)
        up = (cover - 0.5) * 1.3 + 0.95 * wild(p.x / 0.9 + p.z / 0.7, p.y / 0.7, seed) + 0.45 * wild(p.x / 0.3 + p.z / 0.3, p.y / 0.2, seed + 1) + 0.35 * (0.5 - v)
        if v < 1e-6 or v > 1 - 1e-6 or min(u, 1 - u) < 1e-6:
            up = min(up, -0.3)
        return tuple(p + out * (0.014 + thick * min(1.0, max(-0.7, 2.4 * up))))

    b.sheet(point, nx, ny, SNOW, facing=(out.x, max(0.05, out.y), out.z))


def snow_disc(b: Builder, x: float, y: float, z: float, radius: float, depth: float, seed: float, over: float = 0.016, sides: int = 34):
    """kestrel_snow.snow_cap for a round top (a barrel, a drum, a post): the rim wanders, hangs over and sags in places, has slid back in
    others and shows two layers; it is thin at the rim and nowhere higher than about half the top is wide."""
    depth = min(depth, 0.95 * radius)
    # From the middle out: (share of the rim's radius, share of the height), then under the rim and back onto the top.
    rows = [(0.0, 1.0), (0.22, 1.02), (0.44, 0.97), (0.64, 0.84), (0.80, 0.66), (0.91, 0.47), (0.975, 0.34), (1.0, 0.24), (1.035, 0.16), (1.03, 0.05), (0.93, 0.0)]
    lee = math.tau * (0.5 + 0.5 * wild(seed, 1.0, 2.0))

    def point(u: float, v: float):
        q = math.tau * u
        c, s = math.cos(q), math.sin(q)
        share, up = rows[round(v * (len(rows) - 1))]
        edge = wild(c * 1.7, s * 1.7, seed) + 0.45 * wild(c * 5.0, s * 5.0, seed + 1)
        hang = over * (0.5 + 1.6 * edge) - 0.16 * radius * max(0.0, wild(c * 1.3, s * 1.3, seed + 2) - 0.12) / 0.4
        rim = radius + hang
        r = share * rim if share > 0.6 else share * radius
        if v == 1.0:
            r = min(radius - 0.006, rim - 0.03)
        lump = 1 + 0.30 * wild(c * share * 1.6 + 3, s * share * 1.6, seed + 3) + 0.10 * wild(c * share * 6, s * share * 6, seed + 4) + 0.16 * share * math.cos(q - lee)
        h = depth * up * lump
        if share >= 1.0:
            h -= 0.55 * max(0.0, hang) + 0.10 * depth * max(0.0, edge)
        return (x + c * r, y + h - 0.003, z + s * r)

    b.sheet(point, sides, len(rows) - 1, SNOW, facing=(0, 1, 0))


def snow_foot(b: Builder, x: float, z: float, radius: float = 0.34, height: float = 0.17, y: float = 0.0):
    """What the wind leaves round a post: a low drift on its lee side and a hollow at the wood, running out into the ground."""
    seed = x * 3.1 + z * 1.7
    lee = math.tau * (0.5 + 0.5 * wild(x, z, 3.0))
    rings = [(0.05, 0.34), (0.18, 0.42), (0.32, 0.50), (0.48, 0.36), (0.66, 0.17), (0.84, 0.045), (1.02, -0.012), (1.16, -0.09)]

    def point(u: float, v: float):
        a = math.tau * u
        t, share = rings[round(v * (len(rings) - 1))]
        reach = radius * (0.95 + 0.20 * math.cos(a - lee) + 0.30 * wild(math.cos(a) * 0.9, math.sin(a) * 0.9, seed))
        r = t * reach
        up = height * share * (1 + (0.55 * math.cos(a - lee) + 0.5 * wild(math.cos(a) * 1.4 + t, math.sin(a) * 1.4, seed + 1)) * (1 if share > 0 else 0))
        return (x + r * math.cos(a), y + up, z + r * math.sin(a))

    b.sheet(point, 16, len(rings) - 1, SNOW, facing=(0, 1, 0))


def snow_drift(b: Builder, x: float, z: float, ix: int, iz: int, reach: float, height: float, seed: float, cells: int = 11):
    """What the wind blows into the inner corner of two walls at (x, z): highest in the corner, falling away softly. It
    covers the place where the two walls' banks would cross. `ix`, `iz`: the directions (1 or -1) out of the corner."""
    def point(u: float, v: float):
        dx, dz = reach * 1.12 * u**1.25, reach * 1.12 * v**1.25
        far = (dx**2.4 + dz**2.4) ** (1 / 2.4) * (1 + 0.16 * wild(dx / 0.9, dz / 0.9, seed)) / reach
        up = height * (1 - smooth01(far)) * (1 + 0.14 * wild(dx / 0.45, dz / 0.45, seed + 1))  # level in the corner: no point stands there
        return (x + ix * (dx - 0.03), y_out(up, far), z + iz * (dz - 0.03))

    def y_out(up: float, far: float) -> float:
        return up - 0.012 * min(1.0, far) - 0.10 * max(0.0, far - 1.0)

    b.sheet(point, cells, cells, SNOW, facing=(0, 1, 0))


def snow_roof(b: Builder, roof, depth: float, seed: float, over: float = 0.07, holes=(), nz: int = 26, ns: int = 34, bare: float = 0.0, held: float = 0.0, relief: float = 1.0):
    """The winter's snow on a roof, about `depth` deep at mid-slope.

    Its rim wanders: over the eave it hangs out up to 15 cm and sags, elsewhere it has pulled back and shows the shingles; along the
    rakes the wind has cut it lower. Where it broke, two layers show. `holes` are (x, z, radius) melt rings round chimneys, `bare`
    metres below the ridge of an iron roof are free of it. With `held` of 1 it has nowhere slid back from the eave. `relief`: how
    much the wind has shaped it, for a large plain roof. `nz` by `ns` cells cover the inside; the rim has its own.
    """
    two = len(roof.sides) == 2
    inner = max(4, round(ns / 2 if two else ns))

    def back(side: int, z: float) -> float:  # 0 where it hangs over the eave, 1 where it has pulled back
        return (1 - held) * smooth01((wild(z / 2.4, side * 5.0, seed + 9) - 0.10) / 0.22)

    def eave(side: int, z: float) -> float:
        p = back(side, z)
        hang = 0.055 + 0.13 * wild(z / 1.1, side * 3.0, seed + 5) + 0.05 * wild(z / 0.33, side, seed + 6)
        gone = 0.27 + 0.30 * wild(z / 0.9, side, seed + 7) + 0.09 * wild(z / 0.30, side, seed + 8)
        return roof.length + min(0.16, max(-0.55, hang * (1 - p) - gone * p))

    def rake(end: int, s: float) -> float:
        cut = smooth01((wild(s / 1.9, end * 4.0, seed + 11) - 0.12) / 0.25)
        o = 0.012 + 0.09 * wild(s / 0.95, end * 2.0, seed + 12) + 0.045 * wild(s / 0.27, end, seed + 13) - 0.13 * cut
        return (roof.z1 if end > 0 else roof.z0) + end * min(0.085, max(-0.24, o))

    def full(side: int, s: float, z: float) -> float:
        x = side * s
        t = depth * (0.88 + relief * (0.34 * wild(x / 2.1, z / 2.1, seed) + 0.17 * wild(x / 0.75, z / 0.75, seed + 1)) + 0.06 * wild(x / 0.24, z / 0.24, seed + 2))
        if bare:
            t *= smooth01((s - bare * (1 + 0.42 * wild(z / 1.2, side * 3.0, seed + 3)) - 0.24 * wild(z / 0.45, s / 0.45, seed + 4)) / 0.75)
        if not two:
            t *= 0.35 + 0.65 * smooth01(s / 0.5)
        for hx, hz, r in holes:
            if (hx >= 0) == (side > 0):
                near = math.hypot(s * math.cos(roof.pitch) - abs(hx), z - hz) + 0.22 * r * wild(z * 1.6, s * 1.6, seed)
                below = 0.55 * r if s * math.cos(roof.pitch) > abs(hx) and abs(z - hz) < r else 0.0  # the melt water runs down the roof
                t *= 0.12 * smooth01((near - 0.66 * r) / (0.2 * r)) + 0.88 * smooth01((near - below - 0.85 * r) / (1.5 * r))
        return max(0.012, t)

    # The rim from inside to outside: (metres inside the edge, share of the rim's height). A round shoulder, the ledge between two
    # layers, the lower layer's nose, and back under it onto the roof.
    RIM = ((0.17, 1.0), (0.075, 0.94), (0.018, 0.72), (-0.004, 0.52), (-0.045, 0.44), (-0.062, 0.20), (0.030, 0.0))

    def places(cells: int, both: bool):
        """Along one direction: ('in', share) for inside cells and ('rim', index) for the rim at each end."""
        inside = [("in", (k + 1) / (cells + 1), 0) for k in range(cells)]
        low = [("rim", k, -1) for k in reversed(range(len(RIM)))]
        high = [("rim", k, 1) for k in range(len(RIM))]
        return (low if both else [("top", 0, 0)]) + inside + high

    rows = places(nz, True)
    if two:
        half = [("in", (k + 1) / (inner + 1), 1) for k in range(inner)] + [("rim", k, 1) for k in range(len(RIM))]
        columns = [(kind, k, -1) for kind, k, _ in reversed(half)] + [("ridge", 0, 1)] + half
    else:
        columns = [("ridge", 0, 1)] + [("in", (k + 1) / (inner + 1), 1) for k in range(inner)] + [("rim", k, 1) for k in range(len(RIM))]

    def point(u: float, v: float):
        kind, k, side = columns[round(v * (len(columns) - 1))]
        row, r, end = rows[round(u * (len(rows) - 1))]
        z_mid = roof.z0 + (roof.z1 - roof.z0) * (r if row == "in" else (1.0 if end > 0 else 0.0))
        s_mid = roof.length * (k if kind == "in" else 1.0 if kind == "rim" else 0.0)
        edge = eave(side, z_mid)
        if kind == "rim":
            away, share_s = RIM[k]
            s = edge - away * (1 + 0.5 * wild(z_mid / 0.21, k, seed + 21) if away < 0 else 1.0)
        else:
            s, share_s = (edge - RIM[0][0]) * (k if kind == "in" else 0.0), 1.0
        low, high = rake(-1, s_mid), rake(1, s_mid)
        if row == "rim":
            away, share_z = RIM[r]
            z = (high - away) if end > 0 else (low + away)
        else:
            z, share_z = low + RIM[0][0] + (high - low - 2 * RIM[0][0]) * r, 1.0
        # Towards every rim the snow is lower; over the eave less so than along the rakes, and least where it has pulled back.
        at_eave = 0.62 + 0.34 * wild(z_mid / 0.8, side, seed + 15) - 0.34 * back(side, z_mid)
        at_rake = 0.46 + 0.34 * wild(s_mid / 0.8, end, seed + 16)
        from_eave, from_rake = max(0.0, edge - s), max(0.0, min(z - low, high - z))
        ground = (at_eave + (1 - at_eave) * math.sin(math.pi / 2 * min(1.0, from_eave / 0.75))) * (at_rake + (1 - at_rake) * math.sin(math.pi / 2 * min(1.0, from_rake / 0.60)))
        t = full(side, max(0.0, s), z) * ground * share_s * share_z
        lift, hidden = 0.018 + t, 0.0
        if (bare or holes) and t < 0.05 and share_s * share_z > 0:
            hidden = 1 - smooth01(t / 0.045) if bare else 0.0
            lift += (0.009 - lift) * hidden  # between the boards and the iron, never through the boards
            z += (min(roof.z1 - 0.04, max(roof.z0 + 0.04, z)) - z) * hidden
        x, y, _ = roof.at(side, s, z, lift)
        beyond = max(0.0, s - roof.length)
        y -= 0.55 * beyond + (0.03 * max(0.0, wild(z_mid / 0.3, 1.0, seed + 17)) if beyond > 0 else 0.0)  # what hangs out sags
        y -= 0.35 * max(0.0, z - roof.z1, roof.z0 - z)
        ridge = smooth01(1 - s / 0.60) if two else 0.0  # the ridge is buried and round
        # At the gable the snow is thinner than the dip: there it may only sink by a share of itself, or the ridge boards look out.
        y += (1 - hidden) * max(-0.7 * t, -0.05 * ridge * ridge + 0.05 * ridge * wild(z / 0.9, 0.3, seed + 18))
        return (x if kind != "ridge" else 0.0 if two else x, y, z)

    b.sheet(point, len(rows) - 1, len(columns) - 1, SNOW, facing=(0, 1, 0))
