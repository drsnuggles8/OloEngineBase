"""Trim sheets for the slopes: piste furniture, signs and the props beside a run (#2147 part 2).

Three sheets, painted by the same means as kestrel_scans' own (CC0 scans plus seeded wear):

- TrimSlope: sign paint on steel, poles, planks, rope and cloth, for whatever stands on a piste.
- TrimSigns: every lettered board, disc and plate of the lifts and slopes. All of it is cells.
- TrimProps: striped canvas, varnished beech, barrel staves, tin and blanket.

Importing this module adds the sheets to kestrel_scans.TRIMS and SETS and to kestrel_materials.LIBRARY, so a
generator imports it before it names a band ("TrimSigns:discBlue"). Build the maps with
build_slope_sheets.py. The layout is in kestrel_scans' units (SHEET rows, 512 to the metre), whatever
resolution the maps are written at.

Lettering is German, as a valley in Austria had it, and names no real place, maker or run. No prices.
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_scans as scans
from kestrel_materials import LIBRARY, _m, value_noise
from kestrel_scans import SHEET, SHEET_METRES, Band, Sheet, Surface, _stack, blank, blur, edge_worn, fit, gradient, noise, scan

TRIMS = {
    "TrimSlope": {
        **_stack(("blue", 64), ("red", 64), ("black", 64), ("white", 64), ("yellow", 64), ("pole", 80), ("plank0", 96), ("plank1", 96), ("larch", 64), ("cane", 32), ("rope", 32), ("iron", 48), ("zinc", 48)),
        "flagCheck": Band(816, 1024, (0, 256)),
        "flagRed": Band(816, 1024, (256, 512)),
        "tarp": Band(816, 1024, (512, 768)),
        "burlap": Band(816, 1024, (768, 1024)),
    },
    "TrimSigns": {
        "schlepplift": Band(0, 128, (0, 640)),
        "seillift": Band(0, 128, (640, 1024)),
        "doppellift": Band(128, 256, (0, 640)),
        "loslassen": Band(128, 256, (640, 1024)),
        "arrowBlue": Band(256, 352, (0, 448)),
        "arrowRed": Band(256, 352, (448, 896)),
        "arrowBlack": Band(352, 448, (0, 448)),
        "arrowHut": Band(352, 448, (448, 896)),
        "arrowLift": Band(448, 544, (0, 448)),
        "arrowSchool": Band(448, 544, (448, 896)),
        "levelLow": Band(256, 320, (896, 1024)),
        "levelMid": Band(320, 384, (896, 1024)),
        "levelHigh": Band(384, 448, (896, 1024)),
        "hydrant": Band(448, 544, (896, 1024)),
        "discBlue": Band(544, 736, (0, 192)),
        "discRed": Band(544, 736, (192, 384)),
        "discBlack": Band(544, 736, (384, 576)),
        "clock": Band(544, 736, (576, 768)),
        "discBack": Band(544, 736, (768, 960)),
        "avalanche": Band(736, 960, (0, 288)),
        "closed": Band(736, 960, (288, 608)),
        "queue": Band(736, 960, (608, 832)),
        "gauge": Band(736, 960, (832, 1024)),
        **{f"number{k + 1}": Band(960, 1024, (k * 128, k * 128 + 128)) for k in range(8)},
    },
    "TrimProps": _stack(("canvasRed", 224), ("canvasBlue", 224), ("canvasGreen", 224), ("beech", 64), ("oak", 96), ("hoop", 32), ("tin", 64), ("blanket", 96)),
}
scans.TRIMS.update(TRIMS)
for _name, _what in (("TrimSlope", "Sign paint, poles, planks, rope and cloth of the piste"), ("TrimSigns", "Lettered boards, discs and plates"), ("TrimProps", "Striped canvas, beech, staves, tin and blanket")):
    LIBRARY[_name] = _m(_name, _what, repeat=SHEET_METRES, size=1024 * getattr(scans, "MAP_SCALE", 1), maps=_name, scanned=True, sheet=True)


def px() -> float:
    """How many working pixels one of today's 1,024-per-metre working pixels is."""
    return float(getattr(scans, "MAP_SCALE", 1))


# --- lettering ----------------------------------------------------------------------------------
# The signwriter's grotesque of kestrel_scans, with the letters it lacks and widths of its own.

