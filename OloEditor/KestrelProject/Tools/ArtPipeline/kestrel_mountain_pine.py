"""The mountain pine of the tree line (#2166): a broad bush of many low stems that all turn up into candles, close enough that one sees no stem from outside.
No Blender: numpy and Pillow. The needles are kestrel_needles', the wood is kestrel_larch's.

The bush is a few domes grown into one another. Candles stand on their common surface, most of them upright, those at the rim leaning out. Under snow the same
domes carry a cover from which some candles look out.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

import kestrel_larch as larch
import kestrel_needles as needles
from kestrel_conifer import UP, Mesh, Patch, _unit, _uv

def smooth01(t: float) -> float:
    t = min(1.0, max(0.0, t))
    return t * t * (3 - 2 * t)


def wild(x: float, z: float, seed: float) -> float:
    """A smooth uneven field about -1 .. 1, the same on every machine. (kestrel_snow has one like it, but needs Blender.)"""
    return (math.sin(1.7 * x + 0.9 * z + seed * 1.31) + 0.7 * math.sin(-1.1 * x + 2.3 * z + seed * 2.17) + 0.5 * math.sin(3.1 * x - 1.9 * z + seed * 0.73) + 0.35 * math.sin(4.3 * x + 3.7 * z + seed * 3.7)) / 2.0


# Needles in pairs, stiff, as long as a finger's end joints, held for years: a shoot is a thick brush.
STYLE = needles.NeedleStyle(needle=0.056, needle_width=0.0019, per_metre=1500, spread=62, old=(0.040, 0.062, 0.020), young=(0.165, 0.222, 0.056), wood=(0.110, 0.075, 0.052))
BUD, CONE, SNOW = (0.420, 0.150, 0.060), (0.110, 0.058, 0.036), larch.SNOW


def _lump(strokes, at, wide: float, color, normal=(0.4, 0, 0.8), long: float = 1.0, turn: float = 0.0):
    """Something round, `long` times as long as wide: short broad strokes turned about one another."""
    side, axis = wide * 0.76, np.array([math.cos(turn), math.sin(turn), 0])
    for k in range(4):
        a = k * math.pi / 8
        d = np.array([math.cos(a), math.sin(a), 0]) * side / 2
        for off in ((-0.5, 0.5) if long > 1.15 else (0.0,)):
            c = np.asarray(at, float) + axis * wide * (long - 1) * off
            strokes.add([c - d], [c + d], side, color, normal, 0)


def _bud(strokes, tip, along, rng):
    along = needles._unit(np.asarray(along, float))
    tone, long = np.array(BUD) * rng.uniform(0.7, 1.3), rng.uniform(0.014, 0.022)
    for a, b, w in ((-0.15, 0.45, 0.0080), (0.35, 0.75, 0.0058), (0.65, 1.0, 0.0034)):
        strokes.add([tip + along * long * a + [0, 0, 0.02]], [tip + along * long * b + [0, 0, 0.02]], w, tone, (0.3, 0, 0.8), 0)


def _cone(strokes, at, rng):
    tone, turn = np.array(CONE) * rng.uniform(0.8, 1.3), rng.uniform(-0.6, 0.6)
    _lump(strokes, at, 0.026, tone, (0, 0, 1), 1.45, turn)
    for _ in range(9):  # its scales catch the light
        p = np.asarray(at, float) + [rng.normal(0, 0.009), rng.normal(0, 0.007), 0.01]
        strokes.add([p], [p + [0.003, rng.uniform(-0.002, 0.002), 0]], 0.0035, tone * 2.1, (0.2, 0.3, 0.8), 0)


def _brush(s, path, radius: float, rng, age: float, start: float):
    """A shoot: needles all round it that leave it steeply and bend forward, dark at their foot and light at their end; the last ones close over the bud."""
    seg = np.diff(path, axis=0)
    s.add(path[:-1], path[1:], 2 * radius * np.linspace(1, 0.6, len(seg)), np.array(STYLE.wood) * rng.uniform(0.8, 1.15), (0, 0, 1), 0)
    long = np.linalg.norm(seg, axis=1).sum()
    many, tuft = int(long * (1 - start) * STYLE.per_metre), 70
    at = np.concatenate([rng.uniform(start, 1.0, many), np.full(tuft, 0.999)])
    i = np.minimum((at * len(seg)).astype(int), len(seg) - 1)
    foot, along = path[i] + seg[i] * (at * len(seg) - i)[:, None], needles._unit(seg[i])
    side = needles._unit(np.cross(along, [[0.0, 0.0, 1.0]]))
    up = np.cross(side, along)
    phi = rng.uniform(0, math.tau, len(at))[:, None]
    round_ = side * np.cos(phi) + up * np.sin(phi)
    lean = np.radians(STYLE.spread * rng.uniform(0.75, 1.15, len(at)))
    lean[many:] = np.radians(rng.uniform(4, 58, tuft))
    needle = STYLE.needle * rng.uniform(0.8, 1.15, len(at))
    needle *= 1 - 0.45 * np.clip((at - 0.72) / 0.28, 0, 1) * rng.uniform(0.35, 1.3, len(at))  # the youngest are the shortest: a round tip, no shaving brush
    needle = needle[:, None]
    knee = foot + (along * np.cos(lean)[:, None] + round_ * np.sin(lean)[:, None]) * needle * 0.5
    lean = lean * 0.55
    tip = knee + (along * np.cos(lean)[:, None] + round_ * np.sin(lean)[:, None]) * needle * 0.5
    light = np.clip((1 - age) * (0.45 + 0.55 * at), 0, 1)[:, None]
    tone = (np.array(STYLE.old) * (1 - light) + np.array(STYLE.young) * light) * rng.uniform(0.78, 1.22, (len(at), 1)) * (0.85 + 0.25 * np.clip(round_[:, 2:3], -0.8, 1))
    normal = needles._unit(round_ + [0, 0, 0.5])
    s.add(foot, knee, STYLE.needle_width, tone * 0.62, normal, 1)
    s.add(knee, tip, STYLE.needle_width, tone * 1.12, normal, 1)


def candle(rng, length: float, width: float, snow: bool, cone: bool) -> needles.Strokes:
    """One shoot seen from beside, growing along x. One to a card: several on one run together into a leaf."""
    s = needles.Strokes()
    path = needles._curve((0, 0, 0), (1, rng.uniform(-0.08, 0.08), 0), length - 0.060, rng, steps=10, wobble=0.03)
    _brush(s, path, 0.0040, rng, rng.uniform(0.0, 0.55), 0.13)
    if rng.random() < 0.6:
        _bud(s, path[-1], path[-1] - path[-2], rng)
    if cone:
        _cone(s, path[4] + np.array([0, rng.choice((-1, 1)) * 0.020, 0.04]), rng)
    if snow:  # a pad on the end, a smaller one behind it
        for f, many, wide in ((rng.uniform(0.85, 0.99), 9, 0.015), (rng.uniform(0.35, 0.60), 3, 0.009)):
            at = path[int(f * 10)] + [0, 0, 0.06]
            for _ in range(many):
                p = at + [rng.normal(0, 0.016), rng.normal(0, wide), rng.uniform(0, 0.02)]
                _lump(s, p, rng.uniform(0.018, 0.036), np.array(SNOW) * rng.uniform(0.96, 1.02), (0.6, 0, 0.7), rng.uniform(1.0, 1.7), rng.normal(0, 0.6))
    return s


def rosette(rng, size: float, snow: bool) -> needles.Strokes:
    """The same end seen from above: needles standing out all round, the bud in the middle. Origin in the picture's middle."""
    s = needles.Strokes()
    centres = [(0.0, 0.0, 0.06)]
    for x, y, z in centres[::-1]:
        for ring, (many, lean, tone) in enumerate(((110, 0.95, 0.10), (90, 0.75, 0.40), (50, 0.45, 0.70))):
            a = rng.uniform(0, math.tau, many)
            long = STYLE.needle * rng.uniform(0.85, 1.25, many) * lean
            base = np.stack([x + np.cos(a) * 0.004, y + np.sin(a) * 0.004, np.full(many, z + 0.012 * ring)], -1)
            tip = base + np.stack([np.cos(a) * long, np.sin(a) * long, np.full(many, 0.012)], -1)
            color = (np.array(STYLE.old) * (1 - tone) + np.array(STYLE.young) * tone) * rng.uniform(0.75, 1.25, (many, 1))
            s.add(base, tip, STYLE.needle_width, color, needles._unit(np.stack([np.cos(a) * 0.5, np.sin(a) * 0.5, np.ones(many)], -1)), 1)
        _lump(s, (x, y, z + 0.05), 0.0095, np.array(BUD), (0, 0, 1))
        if snow:
            for _ in range(26):
                p = np.array([x, y, z + 0.06]) + [rng.normal(0, 0.019), rng.normal(0, 0.019), 0]
                _lump(s, p, rng.uniform(0.012, 0.032), np.array(SNOW) * rng.uniform(0.94, 1.03), (0, 0, 1), rng.uniform(1.0, 1.6), rng.uniform(0, 3))
    return s


