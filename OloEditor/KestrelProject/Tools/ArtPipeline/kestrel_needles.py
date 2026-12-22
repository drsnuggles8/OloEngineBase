"""Needle-level conifer boughs drawn into one tree atlas (#2166). No Blender: numpy and Pillow.

A bough is grown as a real one is: an axis, side shoots in two rows, twigs on the side shoots, and
needles round every twig. All of it is drawn as thin strokes, far ones first, into colour, normal
and depth layers at four times the final size, then reduced with the colour weighted by coverage.
So a card shows the twig pattern of the species and gaps you can look through, not a leaf outline.

The atlas also holds a strip of scanned bark, because a foliage layer has ONE normal map and ONE
thickness map for all its parts: bark and needles must read them at the same UVs.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np
from PIL import Image, ImageDraw

SUPER = 4  # supersampling per axis


@dataclass
class Strokes:
    """Line segments in card space: x along the card, y across it, z towards the viewer (metres)."""

    a: list = field(default_factory=list)
    b: list = field(default_factory=list)
    width: list = field(default_factory=list)
    color: list = field(default_factory=list)  # linear albedo at the middle
    normal: list = field(default_factory=list)
    green: list = field(default_factory=list)  # 1 = needle (transmits light, holds snow), 0 = wood

    def add(self, a, b, width, color, normal, green):
        n = len(a)
        self.a.append(np.asarray(a, np.float64).reshape(n, 3))
        self.b.append(np.asarray(b, np.float64).reshape(n, 3))
        self.width.append(np.broadcast_to(np.asarray(width, np.float64), (n,)))
        self.color.append(np.broadcast_to(np.asarray(color, np.float64), (n, 3)))
        self.normal.append(np.broadcast_to(np.asarray(normal, np.float64), (n, 3)))
        self.green.append(np.full(n, float(green)))

    def arrays(self):
        return tuple(np.concatenate(v) for v in (self.a, self.b, self.width, self.color, self.normal, self.green))


@dataclass(frozen=True)
class NeedleStyle:
    """What makes the species. Lengths in metres, colours linear."""

    needle: float = 0.015
    needle_width: float = 0.0016
    per_metre: float = 1100.0
    spread: float = 55.0  # degrees between a needle and its twig
    old: tuple = (0.050, 0.074, 0.030)
    young: tuple = (0.104, 0.142, 0.048)
    wood: tuple = (0.095, 0.062, 0.040)


def _unit(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


def add_twig(strokes: Strokes, points: np.ndarray, radius: float, style: NeedleStyle, rng, age: float, needled=(0.0, 1.0)):
    """A twig along `points` (k x 3) with needles all round it. `age` 0 = this year's shoot."""
    points = np.asarray(points, np.float64)
    seg = np.diff(points, axis=0)
    lengths = np.linalg.norm(seg, axis=1)
    total = lengths.sum()
    taper = np.linspace(1.0, 0.45, len(seg))
    strokes.add(points[:-1], points[1:], 2 * radius * taper, np.asarray(style.wood) * rng.uniform(0.8, 1.15), (0, 0, 1), 0)
    count = int(total * (needled[1] - needled[0]) * style.per_metre)
    if count <= 0:
        return
    at = np.sort(rng.uniform(needled[0], needled[1], count)) * total
    cumulative = np.concatenate([[0], np.cumsum(lengths)])
    index = np.clip(np.searchsorted(cumulative, at, side="right") - 1, 0, len(seg) - 1)
    t = ((at - cumulative[index]) / np.maximum(lengths[index], 1e-9))[:, None]
    base = points[index] + seg[index] * t
    along = _unit(seg[index])
    helper = np.where(np.abs(along[:, 2:3]) < 0.9, [[0.0, 0.0, 1.0]], [[1.0, 0.0, 0.0]])
    side = _unit(np.cross(along, helper))
    up = np.cross(side, along)
    # Needles stand all round the twig, but the lower ones bend up to the sides (Picea abies).
    phi = rng.uniform(0, math.tau, count)
    lift = np.sin(phi)
    lift = np.where(lift < 0, lift * 0.45, lift)
    radial = _unit(side * np.cos(phi)[:, None] + up * lift[:, None])
    spread = np.radians(style.spread * rng.uniform(0.7, 1.2, count) * (1 - 0.35 * (at / max(total, 1e-9))))[:, None]
    direction = along * np.cos(spread) + radial * np.sin(spread)
    length = style.needle * rng.uniform(0.75, 1.15, count) * (1 - 0.35 * np.clip((at / total - 0.85) / 0.15, 0, 1))
    tip = base + direction * length[:, None]
    normal = _unit(radial + np.array([0, 0, 0.55]))
    young = np.clip((1 - age) * (0.35 + 0.65 * at / total), 0, 1)[:, None]
    color = np.asarray(style.old) * (1 - young) + np.asarray(style.young) * young
    color = color * rng.uniform(0.72, 1.3, (count, 1)) * (0.82 + 0.3 * np.clip(radial[:, 2:3], -0.6, 1))
    strokes.add(base, tip, style.needle_width, color, normal, 1)