MORE = {
    "J": [[(3.4, 6), (3.4, 1.2), (2.5, 0), (1.0, 0), (0.1, 1.1)]],
    "M": [[(0, 0), (0, 6), (2.4, 1.6), (4.8, 6), (4.8, 0)]],
    "V": [[(0, 6), (2, 0), (4, 6)]],
    "W": [[(0, 6), (1.35, 0), (2.7, 5), (4.05, 0), (5.4, 6)]],
    "X": [[(0, 0), (4, 6)], [(0, 6), (4, 0)]],
    "Y": [[(0, 6), (2, 3), (4, 6)], [(2, 3), (2, 0)]],
    "Z": [[(0, 6), (4, 6), (0, 0), (4, 0)]],
    "4": [[(3.0, 0), (3.0, 6), (0, 1.8), (4.2, 1.8)]],
    "6": [[(3.6, 5.2), (2.8, 6), (1.2, 6), (0, 4.6), (0, 1.2), (1, 0), (3, 0), (4, 1.1), (4, 2.5), (3, 3.5), (1, 3.5), (0, 2.4)]],
    "8": [[(1.2, 3.2), (0.3, 4), (0.3, 5.2), (1.2, 6), (2.8, 6), (3.7, 5.2), (3.7, 4), (2.8, 3.2), (1.2, 3.2), (0, 2.2), (0, 1), (1, 0), (3, 0), (4, 1), (4, 2.2), (2.8, 3.2)]],
    "9": [[(0.4, 0.8), (1.2, 0), (2.8, 0), (4, 1.4), (4, 4.8), (3, 6), (1, 6), (0, 4.9), (0, 3.5), (1, 2.5), (3, 2.5), (4, 3.6)]],
    "-": [[(0.4, 2.9), (2.4, 2.9)]],
    "!": [[(0, 6), (0, 1.9)], [(0, 0.05), (0, 0)]],
    ".": [[(0, 0.05), (0, 0)]],
}
GLYPHS = {**scans.GLYPHS, **MORE}
for _umlaut, _base in (("Ä", "A"), ("Ö", "O"), ("Ü", "U")):
    GLYPHS[_umlaut] = GLYPHS[_base] + [[(1.0, 7.35), (1.0, 7.3)], [(3.0, 7.35), (3.0, 7.3)]]


def letters(text: str, height: int, width: int, cap: float, weight: float, x: float = 0.5, y: float = 0.5, spacing: float = 1.75, fit_to: float = 0.90) -> np.ndarray:
    """An anti-aliased mask of `text` with its middle at (x, y) of the picture; narrowed if it would pass `fit_to` of the width."""
    from PIL import Image, ImageDraw

    k = 3
    unit = cap / 6
    wide = {g: max((p[0] for s in GLYPHS[g] for p in s), default=0) - min((p[0] for s in GLYPHS[g] for p in s), default=0) for g in set(text) - {" "}}
    advance = [2.2 if g == " " else wide[g] + spacing for g in text]
    total = (sum(advance) - spacing) * unit
    squeeze = min(1.0, fit_to * width / total)
    image = Image.new("L", (width * k, height * k), 0)
    draw = ImageDraw.Draw(image)
    at = width * x - total * squeeze / 2
    base = height * y + cap / 2
    r = weight / 2
    for g, step in zip(text, advance):
        if g != " ":
            left = min(p[0] for s in GLYPHS[g] for p in s)
            for stroke in GLYPHS[g]:
                points = [((at + (px_ - left) * unit * squeeze) * k, (base - py * unit) * k) for px_, py in stroke]
                draw.line(points, fill=255, width=max(1, round(weight * k)), joint="curve")
                for a, c in points:
                    draw.ellipse((a - r * k, c - r * k, a + r * k, c + r * k), fill=255)
        at += step * unit * squeeze
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


def shapes(height: int, width: int, draw_on) -> np.ndarray:
    """A mask painted by `draw_on(draw, w, h)` at three times the size and reduced."""
    from PIL import Image, ImageDraw

    image = Image.new("L", (width * 3, height * 3), 0)
    draw_on(ImageDraw.Draw(image), width * 3, height * 3)
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


# --- surfaces -----------------------------------------------------------------------------------


def cut(make, rng, height: int, width: int, *args, at: int = 0, **kw) -> Surface:
    """A piece `width` wide out of a full-length strip, so that a cell keeps the scan's own scale."""
    full = 2 * SHEET * int(px())
    return make(rng, height, full, *args, **kw).columns(at, at + width)


def paint(s: Surface, layers, rng=None, relief: float = 0.00012) -> Surface:
    """Sign paint through masks: thick enough to catch the light at its edges, a little uneven."""
    for mask, color in layers:
        tone = 1.0 if rng is None else (0.93 + 0.12 * noise(*mask.shape, 14, rng, 4))[..., None]
        s.color = s.color * (1 - mask[..., None]) + np.asarray(color, np.float32) * tone * mask[..., None]
        s.rough = s.rough * (1 - 0.25 * mask)
        s.slope = s.slope + gradient(relief * blur(mask, 1.0 * px()), 1 / (scans.PIXELS_PER_METRE * 2 * px()))
    return s