# --- the bush -----------------------------------------------------------------------------------


@dataclass(frozen=True)
class Bush:
    height: float  # metres; the mesh is written at unit height
    reach: float  # how far its domes' middles stand from its own
    domes: int
    dome: tuple[float, float]  # their radii
    flat: float  # height of a dome at the rim of the bush, as a share of the highest
    candles: int
    length: tuple[float, float]  # of a candle
    seed: int
    stems: int = 16


def domes(bush: Bush) -> np.ndarray:
    """Rows of (x, z, radius, height)."""
    rng = np.random.default_rng(bush.seed)
    out = [(0.0, 0.0, bush.dome[1] * 0.9, bush.height)]
    for k in range(bush.domes - 1):
        a = k * 2.39996 + rng.normal(0, 0.3)
        far = bush.reach * math.sqrt((k + 0.8) / (bush.domes - 1)) * rng.uniform(0.85, 1.12)
        out.append((math.cos(a) * far, math.sin(a) * far, rng.uniform(*bush.dome), bush.height * (1 - (1 - bush.flat) * (far / bush.reach) ** 2) * rng.uniform(0.80, 1.0)))
    return np.array(out)


def top(bush: Bush, D: np.ndarray, x: float, z: float) -> float:
    """The bush's surface over a point of the ground, 0 outside: a soft greatest of its domes, uneven."""
    d = np.hypot(D[:, 0] - x, D[:, 1] - z) / D[:, 2]
    h = np.where(d < 1, D[:, 3] * np.sqrt(np.clip(1 - np.clip(d, 0, 1) ** 4.0, 0, 1)), 0)
    return float(h.max() * (1 + 0.10 * wild(x * 2.1, z * 2.1, bush.seed)))