def _curve(start, direction, length, rng, steps=5, bend=(0, 0, 0), wobble=0.06):
    p, d = np.asarray(start, np.float64), _unit(np.asarray(direction, np.float64))
    out = [p]
    for _ in range(steps):
        d = _unit(d + np.asarray(bend) / steps + rng.normal(0, wobble, 3) * (1, 1, 0.5))
        p = p + d * (length / steps)
        out.append(p)
    return np.array(out)


def grow_bough(strokes: Strokes, style: NeedleStyle, rng, length: float, width: float, *, spacing=0.052, bare=0.04, twigs=True, full=0.36, gaps=0.08):
    """A flat bough lying in the card's plane, from x = 0 (trunk) to x = length (tip), `width` across.

    `full` is where along the bough it is widest. `gaps` is the share of side shoots that broke off.
    """
    axis = _curve((0, 0, 0), (1, 0, 0), length, rng, steps=12, wobble=0.035)
    axis[:, 1] -= np.linspace(0, axis[-1, 1], len(axis))
    axis *= length / axis[-1, 0]
    add_twig(strokes, axis, 0.011, style, rng, 0.6, needled=(0.45, 1.0))
    x, side = bare * length, 1
    while x < length * 0.985:
        s = x / length
        # Outline: quick rise to the widest place, long taper to the tip.
        reach = min(1.0, (s - bare * 0.6) / max(full - bare * 0.6, 1e-3)) ** 0.7 * ((1 - s) / (1 - full)) ** 0.75 if s > full else (max(s - bare * 0.5, 0) / (full - bare * 0.5)) ** 0.6
        reach = max(min(reach, 1.0), 0.06)
        i = min(int(s * 12), 11)
        start = axis[i] + (axis[i + 1] - axis[i]) * (s * 12 - i)
        for sign in (side, -side):
            if rng.random() < gaps:
                continue
            shoot = width / 2 * reach * rng.uniform(0.74, 1.10) / math.sin(math.radians(58))
            angle = math.radians(rng.uniform(46, 66)) * sign
            z = rng.uniform(-0.10, 0.16)
            path = _curve(start + [rng.uniform(-0.012, 0.012), 0, rng.uniform(-0.02, 0.012)], (math.cos(angle), math.sin(angle), z), shoot, rng, steps=6, bend=(0.38, 0, -0.10), wobble=0.05)
            age = np.clip(1.05 - s * 0.8 - rng.uniform(0, 0.25), 0, 1)
            add_twig(strokes, path, 0.0034, style, rng, age, needled=(0.10, 1.0))
            if twigs and shoot > 0.09:
                n = int(shoot / 0.034)
                for k in range(n):
                    f = (k + rng.uniform(0.2, 0.8)) / n * 0.86 + 0.07
                    j = min(int(f * 6), 5)
                    q = path[j] + (path[j + 1] - path[j]) * (f * 6 - j)
                    d = _unit(path[j + 1] - path[j])
                    turn = math.radians(rng.uniform(40, 62)) * (1 if k % 2 else -1)
                    c, sn = math.cos(turn), math.sin(turn)
                    dd = (d[0] * c - d[1] * sn, d[0] * sn + d[1] * c, rng.uniform(-0.25, 0.22))
                    size = min(0.42 * shoot * (1 - f) + 0.028, 0.17) * rng.uniform(0.7, 1.15)
                    add_twig(strokes, _curve(q, dd, size, rng, steps=3, bend=(0.2, 0, 0)), 0.0019, style, rng, np.clip(age - 0.2 * f, 0, 1))
        x += spacing * rng.uniform(0.7, 1.3) * (1 - 0.35 * s)
        side = -side