def weather(s: Surface, rng, amount: float = 0.5, streaks: float = 0.5) -> Surface:
    """Outdoor years on a board: bleached above, streaked below its fixings, dirty at the lower edge."""
    h, w = s.shape
    down = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    run = value_noise(max(h, w), 90, rng, stretch=(1, 18)).astype(np.float32)[:h, :w]
    streak = np.clip((run - 0.55) * 3.2, 0, 1) * (0.25 + 0.75 * down)
    grime = np.clip((noise(h, w, 6, rng, 5) - 0.44) * 2.0, 0, 1)
    dark = np.clip(streaks * 0.30 * streak + amount * 0.30 * grime + amount * 0.25 * np.clip(down * 6 - 5, 0, 1), 0, 0.8)
    s.color = np.clip(s.color * (1 - dark[..., None]) + np.array([0.20, 0.17, 0.13], np.float32) * (dark * 0.35)[..., None], 0, 1)
    s.rough = np.clip(s.rough + 0.15 * amount * grime, 0, 1)
    return s


def chipped(s: Surface, rng, amount: float, spots=(), rust=(0.26, 0.125, 0.065)) -> Surface:
    """Enamel knocked off at the edges and round the screw holes, with the rust that follows."""
    h, w = s.shape
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    edge = np.minimum(np.minimum(x, w - 1 - x), np.minimum(y, h - 1 - y)) / px()
    ragged = noise(h, w, 26, rng, 5)
    bare = np.clip((amount * 9 - edge + 14 * (ragged - 0.62)) / 3, 0, 1)
    for cx, cy, r in spots:
        d = np.hypot(x - cx * w, y - cy * h) / px()
        bare = np.maximum(bare, np.clip((r * (0.55 + 0.9 * ragged) - d) / 2.5, 0, 1))
    halo = np.clip(blur(bare, 7 * px()) * 1.7, 0, 1) * (1 - bare)
    tone = np.asarray(rust, np.float32) * (0.65 + 0.8 * noise(h, w, 70, rng, 3))[..., None]
    s.color = s.color * (1 - bare[..., None]) + tone * bare[..., None]
    s.color = s.color * (1 - 0.35 * halo[..., None]) + np.asarray(rust, np.float32) * (0.35 * halo[..., None])
    s.rough = np.clip(s.rough * (1 - bare) + 0.9 * bare, 0, 1)
    s.slope = s.slope + gradient(-0.0005 * blur(bare, 0.8 * px()), 1 / (scans.PIXELS_PER_METRE * 2 * px()))
    return s


def screws(s: Surface, spots, radius: float = 7.0) -> Surface:
    """Slotted screw heads: nothing here has a cross-head."""
    h, w = s.shape
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    for k, (cx, cy) in enumerate(spots):
        dx, dy = (x - cx * w) / px(), (y - cy * h) / px()
        d = np.hypot(dx, dy)
        head = np.clip(radius - d, 0, 1)
        a = 0.6 + 1.9 * k
        slot = np.clip(1.4 - np.abs(dx * math.sin(a) - dy * math.cos(a)), 0, 1) * head
        s.color = s.color * (1 - head[..., None]) + np.array([0.36, 0.34, 0.31], np.float32) * head[..., None]
        s.color = s.color * (1 - 0.75 * slot[..., None])
        s.metal = np.maximum(s.metal * (1 - head), 0.8 * head)
        s.rough = s.rough * (1 - head) + 0.45 * head
        s.slope = s.slope + gradient(0.0016 * np.sqrt(np.clip(1 - (d / radius) ** 2, 0, 1)) - 0.0012 * slot, 1 / (scans.PIXELS_PER_METRE * 2 * px())) * np.clip(radius + 1 - d, 0, 1)[..., None]
    return s


def enamelled(rng, height: int, width: int, color, wear: float = 0.05, at: int = 0) -> Surface:
    """Sign enamel: smooth, glossy, hardly any of the scan's dents."""
    s = cut(scans.enamel, rng, height, width, color, int(rng.integers(0, 1900)), wear, at=at)
    s.slope *= 0.35
    s.rough = np.clip(s.rough - 0.08, 0.2, 1)
    return s


def boarded(rng, height: int, width: int, color, keep: float = 0.60, offset: int = 720) -> Surface:
    """A painted wooden board, a little flaked: what most signs of the period were."""
    full = 2 * SHEET * int(px())
    at = int(rng.integers(0, full - width + 1))
    return scans.painted_wood(rng, height, full, offset, color, keep).columns(at, at + width)