def surface(bush: Bush, D: np.ndarray, count: int, rng, low: float = 0.13):
    """`count` places evenly over the bush, each with its outward direction."""
    pool = []
    for i, (cx, cz, r, h) in enumerate(D):
        many = int(count * 5.0 * (r * (r + h)) / sum(q[2] * (q[2] + q[3]) for q in D))  # most fall inside a neighbour
        for k in range(many):
            v = (k + 0.5) / many
            a, y = k * 2.39996 + i, 1 - v**0.85 * (1 - low)
            flat = math.sqrt(max(0.0, 1 - y**2.0)) ** (2 / 4.0)
            p = np.array([cx + math.cos(a) * r * flat, y * h, cz + math.sin(a) * r * flat])
            d = np.hypot(D[:, 0] - p[0], D[:, 1] - p[2]) / D[:, 2]
            others = np.where(d < 1, D[:, 3] * np.sqrt(np.clip(1 - np.clip(d, 0, 1) ** 4.0, 0, 1)), 0)
            others[i] = 0
            if others.max() > p[1] + 0.05:
                continue
            n = _unit(np.array([math.cos(a) * flat / r, y / h * 1.0, math.sin(a) * flat / r]))
            pool.append((p, n))
    rng.shuffle(pool)
    assert len(pool) >= count, f"only {len(pool)} places"
    at, free, taken = np.array([p for p, _ in pool]), np.ones(len(pool), bool), []
    gap = 1.3 * math.sqrt(sum(2 * math.pi * q[2] * q[3] for q in D) / count)
    while len(taken) < count:  # evenly spaced: by chance alone they leave holes; the gap shrinks until all have found a place
        for i in range(len(pool)):
            if free[i] and len(taken) < count and (not taken or np.min(np.sum((at[taken] - at[i]) ** 2, -1)) > gap * gap):
                taken.append(i)
                free[i] = False
        gap *= 0.88
    rng.shuffle(taken)
    return [pool[i] for i in taken]


def add_candle(mesh: Mesh, foot, direction, length: float, patch: Patch, size: int, material: str, out, sheets: int, roll: float, shade: float = 1.0):
    """Upright sheets through a branch's end, turned about it."""
    half = patch.width * length / patch.length / 2
    a = _unit(np.cross(direction, UP if abs(direction[1]) < 0.95 else np.array([1.0, 0, 0])))
    b = np.cross(direction, a)
    for k in range(sheets):
        t = roll + k * math.pi / sheets
        across, rows = a * math.cos(t) + b * math.sin(t), []
        for u in (0.0, 1.0):
            p = foot + direction * (length * u)
            n = out * 0.75 + UP * (0.45 + 0.60 * u * shade)
            rows.append([mesh.vertex(p + across * (w * half), n + across * (0.8 * w), _uv(patch, size, u, 0.5 - w / 2)) for w in (-1.0, 1.0)])
        corners = [rows[0][0], rows[1][0], rows[1][1], rows[0][1]]  # front side outward: a renderer turns the normals of a back side round, and it goes dark
        mesh.quad(material, *(corners if np.dot(np.cross(direction, across), out) > 0 else corners[::-1]))