def grow_curtain(strokes: Strokes, style: NeedleStyle, rng, length: float, drop: float, *, spacing=0.055):
    """Twigs hanging under a bough, as on a comb spruce: x along the bough, y = 0 at it, -y down."""
    x = 0.02
    while x < length - 0.02:
        s = x / length
        reach = drop * (0.35 + 0.65 * math.sin(math.pi * min(s * 1.15 + 0.12, 1.0))) * rng.uniform(0.45, 1.08)
        path = _curve((x, 0, rng.uniform(-0.05, 0.05)), (rng.uniform(-0.25, 0.30), -1, rng.uniform(-0.2, 0.2)), reach, rng, steps=6, bend=(rng.uniform(-0.12, 0.12), -0.35, 0), wobble=0.07)
        age = rng.uniform(0.45, 1.0)
        add_twig(strokes, path, 0.0026, style, rng, age)
        n = int(reach / 0.045)
        for k in range(n):
            f = (k + rng.uniform(0.2, 0.8)) / n * 0.8 + 0.08
            j = min(int(f * 6), 5)
            q = path[j] + (path[j + 1] - path[j]) * (f * 6 - j)
            dd = ((1 if k % 2 else -1) * rng.uniform(0.35, 0.8), -1, rng.uniform(-0.3, 0.3))
            add_twig(strokes, _curve(q, dd, reach * 0.30 * (1.1 - f) + 0.02, rng, steps=3, bend=(0, -0.3, 0)), 0.0017, style, rng, age)
        x += spacing * rng.uniform(0.55, 1.4)


def grow_dead(strokes: Strokes, style: NeedleStyle, rng, length: float, width: float):
    """A dead lower branch: grey, bare, brittle, with some beard lichen."""
    grey = NeedleStyle(needle=0.012, needle_width=0.0011, per_metre=90, spread=70, old=(0.10, 0.11, 0.075), young=(0.12, 0.13, 0.09), wood=(0.105, 0.088, 0.070))
    axis = _curve((0, 0, 0), (1, 0, 0), length, rng, steps=12, wobble=0.07)
    axis[:, 1] -= np.linspace(0, axis[-1, 1], len(axis))
    axis *= length / axis[-1, 0]
    add_twig(strokes, axis, 0.0105, grey, rng, 1.0)
    for _ in range(int(length / 0.035)):
        s = rng.uniform(0.12, 0.98)
        i = min(int(s * 12), 11)
        start = axis[i] + (axis[i + 1] - axis[i]) * (s * 12 - i)
        sign = 1 if rng.random() < 0.5 else -1
        angle = math.radians(rng.uniform(35, 75)) * sign
        shoot = width / 2 * (1 - 0.6 * s) * rng.uniform(0.25, 1.0)
        path = _curve(start, (math.cos(angle), math.sin(angle), rng.uniform(-0.2, 0.2)), shoot, rng, steps=5, wobble=0.14)
        add_twig(strokes, path, 0.0042, grey, rng, 1.0)
        for _ in range(int(shoot / 0.08)):
            f = rng.integers(1, 5)
            turn = rng.uniform(-1.1, 1.1)
            d = _unit(path[f + 1] - path[f])
            dd = (d[0] * math.cos(turn) - d[1] * math.sin(turn), d[0] * math.sin(turn) + d[1] * math.cos(turn), 0)
            add_twig(strokes, _curve(path[f], dd, shoot * rng.uniform(0.15, 0.4), rng, steps=3, wobble=0.15), 0.0026, grey, rng, 1.0)


# --- drawing ------------------------------------------------------------------------------------


def to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 1e-9), 1 / 2.4) - 0.055)


def to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


@dataclass
class Cell:
    """One picture of the atlas, at final size: linear colour, coverage, normal, thickness, snow catch."""

    color: np.ndarray
    alpha: np.ndarray
    normal: np.ndarray
    thickness: np.ndarray
    snow: np.ndarray