def weave(height: int, width: int, thread: float = 3.4) -> np.ndarray:
    """The height of a plain weave, 0..1; `thread` in working pixels."""
    t = thread * px()
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    n = max(2, round(width / (2 * t))) * 2  # whole pairs, so the strip tiles
    u, v = x * n / width, y / t
    over = (np.floor(u) + np.floor(v)) % 2
    warp, weft = np.abs(np.sin(math.pi * u)), np.abs(np.sin(math.pi * v))
    return np.where(over > 0.5, warp, weft)


def cloth(rng, height: int, width: int, color, thread: float = 3.4, fade: float = 0.25, rough: float = 0.9, folds: float = 0.0) -> Surface:
    s = blank(height, width, (1, 1, 1), rough, 0.0)
    w = weave(height, width, thread)
    c = np.asarray(color, np.float32)
    s.color = (np.broadcast_to(c, (height, width, 3)) if c.ndim == 1 else c) * (0.80 + 0.26 * w)[..., None]
    sun = noise(height, width, 4, rng, 4)
    grey = scans.luma(s.color)[..., None]
    s.color = s.color * (1 - fade * sun[..., None]) + (grey * 0.55 + 0.42) * fade * sun[..., None] * 0.8
    s.color = np.clip(s.color * (0.90 + 0.18 * noise(height, width, 40, rng, 3))[..., None], 0, 1).astype(np.float32)
    lie = 0.00022 * w + folds * 0.004 * noise(height, width, 7, rng, 3)
    s.slope = np.clip(gradient(lie, 1 / (scans.PIXELS_PER_METRE * 2 * px())), -0.8, 0.8)
    s.ao = 0.86 + 0.14 * w
    return s


def stripes(height: int, width: int, layout) -> np.ndarray:
    """Woven stripes along U: `layout` is (share of the height, colour) from the top, mirrored at the middle."""
    total = sum(share for share, _ in layout) * 2
    rows = np.zeros((height, 3), np.float32)
    edges, at = [], 0.0
    for share, color in [*layout, *reversed(layout)]:
        edges.append((at / total, (at + share) / total, color))
        at += share
    v = (np.arange(height) + 0.5) / height
    for a, b, color in edges:
        rows[(v >= a) & (v < b)] = color
    return np.broadcast_to(rows[:, None], (height, width, 3)).copy()


def debarked(rng, height: int, width: int, tone) -> Surface:
    """A peeled pole weathered silver: long checks, knots, traces of the drawknife."""
    base = scans._boards("wood_planks_grey", scans.GREY)[0]
    s = scans.regrade(base.resized(height, width), tone, 0.95, 0.9)
    long = value_noise(width, 200, rng, stretch=(26, 1)).astype(np.float32)[:height]
    check = np.clip((value_noise(width, 120, rng, stretch=(30, 1)).astype(np.float32)[:height] - 0.80) * 9, 0, 1)
    s.color = np.clip(s.color * (0.86 + 0.26 * long - 0.55 * check)[..., None], 0.02, 1)
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    for _ in range(9):
        cx, cy, r = rng.uniform(0, width), rng.uniform(0.15, 0.85) * height, rng.uniform(7, 13) * px()
        d = np.hypot((np.minimum(np.abs(x - cx), width - np.abs(x - cx))) / 1.7, y - cy) / r
        knot = np.clip(1.25 - d, 0, 1)
        s.color = s.color * (1 - 0.55 * knot[..., None]) + np.array([0.23, 0.15, 0.09], np.float32) * (0.55 * knot[..., None])
    s.slope = s.slope * 0.7 + gradient(-0.0016 * check, 1 / (scans.PIXELS_PER_METRE * 2 * px()))
    s.ao = np.clip(s.ao - 0.5 * check, 0.3, 1)
    s.rough = np.clip(s.rough, 0.6, 1)
    s.metal[:] = 0
    return s


def hemp(rng, height: int, width: int) -> Surface:
    s = scans.twisted(rng, height, width, 1.6, (0.56, 0.45, 0.30), 0.92, 0.0, 0.0030)
    s.color = np.clip(s.color * (0.82 + 0.4 * noise(height, width, 120, rng, 3))[..., None], 0, 1)
    return s


# --- the sheets ---------------------------------------------------------------------------------

