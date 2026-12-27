"""The cloth, leather, wool and skin of KESTREL's people (#1748), painted per texel.

A painter gets the texels of one part (kestrel_people_bake.Texels) and returns a `Coat`: linear colour, roughness, metal
and a relief in metres. Weaves and knits run in the panel's own metres, so they keep their size and follow the grain
of the cloth; seams, pockets and wear are placed in the bind pose, where a garment is flat and still.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np


@dataclass
class Coat:
    color: np.ndarray
    rough: np.ndarray
    height: np.ndarray
    metal: np.ndarray | None = None


def srgb(text: str) -> np.ndarray:
    """A linear colour from '#rrggbb'."""
    c = np.array([int(text[i : i + 2], 16) for i in (1, 3, 5)]) / 255
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def encode(linear: np.ndarray) -> np.ndarray:
    c = np.clip(linear, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)


def decode(value: np.ndarray) -> np.ndarray:
    return np.where(value <= 0.04045, value / 12.92, ((value + 0.055) / 1.055) ** 2.4)


def step(a, b, v):
    t = np.clip((v - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def noise(p: np.ndarray, size: float, seed: int = 0) -> np.ndarray:
    """Smooth value noise in -1..1 over 2D or 3D points; features about `size` metres across."""
    q = np.asarray(p, float) / size + 137.0
    g = np.floor(q)
    f = q - g
    f = f * f * (3 - 2 * f)
    k = np.array([127.1, 311.7, 74.7])[: q.shape[1]]
    out = np.zeros(len(q))
    for o in np.ndindex(*(2,) * q.shape[1]):
        v = np.sin((g + o) @ k + seed * 19.19) * 43758.5453
        w = np.prod([f[:, i] if o[i] else 1 - f[:, i] for i in range(q.shape[1])], 0)
        out += w * ((v - np.floor(v)) * 2 - 1)
    return out


def grain(p: np.ndarray, size: float, seed: int = 0, octaves: int = 3) -> np.ndarray:
    return sum(noise(p, size / 2**k, seed + 7 * k) * 0.55**k for k in range(octaves)) / sum(0.55**k for k in range(octaves))


def ridge(d, width):
    return np.exp(-((np.asarray(d) / width) ** 2))


def box(x, y, cx, cy, w, h, r=0.006):
    """Signed distance to a rounded rectangle: negative inside."""
    dx, dy = np.abs(x - cx) - w / 2 + r, np.abs(y - cy) - h / 2 + r
    return np.hypot(np.maximum(dx, 0), np.maximum(dy, 0)) + np.minimum(np.maximum(dx, dy), 0) - r


def creases(p: np.ndarray, size: float, seed: int = 0, stretch=(1.0, 1.0, 1.0), sharp: float = 3.0) -> np.ndarray:
    """The sharp, branching creases of worn cotton, 0..1: ridges where two folds of noise meet."""
    q = p * np.asarray(stretch, float)
    warp = np.stack([noise(q, size * 2.3, seed + k) for k in range(3)], 1) * size * 0.55
    a = 1 - np.abs(noise(q + warp, size, seed + 5))
    b = 1 - np.abs(noise(q * 1.0 - warp, size * 0.56, seed + 9))
    return a**sharp * 0.7 + b**sharp * 0.3


# --- fabrics: (relief in metres, tone around 1, roughness) -----------------------------------------------------------
def gabardine(c: np.ndarray, seed: int = 0, pitch: float = 0.0062):
    """A dense twill: fine diagonal ribs, long soft slubs, a slight sheen on the ribs."""
    d = (c[:, 0] * 0.83 + c[:, 1] * 0.56) / pitch
    rib = 0.5 + 0.5 * np.sin(2 * np.pi * d + 0.8 * noise(c, 0.02, seed))
    slub = noise(np.stack([c[:, 0] / 0.35, c[:, 1] / 3.0], 1), 0.010, seed + 1)
    tone = 1 + 0.075 * (rib - 0.5) + 0.05 * slub + 0.045 * grain(c, 0.05, seed + 2)
    return 0.00013 * rib + 0.00005 * slub, tone, 0.74 - 0.07 * rib


def loden(c: np.ndarray, seed: int = 0):
    """Milled wool: no weave to see, a nap brushed downwards, flecks of lighter hair."""
    nap = noise(np.stack([c[:, 0] / 0.35, c[:, 1] / 1.6], 1), 0.009, seed)
    fine = noise(np.stack([c[:, 0] / 0.6, c[:, 1] / 1.5], 1), 0.0045, seed + 1)
    fleck = step(0.62, 0.9, noise(np.stack([c[:, 0] / 0.45, c[:, 1] / 1.8], 1), 0.0050, seed + 2))
    return 0.00022 * nap + 0.00016 * fine, 1 + 0.09 * nap + 0.10 * fine + 0.42 * fleck + 0.05 * grain(c, 0.06, seed + 3), np.full(len(c), 0.93)


def tweed(c: np.ndarray, seed: int = 0, width: float = 0.013, pitch: float = 0.0068):
    """Herringbone: twill that turns at every rib of the cloth."""
    k = c[:, 0] / width
    up = np.where(np.floor(k) % 2 < 1, 1.0, -1.0)
    d = (np.abs((k % 1) - 0.5) * width * 0.9 * up + c[:, 1] * 0.75) / pitch
    rib = 0.5 + 0.5 * np.sin(2 * np.pi * d)
    slub = noise(c, 0.006, seed)
    return 0.00020 * rib + 0.0001 * slub, 1 + 0.42 * (rib - 0.5) + 0.12 * slub + 0.05 * grain(c, 0.05, seed + 3), np.full(len(c), 0.92)


def rib_knit(u: np.ndarray, v: np.ndarray, pitch: float = 0.0085, stitch: float = 0.0060, seed: int = 0):
    """Knitted rib: columns `pitch` apart across `u`, stitches along `v` (metres)."""
    k = u / pitch
    column = np.abs(((k % 1) - 0.5) * 2)
    round_rib = np.sqrt(np.maximum(1 - (column * 1.12) ** 2, 0))
    plait = np.sin(2 * np.pi * (v / stitch + 0.32 * np.abs((k % 1) - 0.5) * 2))
    h = 0.0017 * round_rib + 0.00032 * plait * round_rib
    fuzz = noise(np.stack([u, v], 1), 0.004, seed)
    return h, 0.70 + 0.34 * round_rib + 0.09 * plait * round_rib + 0.06 * fuzz, np.full(len(u), 0.95)


def stocking_knit(u: np.ndarray, v: np.ndarray, wale: float = 0.0068, course: float = 0.0054, seed: int = 0):
    """Plain knitting: rows of little V's. Also returns each stitch's column and row for patterns."""
    k = u / wale
    f = (k % 1) - 0.5
    row = v / course + 0.95 * np.abs(f) * 1.6
    leg = np.sin(np.pi * np.clip(np.abs(f) * 2.0, 0, 1)) ** 0.6
    turn = np.abs(np.sin(np.pi * (row % 1)))
    h = 0.0010 * leg * (0.55 + 0.45 * turn)
    fuzz = noise(np.stack([u, v], 1), 0.0045, seed)
    return h, 0.74 + 0.28 * leg * (0.6 + 0.4 * turn) + 0.07 * fuzz, np.full(len(u), 0.94), np.floor(k).astype(int), np.floor(row).astype(int)


def leather(p: np.ndarray, seed: int = 0, size: float = 0.0045):
    """Waxed hide: a pebbled grain, darker in the hollows, rubbed bright where it bends."""
    a, b = noise(p, size, seed), noise(p, size * 2.1, seed + 1)
    pebble = np.abs(a) * 0.6 + np.abs(b) * 0.4
    patch = grain(p, 0.045, seed + 2)
    return 0.00012 * pebble, 0.88 + 0.20 * pebble + 0.20 * patch, 0.50 - 0.10 * patch + 0.10 * (1 - pebble)


def wool_felt(p, seed=0):
    f = noise(p, 0.0045, seed)
    return 0.00025 * f, 1 + 0.12 * f + 0.07 * grain(p, 0.03, seed + 1), np.full(len(p), 0.96)


# --- sewing ----------------------------------------------------------------------------------------------------------
def seam(d: np.ndarray, along: np.ndarray, stitch_at: float | None = 0.0055, pitch: float = 0.0050):
    """Relief and tone of a seam at distance `d` (metres): a groove with raised lips and a row of stitches beside it."""
    h = -0.00055 * ridge(d, 0.0018) + 0.00035 * ridge(np.abs(d) - 0.0040, 0.0025)
    t = 1 - 0.30 * ridge(d, 0.0019)
    if stitch_at is not None:
        row = ridge(np.abs(d) - stitch_at, 0.0013)
        dash = step(0.25, 0.45, np.abs((along / pitch) % 1 - 0.5) * 2)
        h += -0.00030 * row + 0.00022 * row * dash
        t *= 1 - 0.20 * row * (1 - dash) + 0.05 * row * dash
        # The thread draws the cloth in: small puckers either side.
        h += 0.00022 * ridge(np.abs(d) - 0.009, 0.006) * np.sin(2 * np.pi * along / 0.017 + 3 * np.sin(along * 90))
    return h, t


def button(x, y, cx, cy, r=0.0085):
    """Relief, mask and shade of a four-hole horn button."""
    d = np.hypot(x - cx, y - cy)
    on = 1 - step(r * 0.90, r * 1.04, d)
    h = on * (0.0016 + 0.0006 * ridge(d - r * 0.80, r * 0.16) - 0.0004 * step(r * 0.75, 0, d))
    holes = sum(ridge(np.hypot(x - cx - a * r * 0.26, y - cy - b * r * 0.26), r * 0.13) for a in (-1, 1) for b in (-1, 1))
    return h - 0.0008 * holes * on, on, 1 - 0.75 * np.clip(holes, 0, 1)


# --- more cloth and hair ----------------------------------------------------------------------------------------------
def hair_piece(tx, look):
    """Combed waves: strands along the comb, light on the crests, dark in the parting and under the curls."""
    b, f = tx.bind, tx.fields
    d = b - np.array([0, 1.655, -0.006])
    high = np.arctan2(d[:, 1], np.hypot(d[:, 0], d[:, 2]))
    across = np.arctan2(d[:, 2], d[:, 0])
    # Strands run from the parting down and back; they bend with the waves.
    lie = across * 0.085 + 0.0028 * np.sin(high * 6.4 * 1.9 + 0.5) + 0.0045 * noise(b, 0.035, 5)
    grid = np.stack([lie, high * 0.0055], 1)
    # A strand narrower than two texels is averaged away, and hair without strands looks like leather.
    strand = 0.70 * noise(grid, 0.0029, 12) + 0.30 * noise(grid, 0.0055, 13)
    lock = noise(grid * np.array([1.0, 0.5]), 0.0130, 14)
    shine = ridge(np.sin(high * 6.4 * 1.9 + 0.55 * np.sin(2 * across + 1)) - 0.65, 0.35)
    # Locks one can tell apart, a few strands paler than the rest, and hardly any shine: even and glossy, hair is a shell of plastic.
    pale = step(0.45, 0.85, noise(grid * np.array([1.0, 0.7]), 0.0042, 15))
    tone = 0.80 + 0.30 * strand + 0.24 * lock + 0.16 * pale + 0.05 * shine - 0.22 * step(-0.35, -0.75, lock)
    deep = np.clip(-tx.fold, 0, 1)
    color = look["hair"] * np.maximum(tone, 0.12)[:, None] * (1 - 0.18 * deep)[:, None]
    return Coat(np.maximum(color, 0.003), 0.90 - 0.03 * shine + 0.05 * strand, 0.00042 * strand + 0.00075 * lock)


def twisted_hair(tx, look):
    """Hair wound to a knot or a plait: strands along the winding, dark between the turns."""
    p = tx.bind
    grid = np.stack([tx.fields["across"] * 0.013 + 0.35 * p[:, 1], p[:, 1] * 0.05 + p[:, 2] * 0.03], 1)
    strand = 0.65 * noise(grid, 0.0026, 12) + 0.35 * noise(grid, 0.0050, 13)
    deep = np.clip(-tx.fold, 0, 1)
    tone = (0.80 + 0.34 * strand) * (1 - 0.55 * deep) * (0.55 + 0.45 * np.clip(tx.hollow if hasattr(tx, "hollow") else 1, 0, 1))
    return Coat(np.maximum(look["hair"] * np.maximum(tone, 0.10)[:, None], 0.003), 0.74 + 0.08 * strand, 0.0009 * strand)


def pearl(tx, look):
    """A pearl: cream, smooth, a little darker below."""
    down = 0.5 - 0.5 * tx.fields["bind_normal"][:, 1]
    return Coat(srgb("#efe6d6") * (1 - 0.22 * down)[:, None], np.full(len(down), 0.20), np.zeros(len(down)))


def plaited_hair(tx, look):
    """A braid of three: from either side the strands run inwards and down and pass below one another in the middle."""
    f = tx.fields
    u, turn = np.clip(f["across"], -1, 1), f["turn"]
    side = np.where(u * np.sign(f["front"] + 1e-9) >= 0, 1.0, -1.0)
    lobe = 2.0 * turn - 0.85 * (1 - np.abs(u)) + 0.5 * (side > 0)  # two lobes a turn, half a lobe apart left and right
    part = lobe - np.floor(lobe)
    round_ = np.sqrt(np.clip(1 - (2 * part - 1) ** 2, 0, 1))
    middle = np.exp(-((u / 0.10) ** 2))
    strand = noise(np.stack([part * 0.011 + 0.003 * side, lobe * 0.05 + np.abs(u) * 0.006], 1), 0.0011, 12)
    tone = (0.50 + 0.52 * round_**0.7) * (1 - 0.22 * middle) * (1 + 0.16 * strand)
    tie = step(turn.max() - 0.62, turn.max() - 0.55, turn) * step(turn.max() - 0.36, turn.max() - 0.43, turn)
    color = look["hair"] * np.maximum(tone, 0.10)[:, None]
    color = color * (1 - tie)[:, None] + srgb("#8f2f2a") * (0.8 + 0.2 * round_)[:, None] * tie[:, None]
    return Coat(np.maximum(color, 0.003), 0.70 + 0.08 * strand, 0.0021 * round_ + 0.00025 * strand)


def wool_jacket(tx, look, hem=0.90, waist=1.055, cuff=0.885, cloth=None, belted=True):
    """A short belted jacket of milled wool: yoke cut to a point, two slanted pockets with welts, a fly front with buttons."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    arm = f["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, rough = (cloth or loden)(c, 3)
    color = np.tile(look["jacket"], (len(c), 1))
    even, apart = np.stack([np.abs(x), y, z], 1), step(0.085, 0.125, np.abs(x))  # as on the anorak: one sheet for both sleeves
    ring = creases(even, 0.036, 31, (0.55, 1.5, 0.55), 2.4)
    slant = creases(np.stack([x + 0.45 * y * np.sign(x), y, z], 1), 0.052, 35, (1.25, 0.60, 1.0), 2.4) * (1 - apart)
    slant += creases(np.stack([np.abs(x) + 0.45 * y, y, z], 1), 0.052, 35, (1.25, 0.60, 1.0), 2.4) * apart
    much = arm * (0.30 + 0.9 * ridge(y - 1.12, 0.09) + 0.6 * ridge(y - 1.36, 0.06) + 0.5 * ridge(y - 0.93, 0.05))
    less = trunk * (0.22 + 0.8 * ridge(y - waist - 0.03, 0.035) + 0.5 * ridge(y - waist + 0.05, 0.035) + 0.6 * ridge(y - 1.30, 0.10) * step(0.09, 0.16, np.abs(x)))
    fold = ring * much + slant * less
    h += 0.0022 * fold
    tone *= 1 + 0.09 * (fold - 0.30)
    middle = np.interp(y, [0.86, 1.05, 1.30, 1.44], [0.004, 0.008, 0.006, -0.012])
    side = np.where(np.abs(f["bind_normal"][:, 0]) > 0.6, z - middle, 1.0)
    for d, k in ((side, trunk), ((arm - 0.50) * 0.055, step(1.18, 1.24, y))):
        sh, st = seam(d, y + z)
        h, tone = h + k * sh, tone * (1 - k * (1 - st))
    # The yoke comes to a point on each side of the front and in the middle of the back.
    point = np.where(front > 0.5, 1.330 + 0.55 * np.abs(np.abs(x) - 0.075), 1.300 + 0.42 * np.abs(x))
    sh, st = seam(y - np.minimum(point, 1.372), x)
    h += trunk * (sh + 0.0013 * step(-0.001, 0.0018, y - np.minimum(point, 1.372)))
    tone *= 1 - trunk * (1 - st)
    # Fly front, left over right, with four covered buttons.
    lap = x - 0.020
    h += front * (0.0018 * step(0.0012, -0.0012, lap) - 0.0009 * ridge(lap, 0.0020))
    tone *= 1 - front * (0.50 * ridge(lap - 0.0008, 0.0018) + 0.18 * ridge(lap + 0.0065, 0.0013))
    # Slanted welt pockets above the belt, flapped ones below.
    for s in (-1, 1):
        u, v = s * x - 0.088, y - 1.165
        along, off = u * 0.42 + v * 0.91, u * 0.91 - v * 0.42
        welt = np.maximum(np.abs(along) - 0.058, np.abs(off) - 0.0085)
        h += front * (0.0018 * step(0.0010, -0.0010, welt) - 0.0014 * ridge(off + 0.0085, 0.0014) * step(0.060, 0.056, np.abs(along)))
        tone *= 1 - front * (0.55 * ridge(off + 0.0088, 0.0016) * step(0.060, 0.056, np.abs(along)) + 0.25 * ridge(welt + 0.0032, 0.0011))
        flap = np.maximum(np.abs(s * x - 0.090) - 0.055, np.maximum(y - 1.005, 0.962 - y - 0.10 * np.abs(s * x - 0.090)))
        h += front * 0.0021 * step(0.0010, -0.0010, flap)
        tone *= 1 - front * (0.45 * ridge(flap - 0.0014, 0.0020) + 0.18 * ridge(flap + 0.0055, 0.0013))
    band = arm * step(cuff + 0.046, cuff + 0.040, y)
    h += 0.0012 * band
    tone *= (1 - 0.32 * ridge(y - cuff - 0.043, 0.0017) * step(0.5, 0.8, arm)) * (1 - 0.30 * trunk * ridge(y - hem - 0.024, 0.0014))
    rub = 0.35 * arm * ridge(y - 1.118, 0.05) * step(0.0, -0.02, z) + 0.30 * trunk * ridge(y - hem, 0.010)
    tone *= (1 + 0.25 * rub) * (1 + 0.05 * grain(b, 0.14, 15)) * (1 - 0.10 * trunk * step(hem + 0.05, hem, y))
    under = front * 0.40 * ridge(np.abs(y - waist) - 0.019, 0.0050) * belted  # the belt's shade
    return Coat(color * (tone * (1 - under))[:, None], rough, h)