def draw(strokes: Strokes, pixels: tuple[int, int], origin: tuple[float, float], scale: float, *, depth_shade=0.55, hang=False) -> Cell:
    """Rasterise into (width, height) pixels. `origin` is card space at the top left, `scale` pixels per metre."""
    w, h = pixels[0] * SUPER, pixels[1] * SUPER
    a, b, width, color, normal, green = strokes.arrays()
    order = np.argsort((a[:, 2] + b[:, 2]) * 0.5, kind="stable")
    a, b, width, color, normal, green = (v[order] for v in (a, b, width, color, normal, green))
    k = scale * SUPER
    pa = np.stack([(a[:, 0] - origin[0]) * k, (origin[1] - a[:, 1]) * k], -1)
    pb = np.stack([(b[:, 0] - origin[0]) * k, (origin[1] - b[:, 1]) * k], -1)
    z = (a[:, 2] + b[:, 2]) * 0.5
    z0, z1 = np.quantile(z, 0.02), np.quantile(z, 0.98)
    depth = np.clip((z - z0) / max(z1 - z0, 1e-6), 0, 1)
    px = np.maximum(np.round(width * k), 1).astype(int)

    layers = [Image.new("RGB", (w, h)) for _ in range(3)]
    pens = [ImageDraw.Draw(im) for im in layers]
    c8 = (np.clip(np.sqrt(np.clip(color, 0, 1)), 0, 1) * 255 + 0.5).astype(int)
    n8 = (np.clip(normal * 0.5 + 0.5, 0, 1) * 255 + 0.5).astype(int)
    d8 = np.stack([np.full(len(z), 255), (depth * 255).astype(int), (green * 255).astype(int)], -1).astype(int)
    for i in range(len(z)):
        line = (*pa[i], *pb[i])
        for pen, value in zip(pens, (c8[i], n8[i], d8[i])):
            pen.line(line, fill=tuple(value.tolist()), width=int(px[i]))
    c, n, d = (np.asarray(im, np.float32) / 255 for im in layers)
    cover, depth_map, leaf = d[..., 0], d[..., 1], d[..., 2]
    c = c * c

    # Occlusion between twigs: a twig that lies below its surroundings gets less light.
    from scipy.ndimage import gaussian_filter

    r = 0.018 * k
    near = gaussian_filter(depth_map * cover, r) / np.maximum(gaussian_filter(cover, r), 1e-3)
    crowd = gaussian_filter(cover, r * 1.4)
    shade = 1 - depth_shade * np.clip((near - depth_map) * 1.6 + 0.45 * (crowd - 0.35), 0, 1)
    c = c * shade[..., None]
    if hang:  # hanging twigs sit in the shade of the bough above
        c = c * (0.62 + 0.38 * np.linspace(0, 1, h, dtype=np.float32)[:, None, None] ** 0.7)

    def reduce(v):
        v = v if v.ndim == 3 else v[..., None]
        return v.reshape(h // SUPER, SUPER, w // SUPER, SUPER, -1).mean((1, 3))

    alpha = reduce(cover)[..., 0]
    weight = np.maximum(alpha, 1e-4)[..., None]
    out_color = reduce(c * cover[..., None]) / weight
    out_normal = reduce((n * 2 - 1) * cover[..., None]) / weight
    leafy = (reduce(leaf * cover) / weight)[..., 0]
    high = (reduce(depth_map * cover) / weight)[..., 0]
    out_normal = out_normal + np.array([0, 0, 0.35])
    out_normal /= np.maximum(np.linalg.norm(out_normal, axis=-1, keepdims=True), 1e-6)
    snow = leafy * np.clip((high - 0.25) / 0.5, 0, 1) * (0 if hang else 1)
    return Cell(out_color.astype(np.float32), alpha.astype(np.float32), out_normal.astype(np.float32), leafy.astype(np.float32), snow.astype(np.float32))


def solidify(alpha: np.ndarray, cutoff: float = 0.5, gain: float = 1.7, target: float | None = None) -> np.ndarray:
    """Scale coverage so the alpha test at `cutoff` keeps the bough's area, not only its thickest twigs.

    A needle is thinner than a pixel, so its coverage is below the cutoff and a plain test would
    leave bare twigs. `target` is the share of the outline's mean coverage to keep.
    """
    a = np.clip(alpha * gain, 0, 1)
    want = alpha.mean() * (target or 1.0)
    lo, hi = 0.2, 8.0
    for _ in range(24):
        mid = (lo + hi) / 2
        if (alpha * mid >= cutoff).mean() < want:
            lo = mid
        else:
            hi = mid
    a = np.clip(alpha * hi, 0, 1)
    return a


def bleed(color: np.ndarray, alpha: np.ndarray, steps: int = 7) -> np.ndarray:
    """Fill the transparent area with the nearest twigs' colour, so mips do not pick up black."""
    from scipy.ndimage import gaussian_filter

    acc, weight = color * (alpha[..., None] > 0.25), (alpha > 0.25).astype(np.float32)
    out, filled = acc.copy(), weight > 0
    for i in range(steps):
        r = 2.0**i
        w = gaussian_filter(weight, r)
        c = np.stack([gaussian_filter(acc[..., k], r) for k in range(color.shape[-1])], -1)
        take = ~filled & (w > 1e-3)
        out[take] = (c / np.maximum(w, 1e-6)[..., None])[take]
        filled |= take
    mean = (acc.sum((0, 1)) / max(weight.sum(), 1)) if weight.sum() else np.zeros(color.shape[-1])
    out[~filled] = mean
    return out