BLUE, RED, BLACK = (0.045, 0.155, 0.40), (0.56, 0.060, 0.045), (0.050, 0.050, 0.052)
IVORY, CREAM, INK, GREEN = (0.88, 0.86, 0.79), (0.82, 0.77, 0.63), (0.085, 0.080, 0.075), (0.145, 0.27, 0.195)
YELLOW = (0.86, 0.60, 0.05)


def trim_slope(rng) -> Surface:
    sheet = Sheet("TrimSlope", rng)
    for band, color, offset, wear in (("blue", BLUE, 200, 0.12), ("red", RED, 1300, 0.13), ("black", BLACK, 1700, 0.10), ("white", IVORY, 900, 0.12), ("yellow", YELLOW, 500, 0.12)):
        sheet.put(band, scans.enamel(rng, *sheet.size(band), color, offset, wear))
    sheet.put("pole", debarked(rng, *sheet.size("pole"), (0.47, 0.425, 0.365)))
    grey, old = scans._boards("wood_planks_grey", scans.GREY), scans._boards("old_planks_02", scans.OLD)
    sheet.put("plank0", scans.timber(grey[3], rng, *sheet.size("plank0"), (0.46, 0.425, 0.375), 1.1, 0.85, 0.5))
    sheet.put("plank1", scans.timber(old[3], rng, *sheet.size("plank1"), (0.44, 0.365, 0.285), 1.05, 0.9, 0.5))
    sheet.put("larch", scans.timber(old[2], rng, *sheet.size("larch"), (0.55, 0.385, 0.235), 0.9, 1.0, 0.4))
    sheet.put("cane", scans.bamboo(rng, *sheet.size("cane")))
    sheet.put("rope", hemp(rng, *sheet.size("rope")))
    sheet.put("iron", scans.bare_metal(rng, *sheet.size("iron"), (0.125, 0.118, 0.110), 0.55, 0.25, tarnish=0.40, dark=(0.20, 0.105, 0.06)))
    sheet.put("zinc", scans.galvanised(rng, *sheet.size("zinc")))
    # Cloth: a black and yellow warning flag, a plain red one, waxed canvas and sacking.
    h, w = sheet.size("flagCheck")
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    check = ((np.floor(x / w * 4) + np.floor(y / h * 3)) % 2)[..., None]
    sheet.put("flagCheck", cloth(rng, h, w, np.asarray(YELLOW, np.float32) * check + np.asarray(BLACK, np.float32) * 1.4 * (1 - check), 2.6, 0.22, folds=0.6))
    sheet.put("flagRed", cloth(rng, *sheet.size("flagRed"), (0.62, 0.075, 0.05), 2.6, 0.30, folds=0.6))
    h, w = sheet.size("tarp")
    wax = cloth(rng, h, w, (0.33, 0.325, 0.235), 3.0, 0.10, 0.55, folds=1.0)
    crease = np.clip((noise(h, w, 9, rng, 5) - 0.56) * 5, 0, 1)
    wax.color = np.clip(wax.color * (1 - 0.22 * crease)[..., None], 0, 1)
    sheet.put("tarp", wax)
    sheet.put("burlap", cloth(rng, *sheet.size("burlap"), (0.50, 0.40, 0.26), 6.5, 0.12, 0.97, folds=0.8))
    return sheet.surface


def arrow_board(rng, sheet: Sheet, band: str, color, text: str, number: str = "") -> None:
    """A finger board: paint in the run's colour, ivory letters, the run's number in a white field."""
    h, w = sheet.size(band)
    p = px()
    s = boarded(rng, h, w, color, 0.62, 1130 if color != CREAM else 720)
    light, dark = (IVORY, color) if color != CREAM else (INK, CREAM)
    layers = [(scans.frame_mask(h, w, 9 * p, 5 * p), light)]
    if number:
        field = shapes(h, w, lambda d, W, H: d.ellipse((H * 0.17, H * 0.15, H * 0.87, H * 0.85), fill=255))
        layers += [(field, light), (letters(number, h, w, 0.40 * h, 0.085 * h, x=0.52 * h / w), dark), (letters(text, h, w, 0.40 * h, 0.075 * h, x=0.5 + 0.40 * h / w, fit_to=0.60), light)]
    else:
        layers += [(letters(text, h, w, 0.40 * h, 0.075 * h, x=0.47, fit_to=0.70), light)]
    paint(s, layers, rng)
    spots = [(0.12 if not number else 0.27, 0.16), (0.12 if not number else 0.27, 0.84)]
    sheet.put(band, weather(screws(s, spots, 6), rng, 0.55, 0.7))