def wool_collar(tx, look, key="jacket"):
    b = tx.bind
    h, tone, rough = loden(tx.cloth, 6)
    e = tx.fields["edge"]
    tone = tone * (1 - 0.22 * ridge(e - 0.0065, 0.0013)) * (1 + 0.05 * grain(b, 0.05, 3))
    return Coat(look.get(key, look["jacket"]) * tone[:, None], rough, h - 0.0003 * ridge(e - 0.0065, 0.0013))


def brass(tx, look):
    n = grain(tx.bind, 0.004, 201)
    return Coat(srgb("#a98a4e") * (1 + 0.15 * n)[:, None], 0.34 + 0.10 * n, 0.0 * n, np.full(len(n), 0.92))


def headband(tx, look, key="band"):
    f = tx.fields
    h, tone, rough = rib_knit(f["turn_m"], f["rise_m"], 0.0088, 0.0060, 5)
    stripe = step(0.0075, 0.0060, np.abs(f["rise_m"] - 0.004))[:, None]
    color = look[key] * (1 - stripe) + look.get("stripe", look[key]) * stripe
    return Coat(color * (tone * (1 + 0.06 * grain(tx.bind, 0.03, 6)))[:, None], rough, h)


def _round_the_body(tx):
    """Metres round trunk or sleeve, and how much of a texel is sleeve."""
    x, _, z = tx.bind.T
    arm = tx.fields["arm"]
    return np.where(arm > 0.5, tx.cloth[:, 0], np.arctan2(x, z) * 0.165), arm


