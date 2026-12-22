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
    ring = creases(b, 0.030, 31, (0.55, 1.5, 0.55))
    slant = creases(np.stack([x + 0.45 * y * np.sign(x), y, z], 1), 0.044, 35, (1.25, 0.60, 1.0))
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
    slit = np.where(y > 1.335, np.abs(x), np.hypot(x, y - 1.335))
    wing = np.maximum(np.abs(x) - 0.026, 1.318 - y)
    h += front * (0.0010 * step(0.0012, -0.0012, wing) - 0.0016 * ridge(slit, 0.0028))
    tone *= 1 - front * (0.65 * ridge(slit, 0.0030) + 0.30 * ridge(wing - 0.001, 0.0015) + 0.18 * ridge(wing + 0.005, 0.0013))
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
    tone *= 1 + 0.06 * grain(b, 0.16, 15)
    color = color * tone[:, None]
    cord = look.get("cord", srgb("#cfc4a6"))
    for k, cy in enumerate((1.345, 1.372, 1.399, 1.426)):  # lacing
        for s in (-1, 1):
            on = front * ridge(np.hypot(x - s * 0.013, y - cy), 0.0042)
            color = color * (1 - on)[:, None] + srgb("#6d6a63") * on[:, None]
            h += 0.0008 * on
        for s in (-1, 1):
            t = np.clip((x * s + 0.013) / 0.026, 0, 1)
            on = front * ridge(y - (cy + 0.027 * t), 0.0022) * step(0.0145, 0.0125, np.abs(x)) * (k < 3)
            color = color * (1 - on)[:, None] + cord * (on * (0.8 + 0.3 * np.sin(2 * np.pi * x / 0.004)))[:, None]
            h += 0.0011 * on
    for s in (-1, 1):  # the drawcord's two ends
        sway = s * (0.012 + 0.018 * step(1.05, 0.96, y)) + 0.004 * np.sin(y * 60 + s)
        on = front * ridge(x - sway, 0.0026) * step(waist + 0.004, waist, y) * step(0.952, 0.957, y)
        knot = front * ridge(np.hypot(x - sway, (y - 0.958) * 0.7), 0.0052)
        on = np.maximum(on, knot)
        color = color * (1 - on)[:, None] + cord * (on * (0.85 + 0.25 * np.sin(2 * np.pi * y / 0.005)))[:, None]
        h += 0.0018 * on
    horn = srgb("#4a3527")
    spots = [(-0.085, 1.240), (0.085, 1.240)]
    for cx, cy in spots:
        bh, on, shade = button(x, y, cx, cy)
        on = on * front
        h = h * (1 - on) + (h + bh) * on
        color = color * (1 - on)[:, None] + horn * (on * shade)[:, None]
        rough = rough * (1 - on) + 0.32 * on
    on = arm * ridge(np.hypot(y - cuff - 0.017, f["wrist_turn"] * 0.045), 0.0075)
    on = step(0.35, 0.6, on)
    h += 0.0015 * on
    color = color * (1 - on)[:, None] + horn * on[:, None]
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
    b, f = tx.bind, tx.fields
    u, v = f["turn_m"], f["rise_m"]
    h, tone, rough, _, _ = stocking_knit(u, v, 0.0082, 0.0058, 3)
    tone = tone * (1 + 0.08 * grain(b, 0.03, 4))
    row = 0.5 + 0.5 * np.cos(2 * np.pi * f["rise_m"] / 0.0058)
    return Coat(look[key] * (tone * (0.93 + 0.14 * row))[:, None], rough, h * 2.4)


def knit_band(tx, look, key="band"):
    f = tx.fields
    h, tone, rough = rib_knit(f["turn_m"], f["rise_m"], 0.0092, 0.0060, 5)
    return Coat(look[key] * (tone * (1 + 0.06 * grain(tx.bind, 0.03, 6)))[:, None], rough, h)