def lift_board(rng, sheet: Sheet, band: str, text: str) -> None:
    h, w = sheet.size(band)
    p = px()
    s = boarded(rng, h, w, GREEN, 0.55, 1130)
    paint(s, [(scans.frame_mask(h, w, 12 * p, 6 * p), CREAM), (letters(text, h, w, 78 * p, 14 * p, fit_to=0.84), (0.86, 0.81, 0.68))], rng)
    sheet.put(band, weather(s, rng, 0.45, 0.6))


def disc(rng, sheet: Sheet, band: str, color, mark: str) -> None:
    """A run marker: an enamelled steel disc with an ivory rim and the run's number."""
    h, w = sheet.size(band)
    s = enamelled(rng, h, w, color, 0.02, int(rng.integers(0, 1500)))
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    r = np.hypot((x + 0.5) / w - 0.5, (y + 0.5) / h - 0.5) * 2
    soft = 2.0 / (h / 2)
    ring = np.clip((r - 0.80) / soft, 0, 1) * np.clip((0.90 - r) / soft, 0, 1)
    paint(s, [(ring, IVORY), (letters(mark, h, w, 0.40 * h, 0.085 * h), IVORY)], rng)
    ragged = noise(h, w, 22, rng, 5)
    bare = np.clip((r - 0.985 + 0.06 * (ragged - 0.55)) * 40, 0, 1)
    halo = np.clip((r - 0.93 + 0.12 * (ragged - 0.5)) * 9, 0, 1) * (1 - bare)
    s.color = s.color * (1 - bare[..., None]) + np.array([0.27, 0.13, 0.07], np.float32) * bare[..., None]
    s.color = s.color * (1 - 0.3 * halo[..., None]) + np.array([0.30, 0.15, 0.08], np.float32) * (0.3 * halo[..., None])
    screws(s, [(0.5, 0.17), (0.5, 0.83)], 6.5)
    sheet.put(band, weather(s, rng, 0.35, 0.6))