def sweater(tx, look, hem=0.90, cuff=0.885, wale=0.0115, course=0.0095):
    """A hand-knitted ski sweater in two colours: a yoke of ice stars between zigzags, single stitches scattered below.

    The pattern is our own, put together from the plain stars, zigzags and dots every knitter uses."""
    y = tx.bind[:, 1]
    u, arm = _round_the_body(tx)
    h, tone, rough, col, _ = stocking_knit(u, y, wale, course, 3)
    row = np.floor((1.440 - y) / course).astype(int)
    far = np.abs(col % 10 - 5)
    star = (row >= 4) & (row <= 12) & ((far == np.abs(row - 8)) | ((far == 0) & (np.abs(row - 8) < 4)) | ((row == 8) & (far < 4)))
    zigzag = lambda first: (row >= first) & (row < first + 3) & (np.abs(col % 4 - 2) == row - first)  # noqa: E731
    low = np.floor((y - hem - 0.050) / course).astype(int)
    edge = (low >= 0) & (low < 3) & (np.abs(col % 4 - 2) == low) & (arm < 0.5)
    seeds = (row > 19) & (low > 5) & (row % 5 == 0) & ((col + 3 * ((row // 5) % 2)) % 6 == 0)
    on = star | zigzag(0) | zigzag(14) | (row == 18) | edge | seeds
    color = np.where(on[:, None], look["pattern"], look["jacket"])
    ribs = np.maximum(step(hem + 0.044, hem + 0.040, y) * (arm < 0.5), step(cuff + 0.052, cuff + 0.048, y) * (arm >= 0.5))
    rh, rt, _ = rib_knit(u, y, 0.0105, 0.0070, 7)
    h, tone = h * (1 - ribs) + rh * ribs, tone * (1 - ribs) + rt * ribs
    color = np.where(ribs[:, None] > 0.5, look["jacket"], color)
    even = np.stack([np.abs(tx.bind[:, 0]), tx.bind[:, 1], tx.bind[:, 2]], 1)
    return Coat(color * (tone * (1 + 0.06 * grain(even, 0.05, 6)))[:, None], rough, h)


def _zip(x, y, front, top, low):
    """A metal zip down the front: relief, how much of it is metal, shade."""
    on = front * step(low, low + 0.004, y) * step(top + 0.004, top, y)
    teeth = 0.5 + 0.5 * np.sin(2 * np.pi * y / 0.0052)
    metal = on * step(0.0046, 0.0034, np.abs(x))
    tape = on * step(0.0145, 0.0125, np.abs(x))
    h = 0.0008 * metal * (0.4 + 0.6 * teeth) - 0.0009 * tape * (1 - metal) + 0.0010 * on * ridge(np.abs(x) - 0.0170, 0.0030)
    return h, metal, 1 - 0.40 * tape * (1 - metal) - 0.25 * on * ridge(np.abs(x) - 0.0135, 0.0012)


def quilted_jacket(tx, look, hem=0.90, cuff=0.885, size=0.066):
    """A jacket of the early sixties: smooth proofed cloth stitched in diamonds over wadding, a metal zip, knitted cuffs."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    u, arm = _round_the_body(tx)
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    a, c = np.abs(np.sin(np.pi * (u + y) / size)), np.abs(np.sin(np.pi * (u - y) / size))
    plain = np.maximum(step(1.452, 1.458, y) * (arm < 0.5), front * step(0.026, 0.022, np.abs(x)))
    puff = (a * c) ** 0.42 * (1 - plain)
    line = np.maximum(ridge(a, 0.055), ridge(c, 0.055)) * (1 - plain)
    pull = line * (0.5 + 0.5 * np.sin(2 * np.pi * (u * 0.7 + y) / 0.0045))
    even = np.stack([np.abs(x), y, z], 1)
    wrinkle = creases(even, 0.021, 41, (0.8, 1.2, 0.8), 3.0) * puff
    h = 0.0052 * puff + 0.0007 * wrinkle - 0.0005 * pull
    tone = 0.84 + 0.20 * puff - 0.26 * line + 0.07 * wrinkle + 0.05 * grain(even, 0.09, 15)
    zh, metal, zt = _zip(x, y, front, 1.440, hem + 0.040)
    h, tone = h + zh, tone * zt
    color = look["jacket"] * tone[:, None]
    ribs = np.maximum(step(hem + 0.040, hem + 0.036, y) * (arm < 0.5), step(cuff + 0.050, cuff + 0.046, y) * (arm >= 0.5))
    rh, rt, _ = rib_knit(u, y, 0.0100, 0.0070, 7)
    h = h * (1 - ribs) + rh * ribs
    color = color * (1 - ribs)[:, None] + look["trim"] * (rt * ribs)[:, None]
    color = color * (1 - metal)[:, None] + srgb("#8d8f92") * metal[:, None]
    return Coat(color, (0.56 - 0.08 * puff) * (1 - ribs) + 0.94 * ribs - 0.22 * metal, h, 0.85 * metal)


def racing_jacket(tx, look, hem=0.90, cuff=0.885):
    """A sleek zipped jacket of the sixties: stripes down the sleeves and one band across the chest."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    u, arm = _round_the_body(tx)
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, _ = gabardine(tx.cloth, 7, 0.0050)
    even, apart = np.stack([np.abs(x), y, z], 1), step(0.085, 0.125, np.abs(x))
    ring = creases(even, 0.034, 31, (0.55, 1.5, 0.55), 2.6)
    slant = creases(np.stack([np.abs(x) + 0.45 * y, y, z], 1), 0.052, 35, (1.25, 0.60, 1.0), 2.6) * apart
    fold = ring * arm * (0.35 + 0.9 * ridge(y - 1.12, 0.10) + 0.6 * ridge(y - 1.36, 0.07)) + slant * trunk * 0.7
    h, tone = h + 0.0017 * fold, tone * (1 + 0.09 * (fold - 0.3))
    outer = step(0.70, 0.80, f["bind_normal"][:, 0] * np.sign(x)) * step(0.5, 0.7, arm)
    stripe = outer * np.maximum(step(0.0065, 0.0050, np.abs(z - 0.012)), step(0.0065, 0.0050, np.abs(z + 0.010)))
    chest = trunk * np.maximum(step(0.019, 0.017, np.abs(y - 1.292)), step(0.0050, 0.0035, np.abs(y - 1.256)))
    second = np.maximum(stripe, chest)[:, None]
    h += 0.0004 * np.maximum(stripe, chest)
    side = np.where(np.abs(f["bind_normal"][:, 0]) > 0.6, z - np.interp(y, [0.86, 1.05, 1.30, 1.44], [0.004, 0.008, 0.006, -0.012]), 1.0)
    for d, k in ((side, trunk), ((arm - 0.50) * 0.055, step(1.18, 1.24, y)), (y - hem - 0.034, trunk)):
        sh, st = seam(d, y + z, stitch_at=None)
        h, tone = h + k * sh, tone * (1 - k * (1 - st))
    for s in (-1, 1):  # slanting zipped pockets
        p, q = s * x - 0.090, y - 1.120
        along, off = p * 0.34 + q * 0.94, p * 0.94 - q * 0.34
        slot = front * step(0.062, 0.058, np.abs(along))
        h += slot * (0.0010 * ridge(np.abs(off) - 0.0050, 0.0022) - 0.0010 * ridge(off, 0.0022))
        tone *= 1 - 0.55 * slot * ridge(off, 0.0022)
    zh, metal, zt = _zip(x, y, front, 1.440, hem + 0.004)
    h, tone = h + zh, tone * zt * (1 + 0.05 * grain(even, 0.14, 15))
    color = (look["jacket"] * (1 - second) + look["pattern"] * second) * tone[:, None]
    color = color * (1 - metal)[:, None] + srgb("#8d8f92") * metal[:, None]
    return Coat(color, np.clip(0.74 + 0.06 * fold, 0, 1) - 0.30 * metal, h, 0.85 * metal)


def stand_collar(tx, look, key="jacket"):
    h, tone, rough = gabardine(tx.cloth, 5, 0.0050)
    x, y, z = tx.bind.T
    fold = creases(tx.bind, 0.024, 41)
    return Coat(look[key] * (tone * (1 + 0.10 * (fold - 0.35)))[:, None], rough - 0.10, h + 0.0014 * fold)


def felt(tx, look):
    """A brushed felt hat with a corded band, a little lighter where hands have held it."""
    f = tx.fields
    h, tone, rough = wool_felt(tx.bind, 61)
    band = step(0.0070, 0.0050, f["reach"]) * step(0.0060, 0.0080, f["rise"]) * step(0.0300, 0.0275, f["rise"])
    cord = 0.5 + 0.5 * np.sin(2 * np.pi * (f["rise"] * 1.6 + f["turn"] * 0.09) / 0.0075)
    rub = 0.5 * ridge(f["reach"] - 0.046, 0.008) + 0.35 * step(0.075, 0.095, f["rise"])
    color = look["hat"] * (tone * (1 + 0.22 * rub * (0.6 + 0.4 * grain(tx.bind, 0.02, 9))))[:, None]
    color = color * (1 - band)[:, None] + look["hatband"] * ((0.70 + 0.40 * cord) * band)[:, None]
    return Coat(color, rough, h + band * (0.0012 + 0.0008 * cord))


def long_sock(tx, look):
    """A knee sock with a plain cable up its outer side."""
    y, u = tx.bind[:, 1], tx.fields["turn_m"]
    h, tone, rough = rib_knit(u, y, 0.0090, 0.0064, 9)
    lane = (u - 0.030) / 0.022
    cable = step(1.0, 0.85, np.abs(lane))
    twist = np.maximum(ridge(lane * 0.62 - 0.38 * np.sin(np.pi * y / 0.030), 0.30), ridge(lane * 0.62 + 0.38 * np.sin(np.pi * y / 0.030), 0.30))
    h, tone = h * (1 - cable) + cable * 0.0024 * twist, tone * (1 - cable) + cable * (0.66 + 0.40 * twist)
    return Coat(look["sock"] * (tone * (1 + 0.06 * grain(tx.bind, 0.03, 4)))[:, None], rough, h)


def scarf(tx, look):
    """A printed wool square: dots on the ground, a plain border between two lines."""
    r, k = tx.fields["round_m"], tx.fields["back_m"]
    c = tx.cloth
    h = 0.00015 * noise(c, 0.005, 3)
    fold = creases(tx.bind, 0.030, 71, (1.0, 1.0, 0.7), 2.4)
    # Dots at even distances over the whole head: counted along the cloth's own rows they would close up to rings behind.
    way = tx.bind - np.array([0, 1.640, 0.0])
    far = np.linalg.norm(way, axis=1)
    i = np.arange(230) + 0.5
    high, turn = 1 - 2 * i / len(i), i * math.pi * (1 + math.sqrt(5))
    places = np.stack([np.sqrt(1 - high**2) * np.cos(turn), high, np.sqrt(1 - high**2) * np.sin(turn)], 1)
    near = np.concatenate([(part @ places.T).max(1) for part in np.array_split(way / far[:, None], max(len(way) // 20000, 1))])
    dots = ridge(np.arccos(np.clip(near, -1, 1)) * far, 0.0050)
    border = step(0.030, 0.027, k)
    lines = step(0.0030, 0.0016, np.abs(k - 0.030)) + step(0.0024, 0.0012, np.abs(k - 0.022))
    second = np.clip(step(0.35, 0.55, dots) * (1 - border) + lines, 0, 1)[:, None]
    tone = (1 + 0.16 * (fold - 0.3)) * (1 + 0.05 * grain(tx.bind, 0.04, 8))
    return Coat((look["scarf"] * (1 - second) + look["dots"] * second) * tone[:, None], np.full(len(r), 0.88), h + 0.0016 * fold)


# --- parts -----------------------------------------------------------------------------------------------------------
def anorak(tx, look, hem=0.86, waist=1.055, cuff=0.885):
    """A gabardine pull-over anorak: yoke, chest pouch with a flap, laced neck, drawcord, buttoned cuffs."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    arm = f["arm"]
    front = (1 - step(0.3, 0.6, arm)) * step(-0.01, 0.015, f["bind_normal"][:, 2])
    trunk = 1 - step(0.35, 0.6, arm)
    h, tone, rough = gabardine(c, 1)
    color = np.tile(look["jacket"], (len(c), 1))
    # Creases: rings round the sleeves, strongest at elbow and armpit; slanting ones on the trunk, bunched at the cord.
    # Both sleeves share one place on the sheet, so the trunk's creases have to be the same on both sides where they meet.
    even, apart = np.stack([np.abs(x), y, z], 1), step(0.085, 0.125, np.abs(x))
    ring = creases(even, 0.030, 31, (0.55, 1.5, 0.55))
    slant = creases(np.stack([x + 0.45 * y * np.sign(x), y, z], 1), 0.044, 35, (1.25, 0.60, 1.0)) * (1 - apart)
    slant += creases(np.stack([np.abs(x) + 0.45 * y, y, z], 1), 0.044, 35, (1.25, 0.60, 1.0)) * apart
    much = arm * (0.45 + 0.9 * ridge(y - 1.12, 0.10) + 0.7 * ridge(y - 1.36, 0.07) + 0.6 * ridge(y - 0.93, 0.05))
    less = trunk * (0.40 + 0.6 * ridge(y - 1.10, 0.05) + 0.7 * ridge(y - 1.30, 0.10) * step(0.09, 0.16, np.abs(x)) + 0.5 * ridge(y - 0.96, 0.07))
    fold = ring * much + slant * less
    h += 0.0019 * fold
    tone *= 1 + 0.10 * (fold - 0.35)
    # Seams: down the sides, round the armholes.
    middle = np.interp(y, [0.86, 1.05, 1.30, 1.44], [0.004, 0.008, 0.006, -0.012])
    side = np.where(np.abs(f["bind_normal"][:, 0]) > 0.6, z - middle, 1.0)
    sh, st = seam(side, y)
    h, tone = h + trunk * sh, tone * (1 - trunk * (1 - st))
    hole = (arm - 0.50) * 0.055
    sh, st = seam(hole, y + z)
    near = step(1.18, 1.24, y)
    h, tone = h + near * sh, tone * (1 - near * (1 - st))
    # Yoke across chest and back, with a doubled layer above it.
    yoke = 1.352 + 0.018 * np.abs(x) / 0.18 - 0.012 * front
    sh, st = seam(y - yoke, x)
    h += trunk * (sh + 0.0009 * step(-0.001, 0.0018, y - yoke))
    tone *= 1 - trunk * (1 - st)
    # Chest pouch: a big patch pocket whose flap buttons down.
    d = box(x, y, 0, 1.185, 0.250, 0.165, 0.016)
    flap = np.maximum(box(x, y, 0, 1.254, 0.256, 0.060, 0.010), y * 0 - 1)
    dip = 1.226 - 0.010 * ridge(x, 0.05)
    flap = np.maximum(np.abs(x) - 0.128, np.maximum(y - 1.284, dip - y))
    sh, st = seam(d + 0.0045, x + y, stitch_at=None)
    row = ridge(d + 0.0055, 0.0014)
    h += front * (0.0016 * step(0.0012, -0.0012, d) - 0.00035 * row)
    tone *= 1 - front * (0.22 * row + 0.35 * ridge(d - 0.0012, 0.0016))
    row = ridge(flap + 0.0060, 0.0014)
    h += front * (0.0022 * step(0.0010, -0.0010, flap) - 0.00035 * row)
    tone *= 1 - front * (0.20 * row + 0.45 * ridge(flap - 0.0014, 0.0020))
    # Neck placket with a cord through eyelets.
    slit = np.where(y > 1.335, np.abs(x - 0.017), np.hypot(x - 0.017, y - 1.335))  # one edge laps over the other
    wing = np.maximum(np.abs(x) - 0.0175, 1.318 - y)
    h += front * (0.0016 * step(0.0012, -0.0012, wing) - 0.0010 * ridge(slit, 0.0020))
    tone *= 1 - front * (0.55 * ridge(slit - 0.0008, 0.0020) + 0.32 * ridge(wing - 0.001, 0.0016) + 0.20 * ridge(wing + 0.0050, 0.0013))
    # Waist cord in its channel, hem band.
    for at, wide in ((waist, 0.0125), (hem + 0.020, 0.0)):
        for off in ((-wide, wide) if wide else (0.0,)):
            sh, st = seam(y - at - off, x + z, stitch_at=None)
            h += trunk * sh * 0.8
            tone *= 1 - trunk * (1 - st) * 0.8
    h += trunk * 0.0011 * ridge(y - waist, 0.0055)
    gather = np.sin(c[:, 0] * 2 * np.pi / 0.021 + 2.5 * noise(c, 0.03, 4)) * ridge(np.abs(y - waist) - 0.026, 0.020)
    h += trunk * 0.0010 * gather
    tone *= 1 + trunk * 0.06 * gather
    # Cuffs: a band and a tab.
    band = arm * step(cuff + 0.036, cuff + 0.030, y)
    h += 0.0009 * band
    line = ridge(y - cuff - 0.033, 0.0016) * step(0.5, 0.8, arm)
    tone *= 1 - 0.30 * line
    # Wear: rubbed pale at elbows, hem and pocket edge; darker where hands go and at the neck.
    elbow = arm * ridge(y - 1.118, 0.055) * step(0.0, -0.02, z)
    rub = np.clip(0.55 * elbow + 0.5 * trunk * ridge(y - hem, 0.012) + 0.4 * front * ridge(flap + 0.001, 0.004), 0, 1) * (0.55 + 0.45 * grain(b, 0.018, 9))
    tone *= 1 + 0.30 * np.clip(rub, 0, 1)
    soil = 0.5 * arm * step(cuff + 0.05, cuff, y) + 0.35 * front * ridge(slit, 0.03) + 0.30 * trunk * step(hem + 0.05, hem, y)
    tone *= 1 - 0.22 * np.clip(soil * (0.6 + 0.6 * grain(b, 0.03, 12)), 0, 1)
    tone *= 1 + 0.06 * grain(even, 0.16, 15)
    color = color * tone[:, None]
    # What sits on the cloth (cord, buttons) is built; here is only the shade it throws.
    under = front * (sum(0.35 * ridge(x - s * (0.013 + 0.010 * step(1.05, 0.96, y)) - 0.002, 0.0045) * step(waist, waist - 0.006, y) * step(0.945, 0.955, y) for s in (-1, 1)))
    for cx, cy in ((-0.085, 1.2385), (0.085, 1.2385), (0.0, 1.3505), (0.0, 1.3885), (0.0, 1.4265)):
        d = np.hypot(x - cx, y - cy)
        under = under + front * 0.55 * ridge(d - 0.0075, 0.0038)
        h -= 0.0008 * front * ridge(d, 0.012)  # the thread pulls the cloth in
    color = color * (1 - np.clip(under, 0, 0.6))[:, None]
    return Coat(color, rough, h)


def anorak_hood(tx, look):
    c, b = tx.cloth, tx.bind
    h, tone, rough = gabardine(c, 5)
    fold = creases(b, 0.028, 41)
    h, tone = h + 0.0022 * fold, tone * (1 + 0.12 * (fold - 0.35))
    sh, st = np.zeros(len(b)), np.ones(len(b))
    mid = ridge(b[:, 0], 0.0020) * step(0.0, -0.03, b[:, 2])
    tone = tone * st * (1 - 0.30 * mid) * (1 + 0.07 * grain(b, 0.05, 3))
    return Coat(look["jacket"] * tone[:, None], rough, h + sh - 0.0006 * mid)


def knit_crown(tx, look, key="cap"):
    """The cap's body: the band's rib carried on upwards; the ribs meet at the top."""
    b, f = tx.bind, tx.fields
    h, tone, rough = rib_knit(f["turn_m"], f["rise_m"], 0.0100, 0.0064, 3)
    top = step(0.125, 0.160, f["rise_m"])
    tone = tone * (1 - 0.25 * top) + 0.20 * top
    return Coat(look[key] * (tone * (1 + 0.09 * grain(b, 0.026, 4)))[:, None], rough, h * (1 - 0.6 * top))


def knit_band(tx, look, key="band"):
    f = tx.fields
    h, tone, rough = rib_knit(f["turn_m"], f["rise_m"], 0.0092, 0.0060, 5)
    return Coat(look[key] * (tone * (1 + 0.06 * grain(tx.bind, 0.03, 6)))[:, None], rough, h)


def pompom(tx, look, key="pompom"):
    """Cut ends of wool yarn, packed tight: pale tips, dark between them."""
    p = tx.bind
    q = p - p.mean(0)
    d = q / np.maximum(np.linalg.norm(q, axis=1, keepdims=True), 1e-6) * 0.030
    ends = 0.55 * noise(d, 0.0032, 1) + 0.45 * noise(d, 0.0052, 2)
    tuft = noise(d, 0.0125, 3)
    tone = 0.60 + 0.42 * step(-0.35, 0.45, ends) + 0.10 * tuft
    return Coat(look.get(key, look["band"]) * tone[:, None], np.full(len(p), 0.98), 0.0021 * ends + 0.0016 * tuft)


def roll_collar(tx, look, key="sweater"):
    f = tx.fields
    h, tone, rough = rib_knit(f["turn_m"], tx.bind[:, 1], 0.0080, 0.0058, 8)
    return Coat(look[key] * (tone * (1 + 0.05 * grain(tx.bind, 0.03, 6)))[:, None], rough, h * 0.9)


def ski_trousers(tx, look, cloth=gabardine, waist=1.055, foot=0.235):
    """Pressed gabardine or wool: a crease down the front, slanted pockets, damp dark ends above the boots."""
    c, b, f = tx.cloth, tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = cloth(c, 21)
    middle = np.interp(y, [0.24, 0.55, 0.80, 1.05], [-0.012, 0.0, 0.002, 0.012])
    side = np.where(np.abs(f["bind_normal"][:, 0]) > 0.6, z - middle, 1.0)
    sh, st = seam(side, y, stitch_at=None)
    h, tone = h + sh, tone * st
    # Creases behind the knee, across the lap, and stacked above the boot.
    back = step(0.02, -0.03, z)
    fold = creases(b, 0.034, 51, (0.60, 1.35, 0.60)) * (0.40 + 1.0 * back * ridge(y - 0.55, 0.09) + 0.7 * ridge(y - 0.86, 0.09) + 1.2 * ridge(y - 0.30, 0.08) + 0.5 * ridge(y - 0.66, 0.08))
    h += 0.0021 * fold
    tone *= 1 + 0.12 * (fold - 0.25)
    leg = np.abs(x) - 0.1
    front = step(-0.01, 0.02, f["bind_normal"][:, 2])
    crease = ridge(leg - 0.004 * np.sin(y * 9), 0.0045) * front * step(0.92, 0.80, y)
    h += 0.0010 * crease
    tone *= 1 + 0.12 * crease
    slant = (np.abs(x) - 0.112) * 0.94 + (y - 0.93) * 0.34
    pocket = ridge(slant, 0.0020) * step(0.855, 0.870, y) * step(1.0, 0.985, y) * front
    h -= 0.0010 * pocket
    tone *= 1 - 0.55 * pocket - 0.12 * front * ridge(slant - 0.006, 0.0014) * step(0.855, 0.870, y) * step(1.0, 0.985, y)
    knee = ridge(y - 0.545, 0.060) * front
    tone *= 1 + 0.16 * knee * (0.6 + 0.4 * grain(b, 0.02, 3)) + 0.06 * grain(b, 0.13, 8)
    wet = step(foot + 0.13, foot, y + 0.02 * grain(b, 0.03, 5))
    tone *= 1 - 0.30 * wet
    rough = rough - 0.10 * wet
    snow = step(0.52, 0.80, grain(b, 0.012, 31) + 0.55 * step(foot + 0.09, foot, y) - 0.25) * step(foot + 0.16, foot + 0.02, y)
    rough = 0.90 + 0.10 * (rough - 0.70)  # wool gabardine is matt, whatever the light does
    color = np.tile(look.get("trousers", np.ones(3)), (len(c), 1)) * (0.88 * tone)[:, None]
    color = color * (1 - 0.0 * snow)[:, None]
    return Coat(color, rough, h)


def boot_upper(tx, look):
    """Waxed brown hide in two pieces, laced over a tongue; scuffed at the toe, wet at the welt."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = leather(b, 41)
    color = np.tile(look["boot"], (len(x), 1))
    cx = 0.1045
    # Creases over the ball of the foot and round the ankle.
    fold = sum(ridge(z - (0.098 + 0.010 * k) - 0.05 * np.abs(x - cx) + 0.012 * noise(b, 0.05, 50 + k), 0.0022) * (0.9 - 0.2 * k) for k in range(3)) * step(0.055, 0.075, y)
    fold += sum(ridge(y - (0.148 + 0.013 * k) - 0.12 * z + 0.006 * noise(b, 0.05, 60 + k), 0.0024) * 0.7 for k in range(3)) * step(0.05, 0.02, z)
    h -= 0.0010 * fold
    tone *= 1 - 0.25 * np.clip(fold, 0, 1)
    # Seams: toe cap, heel counter, the lacing's facings.
    lines = [ridge(z - 0.135 + 0.10 * np.abs(x - cx), 0.0016) * step(0.06, 0.07, y), ridge(z - 0.129 + 0.10 * np.abs(x - cx), 0.0012) * step(0.06, 0.07, y),
             ridge(z + 0.018 + 0.55 * np.maximum(0.12 - y, 0) - 0.25 * np.maximum(y - 0.12, 0), 0.0015) * step(0.19, 0.17, y)]
    for l in lines:
        h -= 0.0005 * l
        tone *= 1 - 0.35 * l
    # Along the instep: tongue, eyelets, crossed laces.
    path = np.interp(z, [0.030, 0.045, 0.075, 0.105], [0.230, 0.165, 0.130, 0.108])
    s = np.where(z > 0.02, 1.0, 0.0) * step(0.10, 0.112, y + (z - 0.03) * 0.15) * step(0.108, 0.098, z)
    s = s * step(-0.2, 0.15, f["bind_normal"][:, 2] + 0.6 * np.maximum(f["bind_normal"][:, 1], 0))
    along = np.hypot(np.maximum(0.105 - z, 0), np.maximum(y - 0.105, 0))
    w = np.abs(x - cx)
    gap = s * step(0.0125, 0.0100, w)
    tone *= 1 - 0.35 * gap
    h -= 0.0012 * gap
    edge = s * ridge(w - 0.0135, 0.0014)
    h += 0.0007 * edge
    tone *= 1 - 0.22 * s * ridge(w - 0.0300, 0.0013) - 0.2 * edge
    pitch = 0.0165
    k = along / pitch
    on_row = np.floor(k)
    lace = np.zeros(len(x))
    for sign in (-1, 1):
        t = k % 1
        line = (x - cx) - sign * (t * 2 - 1) * 0.0185
        lace = np.maximum(lace, s * ridge(line, 0.0026) * step(0.0205, 0.0185, w) * (on_row < 7.5))
    eye = s * ridge(np.hypot(w - 0.0195, ((k % 1) - 0.5 + 0.5 * np.sign(0.5 - (k % 1))) * pitch), 0.0040)
    scuff = np.clip(step(0.150, 0.185, z) * 0.8 + 0.35 * ridge(y - 0.06, 0.010) + 0.4 * ridge(np.hypot(z + 0.055, y - 0.075), 0.03), 0, 1) * np.clip(0.5 + 0.9 * grain(b, 0.012, 70), 0, 1)
    color = color * tone[:, None]
    color = color * (1 - 0.55 * scuff)[:, None] + look["scuff"] * (0.55 * scuff)[:, None]
    rough = rough + 0.22 * scuff
    color = color * (1 - eye)[:, None] + srgb("#8d8878") * eye[:, None]
    metal = 0.8 * step(0.5, 0.8, eye)
    twist = 0.75 + 0.35 * np.sin(2 * np.pi * x / 0.0042)
    color = color * (1 - lace)[:, None] + look["lace"] * (lace * twist)[:, None]
    h += 0.0017 * lace + 0.0006 * eye
    rough = rough * (1 - lace) + 0.9 * lace
    if "piping" in look:  # the coloured edge of the sixties, along the shaft's top and the facings
        pipe = np.clip(ridge(y - 0.196 - 0.17 * z, 0.0030) + s * ridge(w - 0.0225, 0.0018), 0, 1)
        color = color * (1 - pipe)[:, None] + look["piping"] * pipe[:, None]
        h += 0.0008 * pipe
    # Snow packed into the welt and lying on the instep.
    up = np.clip(f["bind_normal"][:, 1], 0, 1)
    snow = step(0.30, 0.62, grain(b, 0.018, 81) + 0.75 * step(0.064, 0.050, y) + 0.42 * up * step(0.13, 0.09, y) - 0.30)
    color = color * (1 - 0.88 * snow)[:, None] + srgb("#e4e9f0") * (0.88 * snow)[:, None]
    rough = rough * (1 - snow) + 0.75 * snow
    return Coat(color, np.clip(rough, 0.25, 1), h + 0.0014 * snow, metal * (1 - snow))


def boot_sole(tx, look):
    b, f = tx.bind, tx.fields
    y, z = b[:, 1], b[:, 2]
    h, tone, rough = leather(b, 45)
    layers = ridge((y - 0.0425), 0.0010) + ridge((y - 0.0345), 0.0010) * step(0.02, 0.0, z)
    welt = step(0.041, 0.043, y)
    color = srgb("#2a1a11") * (1 - welt)[:, None] + srgb("#6b4a2e") * welt[:, None]
    stitch = welt * step(0.2, 0.6, np.sin((z + 1.7 * b[:, 0]) * 2 * np.pi / 0.0062)) * ridge(f["edge"] * 0 + (y - 0.0495), 0.004)
    snow = step(0.25, 0.6, grain(b, 0.013, 83) + 0.55 * step(0.043, 0.049, y) - 0.12)
    color = color * (tone * (1 - 0.45 * layers))[:, None] + 0.18 * stitch[:, None]
    color = color * (1 - 0.8 * snow)[:, None] + srgb("#e4e9f0") * (0.8 * snow)[:, None]
    return Coat(color, np.where(snow > 0.5, 0.75, rough + 0.2), h - 0.0006 * layers)


def sock(tx, look):
    f = tx.fields
    h, tone, rough = rib_knit(f["turn_m"], tx.bind[:, 1], 0.0078, 0.0058, 9)
    band = step(0.0, 0.002, np.abs(tx.bind[:, 1] + 0.35 * tx.bind[:, 2] * 0.35 - 0.226) - 0.004)
    color = look["sock"] * band[:, None] + look["ring"] * (1 - band)[:, None]
    snow = step(0.45, 0.75, grain(tx.bind, 0.011, 84))
    color = color * tone[:, None] * (1 - 0.6 * snow)[:, None] + srgb("#e8edf3") * (0.6 * snow)[:, None]
    return Coat(color, rough, h * 0.9)


def leather_glove(tx, look):
    b, f = tx.bind, tx.fields
    h, tone, rough = leather(b, 47, 0.0038)
    color = np.tile(look["glove"], (len(b), 1))
    sh, st = np.zeros(len(b)), np.ones(len(b))
    fold = creases(b, 0.016, 61)
    h, tone = h + 0.0010 * fold, tone * (1 + 0.16 * (fold - 0.35))
    y = b[:, 1]
    band = step(0.868, 0.872, y) * step(0.886, 0.882, y)
    line = ridge(y - 0.868, 0.0014) + ridge(y - 0.886, 0.0014)
    worn = np.clip(0.5 * (f["crest"] > 0) * np.abs(f["crest"]) + 0.3 * grain(b, 0.02, 48), 0, 1)
    color = color * (tone * st * (1 - 0.35 * line) * (1 + 0.55 * worn) * (1 - 0.35 * (f["crest"] < 0) * np.clip(-f["crest"], 0, 1)))[:, None]
    return Coat(color, rough + 0.10, h + sh + 0.0007 * band - 0.0004 * line)


# --- faces -----------------------------------------------------------------------------------------------------------
def knitted_mitten(tx, look):
    """A thick wool mitten: plain knitting with two rounds of dashes behind the knuckles."""
    b = tx.bind
    up = (b[:, 1] - 0.801) * 0.994 - (b[:, 0] - 0.262) * 0.108
    around = np.arctan2(b[:, 2] - 0.035, b[:, 0] - 0.262) * 0.036
    h, tone, rough, col, row = stocking_knit(around, up, 0.0066, 0.0058, 11)
    on = ((row == 4) | (row == 7)) & (col % 3 > 0)
    color = np.where(on[:, None], look["dash"], look["glove"])
    return Coat(color * (tone * (1 + 0.08 * grain(b, 0.02, 48)))[:, None], rough, h * 0.9)


def sample(image: np.ndarray, uv: np.ndarray) -> np.ndarray:
    """Bilinear look-up; V runs up."""
    hgt, wid = image.shape[:2]
    x, y = np.clip(uv[:, 0], 0, 1) * wid - 0.5, (1 - np.clip(uv[:, 1], 0, 1)) * hgt - 0.5
    x0, y0 = np.clip(np.floor(x).astype(int), 0, wid - 2), np.clip(np.floor(y).astype(int), 0, hgt - 2)
    fx, fy = np.clip(x - x0, 0, 1)[:, None], np.clip(y - y0, 0, 1)[:, None]
    return (image[y0, x0] * (1 - fx) + image[y0, x0 + 1] * fx) * (1 - fy) + (image[y0 + 1, x0] * (1 - fx) + image[y0 + 1, x0 + 1] * fx) * fy


def skin_and_hair(tx, look):
    """The face from the CC0 skin photograph, weathered by sun and cold; hair, brows, lashes, stubble and lips on top."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    m = look["marks"]
    side = np.abs(x)
    base = decode(f["skin"])
    # The photograph shows the raw inner edge of the lids; on a light mesh it would run down the cheek as a red line.
    lids = step(0.030, 0.022, np.hypot(side - m["eye_x"], y - m["eye"])) * step(0.03, 0.05, z)
    most = 1.16 * np.median(base[:, [0]] / np.maximum(base[:, 1:], 1e-3), axis=0)
    base[:, 1:] += np.maximum(base[:, [0]] / most - base[:, 1:], 0) * lids[:, None]
    lum = base @ np.array([0.2126, 0.7152, 0.0722])
    detail = sharpen(tx, lum) / np.maximum(lum, 0.05)
    color = base * look.get("skin_tint", np.ones(3)) * (1 + 1.5 * detail.clip(-0.12, 0.12))[:, None]
    # Skin is never one colour: patches of red and yellow a finger wide, a darker band under the eyes, sallow temples.
    warm, cool = grain(b, 0.016, 21), grain(b, 0.011, 22)
    color = color * (1 + warm[:, None] * np.array([0.05, -0.05, -0.08]) + cool[:, None] * np.array([-0.03, 0.02, 0.03]))
    face = step(0.02, 0.06, z)
    ahead = step(0.05, 0.075, z)
    under = ridge(np.hypot((side - m["eye_x"]) * 0.75, y - m["eye"] + 0.0155), 0.0085) * ahead
    color = color * (1 - under[:, None] * np.array([0.13, 0.20, 0.15]))
    red = ridge(np.hypot(side - 0.043, (y - m["cheek"]) * 1.15), 0.024) * ahead * 0.62
    red += ridge(np.hypot(x, y - m["nose"]), 0.0135) * step(0.10, 0.12, z) * 0.80
    red += ridge(side - 0.083, 0.012) * ridge(y - m["eye"] + 0.004, 0.034) * 0.75
    red += ridge(np.hypot(x * 0.7, y - m["mouth"] + 0.034), 0.012) * ahead * 0.25
    red = np.clip(red * look.get("cold", 1.0) * (0.72 + 0.55 * grain(b, 0.009, 3)), 0, 1)
    color = color * (1 + red[:, None] * np.array([0.06, -0.36, -0.34]))
    # Goggles leave their mark: paler round the eyes, tanned below.
    pale = ridge(np.hypot((side - 0.030) * 0.9, (y - m["eye"] - 0.002) * 1.15), 0.024) * ahead * look.get("tan_line", 0.35)
    color = color * (1 + pale[:, None] * np.array([0.07, 0.12, 0.16]))
    freckle = step(0.60, 0.85, noise(b, 0.0030, 23)) * ridge(np.hypot(side - 0.030, y - m["cheek"] - 0.006), 0.026) * ahead * look.get("freckles", 0.25)
    color = color * (1 - freckle[:, None] * np.array([0.22, 0.34, 0.42]))
    lips = f["lips"]
    tone = look.get("lips", np.array([0.80, 0.66, 0.64]))
    grey = color @ np.array([0.2126, 0.7152, 0.0722])
    calm = look.get("lip_calm", 0.45) * lips  # weathered lips are nearly the colour of the skin
    color = color * (1 - calm)[:, None] + (grey[:, None] * np.array([1.22, 0.95, 0.86])) * calm[:, None]
    crease = 0.5 + 0.5 * np.sin(x / 0.0017 + 1.3 * noise(b, 0.004, 6))
    color = color * (1 - lips[:, None]) + color * tone * ((0.90 + 0.16 * crease) * lips)[:, None]
    # The line where the lips meet, and the corners.
    part = f["seam"]
    color = color * ((1 - 0.50 * part) * (1 - 0.14 * f["shade"]))[:, None]
    height = 0.00055 * (detail * 9).clip(-1, 1) + 0.00010 * noise(b, 0.0021, 5) + 0.00012 * noise(b, 0.0040, 7)
    height -= 0.0006 * part - 0.00018 * crease * lips
    # Lines of a life outdoors: brow, corners of the eyes, from nose to mouth.
    age = look.get("lines", 0.45)
    brow_lines = sum(ridge(y - (m["eye"] + 0.044 + 0.0095 * k) - 0.002 * np.sin(x * 70 + k * 2), 0.0014) for k in range(3)) * step(0.045, 0.030, side) * ahead * 0.55
    crow = sum(ridge((y - m["eye"] + 0.001) - (side - 0.046) * t, 0.0010) for t in (-0.55, -0.12, 0.32)) * step(0.047, 0.050, side) * step(0.066, 0.058, side) * step(0.02, 0.045, z)
    fold = ridge(side - np.interp(y, [m["mouth"] - 0.012, m["mouth"] + 0.006, m["nose"] + 0.002], [0.0350, 0.0310, 0.0195]), 0.0022) * step(m["mouth"] - 0.016, m["mouth"] - 0.004, y) * step(m["nose"] + 0.006, m["nose"] - 0.002, y) * ahead
    lines = age * (brow_lines + 0.9 * crow + 0.8 * fold)
    height -= 0.00075 * lines
    color = color * (1 - 0.16 * np.clip(lines, 0, 1))[:, None]
    oily = np.clip(ridge(np.hypot(x * 0.55, y - m["eye"] - 0.052), 0.030) + ridge(np.hypot(x * 1.6, y - m["eye"] + 0.020), 0.028) + 0.6 * ridge(np.hypot(x, y - m["mouth"] + 0.034), 0.014), 0, 1) * ahead
    rough = 0.61 - 0.17 * oily + 0.05 * noise(b, 0.0035, 8) - 0.17 * lips
    if look.get("stubble", 0) > 0:
        beard = step(m["nose"] + 0.012 + 0.45 * np.maximum(side - 0.04, 0), m["nose"] - 0.014 + 0.45 * np.maximum(side - 0.04, 0), y) * step(-0.01, 0.02, z) * step(1.485, 1.515, y) * (1 - lips)
        beard = beard * (1 - 0.55 * ridge(np.hypot(side - 0.036, y - m["cheek"] + 0.012), 0.017))
        dots = 0.55 + 0.45 * noise(b, 0.0017, 9)
        shade = (look["stubble"] * beard * (0.65 + 0.35 * dots))[:, None]
        color = color * (1 - shade) + (look["hair"] * 0.6 + np.array([0.030, 0.034, 0.040])) * shade
        rough = rough + 0.08 * beard * look["stubble"]
        height += 0.00012 * dots * beard
    # Lids and lashes: a dark, moist edge above, a softer one below.
    lash = f["lash"] * look.get("lash", 1.0)
    color = color * (1 - 0.94 * lash)[:, None] + look["hair"] * (0.10 * lash)[:, None]
    crease_lid = ridge(np.hypot((side - m["eye_x"]) * 0.42, y - m["eye"] - 0.0105), 0.0016) * ahead * step(0.018, 0.022, side) * step(0.050, 0.044, side)
    color = color * (1 - 0.42 * crease_lid)[:, None]
    # Hair: fine strands combed back over the ears and down the nape, a soft uneven edge.
    k = f["hair"]
    around = np.arctan2(x, -z) * 0.085
    lie = np.stack([around + 0.004 * noise(b, 0.03, 11) + 0.35 * (y - 1.62) * np.sign(x) * step(-0.02, 0.05, z), y * 0.10], 1)
    strand = 0.5 * noise(lie, 0.0014, 12) + 0.5 * noise(lie, 0.0031, 13)
    k = np.clip(k * 1.15 + 1.1 * strand * k * (1 - k) * 2, 0, 1)
    hair = look["hair"] * (0.72 + 0.50 * strand + 0.55 * step(0.35, 0.9, strand) + 0.22 * noise(b, 0.02, 14))[:, None]
    color = color * (1 - k)[:, None] + np.maximum(hair, 0.003) * k[:, None]
    height = height * (1 - k) + 0.0010 * strand * k
    rough = rough * (1 - k) + 0.80 * k  # glossier, it mirrors the sky and turns blue, or pale where the sun grazes it
    # Brows: short hairs that rise from the nose and lie down towards the temple.
    s = (side - 0.0135) / 0.034
    arch = m["eye"] + 0.0128 + look.get("brow_lift", 0.0) + look.get("brow_arch", 0.0050) * np.sin(np.clip(s * 1.25, 0, 1.25) * 2.0) - 0.0050 * np.clip(s - 0.55, 0, 1) ** 2 * 4
    thick = look.get("brow_width", 0.0046) * np.interp(s, [-0.05, 0.12, 0.55, 0.85, 1.05], [0.55, 1.0, 0.85, 0.45, 0.10])
    inside = step(1.15, 0.15, np.abs(y - arch) / np.maximum(thick, 1e-4)) * step(-0.12, 0.16, s) * step(1.10, 0.80, s) * ahead
    lean = np.interp(s, [0, 0.35, 1], [1.2, 0.45, 0.12])
    hairs = noise(np.stack([(side - lean * (y - arch)) * 1.0, (y - arch) * 0.16 + side * 0.05], 1), 0.00090, 31)
    ragged = inside + 0.55 * noise(b, 0.0024, 32) * inside * (1 - inside) * 4
    brow = np.clip(ragged * (1.15 + 0.42 * hairs), 0, 1) * look.get("brow", 0.92)
    color = color * (1 - brow)[:, None] + look["hair"] * (0.48 * brow)[:, None]
    height += 0.00045 * brow * (0.5 + hairs)
    rough = rough * (1 - brow) + 0.6 * brow
    return Coat(color, np.clip(rough, 0.2, 1), height)


def sharpen(tx, values: np.ndarray, rounds: int = 6) -> np.ndarray:
    """Fine detail of a painted field: itself minus its blurred self on the sheet."""
    size = tx.grid
    a, on = np.zeros(size), np.zeros(size)
    a[tx.rows, tx.cols], on[tx.rows, tx.cols] = values, 1
    for _ in range(rounds):
        s = a * on
        t, n = s * 2, on * 2
        for d, ax in ((1, 0), (-1, 0), (1, 1), (-1, 1)):
            t, n = t + np.roll(s, d, ax), n + np.roll(on, d, ax)
        a = np.where(n > 0, t / np.maximum(n, 1), 0)
    return values - a[tx.rows, tx.cols]


def eyeball(tx, look):
    """A moist eye: a white that yellows and reddens to the corners, a dark-rimmed iris with fibres, a wide shadow under the lid."""
    p = tx.fields["pupil"]
    ahead = np.array([0.0, -0.05, 1.0])
    ahead /= np.linalg.norm(ahead)
    r = np.linalg.norm(p - (p @ ahead)[:, None] * ahead, axis=1)
    a = np.arctan2(p[:, 1], p[:, 0])
    iris, pupil = 0.0059, 0.0027
    ring = np.stack([a * 0.011, r * 0.30], 1)
    fibre = 0.6 * noise(ring, 0.00085, 3) + 0.4 * noise(ring, 0.0019, 4)
    corner = step(0.0055, 0.0135, np.abs(p[:, 0]))
    vein = step(0.55, 0.85, 1 - np.abs(noise(np.stack([p[:, 0] * 0.5, p[:, 1]], 1), 0.0016, 5))) * corner
    white = srgb("#a69c92") * (1 - 0.30 * corner)[:, None] * (1 - vein[:, None] * np.array([0.02, 0.22, 0.24]))
    inner = ridge(np.abs(p[:, 0]) - 0.0150, 0.0022)
    white = white * (1 - inner[:, None]) + srgb("#93695f") * inner[:, None]
    colour = look["eyes"] * (0.62 + 0.50 * fibre + 0.35 * ridge(r - 0.0032, 0.0010))[:, None]
    colour = colour + srgb("#7d5a34") * (0.35 * ridge(r - 0.0026, 0.0007))[:, None]
    colour = colour * (1 - 0.86 * step(iris - 0.0013, iris - 0.0001, r))[:, None]
    k = step(iris + 0.0005, iris - 0.0004, r)[:, None]
    out = white * (1 - k) + colour * k
    out = out * (1 - step(pupil + 0.0003, pupil - 0.0003, r))[:, None] + 0.003
    # The upper lid and its lashes shade the top of the eye; the snow lights the lower half.
    lid = step(-0.0022, 0.0040, p[:, 1])
    out = out * (1 - 0.74 * lid)[:, None] * (1 + 0.12 * step(0.0, -0.004, p[:, 1]))[:, None]
    glint = ridge(np.hypot(p[:, 0] + 0.0034 * look.get("glint", 1.0), p[:, 1] - 0.0004), 0.00080)
    out = out + 0.95 * glint[:, None]
    # Behind the lids it has the colour of skin: a light mesh cuts the lids short here and there.
    hidden = np.maximum(step(-0.0050, -0.0062, p[:, 1]), np.maximum(step(0.0066, 0.0078, p[:, 1]), step(0.0140, 0.0152, np.abs(p[:, 0]))))[:, None]
    out = out * (1 - hidden) + srgb("#b98a72") * look.get("skin_tint", np.ones(3)) * hidden
    return Coat(out, np.full(len(r), 0.09), np.zeros(len(r)))


def hand_cuff(tx, look):
    """The knitted cuff of a mitten."""
    h, tone, rough = rib_knit(tx.fields["turn"] * 0.038, tx.bind[:, 1], 0.0080, 0.0058, 9)
    return Coat(look["cuff"] * (tone * (1 + 0.06 * grain(tx.bind, 0.02, 6)))[:, None], rough, h * 0.9)


def ankle_strap(tx, look):
    b = tx.bind
    h, tone, rough = leather(b, 49)
    e = tx.fields["edge"]
    buckle = np.maximum(np.abs(b[:, 2] - 0.012) - 0.011, np.abs(b[:, 1] - 0.157) - 0.013) + 10 * (b[:, 0] < 0.12)
    frame = ridge(buckle + 0.002, 0.0018)
    color = 0.8 * look["boot"] * (tone * (1 - 0.3 * ridge(e - 0.0035, 0.0010)))[:, None]
    color = color * (1 - frame)[:, None] + srgb("#8f8c84") * frame[:, None]
    return Coat(color, rough * (1 - frame) + 0.35 * frame, h + 0.0012 * frame, 0.9 * frame)