def add_rosette(mesh: Mesh, at, direction, wide: float, patch: Patch, size: int, material: str, roll: float, out):
    a = _unit(np.cross(direction, np.array([1.0, 0.0, 0.2])))
    b = np.cross(direction, a)
    c, s = math.cos(roll) * wide / 2, math.sin(roll) * wide / 2
    e, f = a * c + b * s, b * c - a * s
    v = [mesh.vertex(at + e * x + f * y, out * 0.75 + UP * 0.6, _uv(patch, size, (x + 1) / 2, (y + 1) / 2)) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    mesh.quad(material, *(v if np.dot(np.cross(e, f), out) > 0 else v[::-1]))


def grow(mesh: Mesh, bush: Bush, candles: list[Patch], rosettes: list[Patch], limb: Patch, size: int, green: str, bark: str, near: bool, share: float = 1.0, buried: float = 0.0):
    """The bush. `share` of its candles are drawn; `buried`: how far they are sunk, under snow."""
    rng = np.random.default_rng(bush.seed + 1)
    D = domes(bush)
    count = int(bush.candles * (1.0 if near else 0.34))
    big = 1.0 if near else 1.62
    for k, (p, n) in enumerate(surface(bush, D, count, rng)):
        if share < 1 and wild(p[0] * 1.7, p[2] * 1.7, bush.seed + 23) + rng.normal(0, 0.55) < 1.25 - 2.2 * share:  # they look out in groups
            continue
        low = 1 - min(p[1] / bush.height, 1)
        d = _unit(n * (0.50 + 0.65 * low) + UP * (0.95 - 0.50 * low) + rng.normal(0, 0.20, 3))
        long = rng.uniform(*bush.length) * big
        inner = share >= 1 and k % 7 in (0, 3)  # a layer further in, so that no daylight comes through
        tip = p * (1 + 0.05 * rng.normal(0, 1)) - UP * buried * rng.uniform(0.5, 1.2)
        if inner:
            tip, long = tip * [0.82, 0.80, 0.82], long * 1.7  # big ones: nobody sees more of them than their dark
        if share < 1 and not 0.10 < tip[1] - cover_height(bush, D, tip[0], tip[2]) < 0.45:  # only whole ends look out, no fragments
            continue
        out = _unit(np.array([n[0], n[1] * 0.5 + 0.15, n[2]]))
        turn = rng.uniform(0, math.tau)
        a = _unit(np.cross(d, UP if abs(d[1]) < 0.95 else np.array([1.0, 0, 0])))
        b = np.cross(d, a)
        for m in range(3 if near else 2):  # a branch's end: one shoot goes on, the others leave it below and turn up beside it
            t = turn + m * 2.4
            e = d if m == 0 else _unit(d + (a * math.cos(t) + b * math.sin(t)) * rng.uniform(0.55, 0.95) + UP * 0.25)
            wide = long * (1.0 if m == 0 else rng.uniform(0.58, 0.95))
            foot = tip - d * long * (0.95 if m == 0 else rng.uniform(0.95, 1.25))
            foot[1] = max(foot[1], -0.030 * bush.height)
            end = foot + e * wide
            if share < 1 and end[1] < cover_height(bush, D, end[0], end[2]) + 0.07:
                continue
            add_candle(mesh, foot, e, wide, candles[rng.integers(len(candles))], size, green, out, 2, rng.uniform(0, math.pi))
            if m == k % 3 and not inner:
                add_rosette(mesh, foot + e * wide * 0.80, e, 0.115 * big * wide / bush.length[1], rosettes[rng.integers(len(rosettes))], size, green, rng.uniform(0, math.tau), out)
    for k in range(bush.stems if near else bush.stems // 3):  # what one sees of the wood: low stems that creep out and turn up
        a = k * 2.39996 + rng.normal(0, 0.2)
        dome = D[k % len(D)]
        far = math.hypot(dome[0] + math.cos(a) * dome[2] * 0.75, dome[1] + math.sin(a) * dome[2] * 0.75)
        heading = math.atan2(dome[1] + math.sin(a) * dome[2] * 0.75, dome[0] + math.cos(a) * dome[2] * 0.75)
        start = np.array([rng.normal(0, 0.12), -0.025, rng.normal(0, 0.12)])
        path = larch.swing(rng, start, heading, max(far, 0.5) * 1.25, 14, 4, 62, 13, 9)
        larch.add_limb(mesh, path[:: 1 if near else 4], rng.uniform(0.030, 0.055), limb, size, bark, 4 if near else 3, end=0.35)


def pads(mesh: Mesh, bush: Bush, many: int, wide: tuple[float, float], patches: list[Patch], size: int, material: str):
    """Snow on the shoots' ends, a little domed, needles looking out at the rim: many small ones, most of them on the upper side."""
    rng = np.random.default_rng(bush.seed + 2)
    D, done = domes(bush), 0
    for p, n in surface(bush, D, many * 2, rng):
        if done == many or rng.random() > n[1] + 0.25:
            continue
        done += 1
        w, turn, patch = rng.uniform(*wide) / 2 * rng.uniform(0.7, 1.1), rng.uniform(0, math.tau), patches[rng.integers(len(patches))]
        up = _unit(UP + 0.55 * n + rng.normal(0, 0.12, 3))
        a = _unit(np.cross(up, np.array([math.cos(turn), 0.0, math.sin(turn)])))
        b = np.cross(a, up)
        at = p + up * 0.03
        middle = mesh.vertex(at + up * w * 0.62, UP + n * 0.3, _uv(patch, size, 0.5, 0.5))
        rim = [mesh.vertex(at + (a * x + b * y * 0.8) * w - up * w * 0.42 * rng.uniform(0.6, 1.3), UP + n * 0.3 + (a * x + b * y) * 0.5, _uv(patch, size, (x + 1) / 2, (y + 1) / 2)) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        for k in range(4):
            mesh.triangle(material, middle, *((rim[k], rim[(k + 1) % 4]) if np.dot(np.cross(a, b), up) > 0 else (rim[(k + 1) % 4], rim[k])))


def cover_height(bush: Bush, D, x: float, z: float, depth: float = 0.16) -> float:
    soft = np.mean([top(bush, D, x + dx, z + dz) for dx, dz in ((0, 0), (0.22, 0), (-0.22, 0), (0, 0.22), (0, -0.22), (0.40, 0.40), (-0.40, 0.40), (0.40, -0.40), (-0.40, -0.40), (0.72, 0), (-0.72, 0), (0, 0.72), (0, -0.72))])
    return soft + depth * smooth01(soft / 0.35) * (1 + 0.5 * wild(x * 0.9, z * 0.9, bush.seed + 5)) + 0.03 * wild(x * 3.1, z * 3.1, bush.seed + 6)


def cover(mesh: Mesh, bush: Bush, patch: Patch, size: int, material: str, near: bool, depth: float = 0.16):
    """A winter's snow over the whole bush: its domes under one soft cover that hangs over at the rim and runs out on the ground."""
    D, rows = domes(bush), []
    rim = (np.hypot(D[:, 0], D[:, 1]) + D[:, 2]).max() * 1.05
    rings, sides = (15, 40) if near else (7, 18)

    def height(x, z):
        return cover_height(bush, D, x, z, depth)

    def reach(a):  # how far out the bush goes this way
        r = rim
        while r > 0.2 and top(bush, D, math.cos(a) * r, math.sin(a) * r) < 0.05:
            r -= 0.05
        return r + 0.85

    far = [reach(k * math.tau / sides) for k in range(sides)]
    far = [(far[k - 1] + 2 * far[k] + far[(k + 1) % sides]) / 4 for k in range(sides)]
    points = []
    for i in range(rings + 1):
        f = (i / rings) ** 0.85
        points.append([(math.cos(k * math.tau / sides) * far[k % sides] * f, math.sin(k * math.tau / sides) * far[k % sides] * f) for k in range(sides + 1)])
    for i, ring in enumerate(points):
        row = []
        for k, (x, z) in enumerate(ring):
            k_ = k % sides
            x, z = ring[k_]
            y = height(x, z) if i < rings else -0.040 * bush.height
            e = 0.06
            n = np.array([height(x - e, z) - height(x + e, z), 2 * e, height(x, z - e) - height(x, z + e)])
            row.append(mesh.vertex((x, y, z), n, _uv(patch, size, 0.02 + 0.96 * abs((k / sides * 4) % 2 - 1), 0.02 + 0.96 * i / rings)))
        rows.append(row)
    for a, b in zip(rows, rows[1:]):
        for k in range(sides):
            mesh.quad(material, a[k], a[k + 1], b[k + 1], b[k])