def trim_signs(rng) -> Surface:
    sheet = Sheet("TrimSigns", rng)
    p = px()
    lift_board(rng, sheet, "schlepplift", "SCHLEPPLIFT")
    lift_board(rng, sheet, "seillift", "SEILLIFT")
    lift_board(rng, sheet, "doppellift", "SESSELLIFT")
    h, w = sheet.size("loslassen")
    s = boarded(rng, h, w, IVORY, 0.62)
    paint(s, [(scans.frame_mask(h, w, 9 * p, 7 * p), RED), (letters("BÜGEL", h, w, 62 * p, 13 * p, y=0.33), INK), (letters("LOSLASSEN", h, w, 62 * p, 13 * p, y=0.70), INK)], rng)
    sheet.put("loslassen", weather(s, rng, 0.5, 0.7))
    arrow_board(rng, sheet, "arrowBlue", BLUE, "TALABFAHRT", "1")
    arrow_board(rng, sheet, "arrowRed", RED, "NORDHANG", "3")
    arrow_board(rng, sheet, "arrowBlack", BLACK, "STEILRINNE", "5")
    arrow_board(rng, sheet, "arrowHut", CREAM, "ZUR HÜTTE")
    arrow_board(rng, sheet, "arrowLift", CREAM, "ZUM LIFT")
    arrow_board(rng, sheet, "arrowSchool", CREAM, "SKISCHULE")
    for band, text, color, ink in (("levelLow", "GERING", (0.80, 0.80, 0.74), INK), ("levelMid", "MÄSSIG", YELLOW, INK), ("levelHigh", "GROSS", RED, IVORY)):
        h, w = sheet.size(band)
        s = enamelled(rng, h, w, color, 0.03)
        paint(s, [(letters(text, h, w, 0.42 * h, 0.095 * h, fit_to=0.84), ink)], rng)
        sheet.put(band, weather(chipped(s, rng, 0.5), rng, 0.35))
    h, w = sheet.size("hydrant")
    s = enamelled(rng, h, w, BLUE, 0.03)
    paint(s, [(scans.frame_mask(h, w, 9 * p, 6 * p), IVORY), (letters("H 4", h, w, 0.42 * h, 0.09 * h), IVORY)], rng)
    sheet.put("hydrant", weather(chipped(s, rng, 0.7, [(0.08, 0.12, 7), (0.92, 0.12, 7)]), rng, 0.4))
    disc(rng, sheet, "discBlue", BLUE, "1")
    disc(rng, sheet, "discRed", RED, "3")
    disc(rng, sheet, "discBlack", BLACK, "5")
    # The back of a sign: grey primer and rust.
    s = cut(scans.enamel, rng, *sheet.size("discBack"), (0.30, 0.31, 0.31), 1500, 0.45)
    sheet.put("discBack", weather(s, rng, 0.8, 0.9))
    # A station clock: plain bars and no maker's name. The hands are geometry.
    h, w = sheet.size("clock")
    s = blank(h, w, (0.90, 0.89, 0.84), 0.32)
    s.color *= (0.95 + 0.07 * noise(h, w, 5, rng, 4))[..., None]

    def bars(d, W, H):
        for k in range(60):
            a = math.tau * k / 60
            r0, r1, t = (0.355, 0.455, 0.030) if k % 15 == 0 else (0.375, 0.455, 0.022) if k % 5 == 0 else (0.435, 0.455, 0.007)
            c, q = math.cos(a), math.sin(a)
            nx, ny = -q * t / 2, c * t / 2
            d.polygon([((0.5 + c * r + sx * nx) * W, (0.5 + q * r + sx * ny) * H) for r, sx in ((r0, -1), (r1, -1), (r1, 1), (r0, 1))], fill=255)

    paint(s, [(shapes(h, w, bars), INK)], None, 0.00004)
    sheet.put("clock", weather(s, rng, 0.25, 0.2))
    # Avalanche danger: the board says what, a changeable plate under it says how much.
    h, w = sheet.size("avalanche")
    s = boarded(rng, h, w, IVORY, 0.64)

    def slide(d, W, H):  # a slope with a slab breaking loose above a skier's track
        d.polygon([(0.30 * W, 0.52 * H), (0.62 * W, 0.17 * H), (0.70 * W, 0.17 * H), (0.70 * W, 0.52 * H)], fill=255)

    def slab(d, W, H):
        for x, y, r in ((0.44, 0.41, 0.030), (0.40, 0.455, 0.036), (0.47, 0.465, 0.030), (0.355, 0.49, 0.028), (0.52, 0.33, 0.022)):
            d.ellipse(((x - r) * W, (y - r * W / H) * H, (x + r) * W, (y + r * W / H) * H), fill=255)

    paint(s, [(scans.frame_mask(h, w, 9 * p, 11 * p), RED), (shapes(h, w, slide), INK), (shapes(h, w, slab), IVORY), (letters("LAWINEN-", h, w, 50 * p, 11 * p, y=0.645), RED), (letters("GEFAHR", h, w, 50 * p, 11 * p, y=0.835), RED)], rng)
    sheet.put("avalanche", weather(screws(s, [(0.09, 0.10), (0.91, 0.10), (0.09, 0.90), (0.91, 0.90)]), rng, 0.45, 0.8))
    h, w = sheet.size("closed")
    s = boarded(rng, h, w, RED, 0.62, 1130)
    paint(s, [(scans.frame_mask(h, w, 12 * p, 9 * p), IVORY), (letters("ABFAHRT", h, w, 78 * p, 15 * p, y=0.31), IVORY), (letters("GESPERRT", h, w, 88 * p, 19 * p, y=0.67), IVORY)], rng)
    sheet.put("closed", weather(screws(s, [(0.08, 0.12), (0.92, 0.12), (0.08, 0.88), (0.92, 0.88)]), rng, 0.45, 0.8))
    h, w = sheet.size("queue")
    s = boarded(rng, h, w, CREAM, 0.62)

    def hand(d, W, H):  # the way in: one plain arrow
        d.polygon([(0.20 * W, 0.70 * H), (0.58 * W, 0.70 * H), (0.58 * W, 0.60 * H), (0.82 * W, 0.755 * H), (0.58 * W, 0.91 * H), (0.58 * W, 0.81 * H), (0.20 * W, 0.81 * H)], fill=255)

    paint(s, [(scans.frame_mask(h, w, 9 * p, 6 * p), INK), (letters("BITTE", h, w, 46 * p, 10 * p, y=0.20), INK), (letters("ANSTELLEN", h, w, 46 * p, 10 * p, y=0.42), INK), (shapes(h, w, hand), RED)], rng)
    sheet.put("queue", weather(s, rng, 0.5, 0.7))
    # A pressure gauge face for the snow gun and the hydrant.
    h, w = sheet.size("gauge")
    s = blank(h, w, (0.86, 0.85, 0.79), 0.25)

    def dial(d, W, H):
        for k in range(25):
            a = math.radians(135 + 270 * k / 24)
            r0 = 0.33 if k % 6 == 0 else 0.37
            d.line([((0.5 + math.cos(a) * r0) * W, 0.5 * H + math.sin(a) * r0 * W), ((0.5 + math.cos(a) * 0.42) * W, 0.5 * H + math.sin(a) * 0.42 * W)], fill=255, width=round(0.012 * W if k % 6 else 0.02 * W))
        a = math.radians(135 + 270 * 0.62)
        d.line([(0.5 * W - math.cos(a) * 0.08 * W, 0.5 * H - math.sin(a) * 0.08 * W), (0.5 * W + math.cos(a) * 0.36 * W, 0.5 * H + math.sin(a) * 0.36 * W)], fill=255, width=round(0.018 * W))
        d.ellipse((0.46 * W, 0.5 * H - 0.04 * W, 0.54 * W, 0.5 * H + 0.04 * W), fill=255)

    paint(s, [(shapes(h, w, dial), INK)], None, 0.00003)
    sheet.put("gauge", s)
    for k in range(8):
        h, w = sheet.size(f"number{k + 1}")
        s = enamelled(rng, h, w, (0.86, 0.84, 0.78), 0.03)
        paint(s, [(scans.frame_mask(h, w, 6 * p, 5 * p), INK), (letters(str(k + 1), h, w, 0.52 * h, 0.105 * h), INK)], rng)
        sheet.put(f"number{k + 1}", weather(chipped(s, rng, 0.5, [(0.08, 0.5, 6), (0.92, 0.5, 6)]), rng, 0.4))
    return sheet.surface


