"""The stone pine of the tree line (#2166): a dense blunt crown of rounded clumps, each a handful of long-needled brushes that turn up, with dark between them.
No Blender: numpy and Pillow. The brush is the mountain pine's with longer needles, the wood the larch's.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace

import numpy as np

import kestrel_larch as larch
import kestrel_mountain_pine as pine
import kestrel_needles as needles
from kestrel_conifer import UP, Mesh, Patch, TreeShape, _unit, trunk_axis

# Needles in fives, 5 to 9 cm, slender, bluish: a shoot is a brush as thick as a forearm.
STYLE = needles.NeedleStyle(needle=0.078, needle_width=0.0015, per_metre=1650, spread=60, old=(0.034, 0.066, 0.030), young=(0.130, 0.205, 0.078), wood=(0.120, 0.095, 0.070))


def brush(rng, length: float, width: float) -> needles.Strokes:
    """One shoot from beside, growing along x."""
    s = needles.Strokes()
    path = needles._curve((0, 0, 0), (1, rng.uniform(-0.1, 0.1), 0), length - 0.082, rng, steps=10, wobble=0.04)
    pine.brush(s, path, 0.0055, rng, rng.uniform(0.0, 0.5), 0.16, STYLE, 110)
    return s


def clump(rng, length: float, width: float, shoots: int) -> needles.Strokes:
    """The end of a bough from beside: a few brushes that leave it one after the other and all turn up (along x), with gaps between them."""
    s, room = needles.Strokes(), width - 0.17
    order = []
    for k in range(shoots):
        y = room * ((k + 0.5) / shoots - 0.5) * 1.1 + rng.normal(0, 0.012)
        high = (length - 0.085) * (1 - 0.32 * abs(2 * y / room) ** 1.5) * rng.uniform(0.88, 1.0)
        t = np.linspace(0, 1, 11)[:, None]
        foot, knee, tip = np.array([0.0, 0, 0]), np.array([high * 0.36, y * 0.95, 0]), np.array([high, y * 1.04, rng.uniform(-0.05, 0.05)])
        order.append((rng.uniform(-0.06, 0.06), (1 - t) ** 2 * foot + 2 * t * (1 - t) * knee + t**2 * tip))
    for z, path in sorted(order, key=lambda o: o[0]):
        path[:, 2] += z * np.linspace(0, 1, 11)
        pine.brush(s, path, 0.0065, rng, float(np.clip(0.3 - 4 * z, 0, 0.7)), 0.42, STYLE, 100)
    return s


def spray(rng, length: float, width: float) -> needles.Strokes:
    """A whole rounded clump of an old tree from beside: brushes in three rows, one behind the other, those in front lower."""
    s, room = needles.Strokes(), width - 0.18
    for many, high, z, age in ((rng.integers(2, 5), 1.0, -0.10, 0.75), (rng.integers(3, 6), rng.uniform(0.74, 0.90), 0.0, 0.40), (rng.integers(1, 4), rng.uniform(0.45, 0.68), 0.10, 0.10)):
        for k in range(many):
            y = room * ((k + 0.5) / many - 0.5) * 1.08 + rng.normal(0, 0.045)
            y = float(np.clip(y, -room / 2, room / 2))
            top = (length - 0.09) * high * (1 - 0.30 * abs(2 * y / room) ** 2) * rng.uniform(0.70, 1.0)
            t = np.linspace(0, 1, 11)[:, None]
            foot, knee, tip = np.array([0.0, 0, 0]), np.array([top * 0.35, y * 0.9, z]), np.array([top, y * 1.03, z + rng.uniform(-0.03, 0.03)])
            pine.brush(s, (1 - t) ** 2 * foot + 2 * t * (1 - t) * knee + t**2 * tip, 0.0075, rng, age, 1 - min(0.30 / top, 0.75), STYLE, 90)
    return s


def star(rng, size: float) -> needles.Strokes:
    """A shoot from above."""
    s = needles.Strokes()
    for ring, (many, lean, tone) in enumerate(((120, 1.0, 0.10), (110, 0.8, 0.45), (70, 0.5, 0.8))):
        a = rng.uniform(0, math.tau, many)
        long = STYLE.needle * 0.86 * rng.uniform(0.8, 1.1, many) * lean
        d = np.stack([np.cos(a), np.sin(a), np.zeros(many)], -1)
        color = (np.array(STYLE.old) * (1 - tone) + np.array(STYLE.young) * tone) * rng.uniform(0.75, 1.25, (many, 1))
        s.add(d * 0.004 + [0, 0, 0.012 * ring], d * long[:, None] + [0, 0, 0.012 * ring + 0.01], STYLE.needle_width, color, needles._unit(d * 0.5 + [0, 0, 1]), 1)
    return s


@dataclass(frozen=True)
class Crown:
    shape: TreeShape
    wide: float  # greatest radius of the crown
    low: float  # where it begins
    belly: float  # height of its widest place, as a share of the crown
    blunt: float  # 1: a cone's top, 0: a dome
    boughs: int
    clump: tuple[float, float]  # radius of a bough's rounded end
    cards: int  # on each
    open_: float = 0.0  # share of the boughs that are missing
    full: bool = True  # an old tree's closed clumps


def reach(c: Crown, y: float) -> float:
    t = (y - c.low) / (c.shape.height - c.low)
    if t <= c.belly:
        return c.wide * (0.55 + 0.45 * math.sin(math.pi / 2 * max(t, 0) / c.belly))
    u = (t - c.belly) / (1 - c.belly)
    return c.wide * ((1 - c.blunt) * math.sqrt(max(0.0, 1 - u**2.2)) + c.blunt * (1 - u) ** 0.8)


def boughs(c: Crown, rng):
    """(middle of the rounded end, its radius, direction outward) of each bough, evenly over the crown."""
    ys = np.linspace(c.low + 0.1, c.shape.height, 200)
    weight = np.cumsum([reach(c, y) + 0.12 * c.wide for y in ys])
    out = []
    for k in range(c.boughs):
        y = float(np.interp((k + 0.5) / c.boughs * weight[-1], weight, ys))
        if rng.random() < c.open_:
            continue
        a, t = k * 2.39996 + rng.normal(0, 0.20), (y - c.low) / (c.shape.height - c.low)
        size = rng.uniform(*c.clump) * (1 - 0.45 * t)
        far = max(reach(c, y) * rng.uniform(0.80, 1.10) - size * 0.6, 0.02)
        d = np.array([math.cos(a), 0, math.sin(a)])
        middle = trunk_axis(c.shape, y) + d * far
        middle[1] = min(y + rng.normal(0, 0.12), c.shape.height - size * 0.75)
        out.append((middle, size, d, t))
    return out


def grow(mesh: Mesh, c: Crown, clumps: list[Patch], sprays: list[Patch], brushes: list[Patch], stars: list[Patch], limb: Patch, size: int, green: str, bark: str, near: bool):
    rng = np.random.default_rng(c.shape.seed)
    big = 1.0 if near else 1.6
    clumps = sprays if c.full else clumps
    top = trunk_axis(c.shape, c.shape.height * 0.93)
    for k in range(5 if near else 3):  # the leader and the shoots round it: no tree ends in a ball
        lean = _unit(UP + (0.0 if k == 0 else 0.45) * np.array([math.cos(k * 1.6), 0, math.sin(k * 1.6)]))
        long = brushes[0].length * (1.5 if c.full else 1.0) * (1.25 if k == 0 else rng.uniform(0.7, 1.0))
        foot = top + UP * ((c.shape.height * 1.035 - top[1] - long) if k == 0 else 0.0)
        pine.add_candle(mesh, foot, lean, long, brushes[k], size, green, _unit(lean + 0.2), 2, k * 0.7)
    for n, (m, r, d, t) in enumerate(boughs(c, rng)):
        many = c.cards if near else max(2, round(c.cards * 0.34))
        for k in range(many):  # over the outer and upper side of a flattened ball
            v, a = (k + 0.5) / many, k * 2.39996 + n
            up = 1 - 1.35 * v
            flat = math.sqrt(max(0.0, 1 - up * up))
            o = np.array([math.cos(a) * flat, up, math.sin(a) * flat])
            if np.dot(o, d) < -0.55 and t < 0.9:
                o = o - 2 * np.dot(o, d) * d
            p = m + o * r * np.array([1, 0.72, 1])
            axis = _unit(o * 0.55 + UP * 0.85 + d * 0.25 * (1 - t) + rng.normal(0, 0.16, 3))
            out = _unit(o * 0.7 + d * 0.5 + UP * 0.15)
            whole = k % (5 if c.full else 3) != 2
            patch = (clumps if whole else brushes)[rng.integers(len(clumps if whole else brushes))]
            if rng.random() < 0.5:
                patch = replace(patch, y0=patch.y1, y1=patch.y0)  # mirrored: twice as many different ones
            long = patch.length * rng.uniform(0.70, 1.18) * big * (1 - 0.18 * t)
            foot = p - axis * long * 0.72
            foot[1] = max(foot[1], 0.05)
            pine.add_candle(mesh, foot, axis, long, patch, size, green, out, 2, rng.uniform(0, math.pi))
            if o[1] > 0.15 and k % 2 == 0:
                pine.add_rosette(mesh, foot + axis * long * 0.80, axis, 0.17 * big, stars[rng.integers(len(stars))], size, green, rng.uniform(0, math.tau), out)
        if c.full:  # what fills it from inside, so that the sky does not come through
            for k in range(2 if near else 1):
                patch = sprays[rng.integers(len(sprays))]
                axis = _unit(UP + d * rng.uniform(0.0, 0.8) + rng.normal(0, 0.2, 3))
                long = patch.length * 1.35 * big
                foot = m * [0.72, 1, 0.72] - axis * long * 0.62
                foot[1] = max(foot[1], 0.05)
                pine.add_candle(mesh, foot, axis, long, patch, size, green, d, 2, rng.uniform(0, math.pi))
        # the bough: out of the stem, level, then up into its clump
        y = max(m[1] - np.linalg.norm(m[[0, 2]]) * 0.35 - r * 0.4, 0.5 * c.low)
        foot = trunk_axis(c.shape, min(y, c.shape.height * 0.97))
        s = np.linspace(0, 1, 6 if near else 3)[:, None]
        knee = foot * 0.35 + m * 0.65
        knee[1] = foot[1] + (m[1] - foot[1]) * 0.25
        path = (1 - s) ** 2 * foot + 2 * s * (1 - s) * knee + s**2 * m
        if near or n % 2 == 0:
            larch.add_limb(mesh, path, 0.012 + 0.020 * np.linalg.norm(m - foot) * (1 - 0.5 * t), limb, size, bark, 4 if near else 3, end=0.4)