def pompom(tx, look, key="pompom"):
    p = tx.bind
    strand = np.abs(noise(p, 0.0040, 1)) + 0.6 * np.abs(noise(p, 0.0085, 2))
    return Coat(look.get(key, look["band"]) * (0.55 + 0.75 * strand)[:, None], np.full(len(p), 0.97), 0.0022 * strand)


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
    fold = creases(b, 0.034, 51, (0.60, 1.35, 0.60)) * (0.25 + 0.8 * back * ridge(y - 0.55, 0.09) + 0.55 * ridge(y - 0.90, 0.07) + 0.9 * ridge(y - 0.30, 0.07))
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
    color = np.tile(look.get("trousers", np.ones(3)), (len(c), 1)) * tone[:, None]
    color = color * (1 - 0.0 * snow)[:, None]
    return Coat(color, rough, h)


def boot_upper(tx, look):
    """Waxed brown hide in two pieces, laced over a tongue; scuffed at the toe, wet at the welt."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    h, tone, rough = leather(b, 41)
    color = np.tile(srgb("#4a2a18"), (len(x), 1))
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
    color = color * (1 - 0.55 * scuff)[:, None] + srgb("#7d5a3e") * (0.55 * scuff)[:, None]
    rough = rough + 0.22 * scuff
    color = color * (1 - eye)[:, None] + srgb("#8d8878") * eye[:, None]
    metal = 0.8 * step(0.5, 0.8, eye)
    twist = 0.75 + 0.35 * np.sin(2 * np.pi * x / 0.0042)
    color = color * (1 - lace)[:, None] + srgb("#b7a07a") * (lace * twist)[:, None]
    h += 0.0017 * lace + 0.0006 * eye
    rough = rough * (1 - lace) + 0.9 * lace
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
    color = srgb("#c9c2b2") * band[:, None] + srgb("#8f3a32") * (1 - band)[:, None]
    snow = step(0.45, 0.75, grain(tx.bind, 0.011, 84))
    color = color * tone[:, None] * (1 - 0.6 * snow)[:, None] + srgb("#e8edf3") * (0.6 * snow)[:, None]
    return Coat(color, rough, h * 0.9)


def leather_glove(tx, look):
    b, f = tx.bind, tx.fields
    h, tone, rough = leather(b, 47, 0.0038)
    color = np.tile(srgb("#6e4526"), (len(b), 1))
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
def sample(image: np.ndarray, uv: np.ndarray) -> np.ndarray:
    """Bilinear look-up; V runs up."""
    hgt, wid = image.shape[:2]
    x, y = np.clip(uv[:, 0], 0, 1) * wid - 0.5, (1 - np.clip(uv[:, 1], 0, 1)) * hgt - 0.5
    x0, y0 = np.clip(np.floor(x).astype(int), 0, wid - 2), np.clip(np.floor(y).astype(int), 0, hgt - 2)
    fx, fy = np.clip(x - x0, 0, 1)[:, None], np.clip(y - y0, 0, 1)[:, None]
    return (image[y0, x0] * (1 - fx) + image[y0, x0 + 1] * fx) * (1 - fy) + (image[y0 + 1, x0] * (1 - fx) + image[y0 + 1, x0 + 1] * fx) * fy


def skin_and_hair(tx, look):
    """The face from the CC0 skin photograph, reddened by the cold; cropped hair, brows, stubble and lips on top."""
    b, f = tx.bind, tx.fields
    x, y, z = b.T
    base = decode(f["skin"])
    lum = base @ np.array([0.2126, 0.7152, 0.0722])
    # The photographs carry a cap of cropped hair: give the scalp and temples skin colour before the hair goes on.
    color = base * look.get("skin_tint", np.ones(3))
    m = look["marks"]
    red = ridge(np.hypot(np.abs(x) - 0.040, (y - m["cheek"]) * 1.1), 0.026) * step(0.05, 0.075, z) * 0.55
    red += ridge(np.hypot(x, y - m["nose"]), 0.015) * step(0.10, 0.12, z) * 0.75
    red += ridge(np.abs(x) - 0.083, 0.010) * ridge(y - m["eye"] + 0.004, 0.030) * 0.6
    red = np.clip(red * look.get("cold", 1.0) * (0.75 + 0.5 * grain(b, 0.012, 3)), 0, 1)
    color = color * (1 + red[:, None] * np.array([0.10, -0.30, -0.26]))
    lips = f["lips"]
    color = color * (1 - lips[:, None]) + color * (look.get("lips", np.array([1.0, 0.72, 0.72])) * lips[:, None])
    if look.get("stubble", 0) > 0:
        beard = step(m["nose"] - 0.006, m["nose"] - 0.026, y) * step(0.0, 0.03, z) * step(1.50, 1.52, y) * (1 - lips)
        beard = np.maximum(beard, ridge(np.hypot(x * 0.8, y - m["mouth"] - 0.017), 0.013))
        dots = 0.6 + 0.4 * noise(b, 0.0022, 9)
        color = color * (1 - look["stubble"] * beard * dots)[:, None] ** np.array([1.0, 0.92, 0.85])
    height = 0.00035 * (sharpen(tx, lum) * 6).clip(-1, 1) + 0.00006 * noise(b, 0.0018, 5)
    rough = np.full(len(x), 0.52) - 0.10 * ridge(np.hypot(x, y - m["eye"] - 0.05), 0.045) * step(0.06, 0.09, z) - 0.14 * lips
    # Lashes: the edge of each lid.
    lash = f["lash"]
    color = color * (1 - 0.86 * lash)[:, None] + look["hair"] * (0.25 * lash)[:, None]
    # Hair: strands that fall from the crown.
    k = f["hair"]
    around = np.arctan2(x, -(z - 0.0)) * 0.085
    along = np.hypot(x, np.hypot(z, np.maximum(y - 1.60, 0)))
    s = np.stack([around + 0.10 * noise(b, 0.05, 11) * 0.05, y * 0.16], 1)
    strand = 0.55 * noise(s, 0.0022, 12) + 0.45 * noise(s, 0.0048, 13)
    k = np.clip(k + 0.35 * strand * 4 * k * (1 - k), 0, 1)
    hair = look["hair"] * (0.80 + 0.55 * strand + 0.25 * noise(b, 0.025, 14))[:, None]
    color = color * (1 - k)[:, None] + np.maximum(hair, 0.002) * k[:, None]
    height = height * (1 - k) + 0.0011 * strand * k
    rough = rough * (1 - k) + 0.50 * k
    brow = np.clip(f["brow"], 0, 1)
    brow = np.clip(brow * 1.5, 0, 0.94)
    color = color * (1 - brow)[:, None] + look["hair"] * (brow * 0.75)[:, None]
    return Coat(color, rough, height + 0.0002 * brow * noise(b, 0.0025, 2))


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
    p = tx.fields["pupil"]
    ahead = np.array([0.0, -0.04, 1.0])
    ahead /= np.linalg.norm(ahead)
    r = np.linalg.norm(p - (p @ ahead)[:, None] * ahead, axis=1)
    a = np.arctan2(p[:, 1], p[:, 0])
    iris, pupil = 0.0061, 0.0023
    fibre = noise(np.stack([a * 0.02, r * 0.35], 1), 0.0012, 3)
    white = srgb("#d9d2ca") * (1 - 0.22 * step(0.006, 0.014, np.abs(p[:, 0])))[:, None] * np.array([1.0, 0.95, 0.93])
    colour = look["eyes"] * (1.0 + 0.55 * fibre + 0.6 * ridge(r - 0.0033, 0.0011))[:, None]
    colour = colour * (1 - 0.65 * step(iris - 0.0012, iris, r))[:, None]
    k = step(iris + 0.0004, iris - 0.0003, r)[:, None]
    out = white * (1 - k) + colour * k
    out = out * (1 - step(pupil + 0.0003, pupil - 0.0003, r))[:, None] + 0.004
    # The reflection of the snow: a soft light in the lower half, a bright spot above.
    glint = ridge(np.hypot(p[:, 0] - 0.0018, p[:, 1] - 0.0030), 0.0011)
    out = out + 0.75 * glint[:, None]
    return Coat(out, np.full(len(r), 0.12), np.zeros(len(r)))