def staves(rng, height: int, width: int) -> Surface:
    s = scans.timber(scans._boards("old_planks_02", scans.OLD)[0], rng, height, width, (0.36, 0.265, 0.175), 1.0, 0.95, 0.9)
    return edge_worn(s, 0.8, 9 * int(px()), rng, (0.10, 0.07, 0.05))


def tinned(rng, height: int, width: int) -> Surface:
    """Tinned milk-can steel: dull, dented, bright where hands and other cans rub."""
    s = scans.bare_metal(rng, height, width, (0.60, 0.605, 0.60), 0.42, 0.09, tarnish=0.30, dark=(0.36, 0.34, 0.31))
    s.slope = s.slope + gradient(0.0018 * noise(height, width, 9, rng, 3), 1 / (scans.PIXELS_PER_METRE * 2 * px()))
    return s


def trim_props(rng) -> Surface:
    sheet = Sheet("TrimProps", rng)
    white = (0.83, 0.80, 0.71)
    for band, main, line in (("canvasRed", (0.60, 0.085, 0.06), (0.78, 0.60, 0.22)), ("canvasBlue", (0.075, 0.19, 0.42), (0.55, 0.10, 0.07)), ("canvasGreen", (0.11, 0.285, 0.175), (0.80, 0.56, 0.16))):
        h, w = sheet.size(band)
        pattern = stripes(h, w, [(0.7, main), (0.9, white), (0.22, line), (0.35, white), (1.5, main), (0.5, white), (0.55, main)])
        sheet.put(band, weather(cloth(rng, h, w, pattern, 3.0, 0.30), rng, 0.30, 0.0))
    fine = scan("fine_grained_wood").turned()
    h, w = sheet.size("beech")
    beech = scans.regrade(fit(fine, h, w, 900), (0.60, 0.415, 0.235), 0.85, 1.0, flatten=120 * px())
    beech.color = np.clip(beech.color * (0.84 + 0.30 * noise(h, w, 10, rng, 4))[..., None], 0, 1)
    beech.rough = np.clip(0.34 + 0.24 * noise(h, w, 12, rng, 4), 0.2, 1)
    beech.metal[:] = 0
    beech.slope *= 0.4
    sheet.put("beech", edge_worn(beech, 0.55, 9 * int(px()), rng, (0.50, 0.42, 0.32)))
    sheet.put("oak", staves(rng, *sheet.size("oak")))
    sheet.put("hoop", scans.bare_metal(rng, *sheet.size("hoop"), (0.16, 0.145, 0.13), 0.60, 0.25, tarnish=0.55, dark=(0.23, 0.115, 0.06)))
    sheet.put("tin", tinned(rng, *sheet.size("tin")))
    h, w = sheet.size("blanket")
    wool = cloth(rng, h, w, stripes(h, w, [(0.5, (0.36, 0.055, 0.045)), (0.35, (0.30, 0.285, 0.26)), (4.0, (0.36, 0.345, 0.315))]), 5.0, 0.12, 0.98, folds=0.8)
    fluff = noise(h, w, 150, rng, 3)
    wool.color = np.clip(wool.color * (0.80 + 0.40 * fluff)[..., None], 0, 1)
    sheet.put("blanket", wool)
    return sheet.surface


# Name -> (builder, seed), as in kestrel_scans.SETS.
SETS = {"TrimSlope": (trim_slope, 41), "TrimSigns": (trim_signs, 42), "TrimProps": (trim_props, 43)}
scans.SETS.update(SETS)
