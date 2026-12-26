"""The trim sheet of the years about 1993 (#2353): smooth enamelled panels in turquoise, white and raspberry, blue upholstery, a grey roof, dark glass, and the
lettering of a six-seat chairlift.

Importing this module adds TrimNineties to kestrel_scans.TRIMS and SETS and to kestrel_materials.LIBRARY. Build its maps with

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py TrimNineties

The pattern is our own; the lettering is plain German and names no place, maker or lift.
"""

from __future__ import annotations

import numpy as np

import kestrel_modern_sheets as modern
import kestrel_scans as scans
import kestrel_slope_sheets as slope
from kestrel_materials import LIBRARY, _m
from kestrel_scans import SHEET, SHEET_METRES, Band, Sheet, Surface, _stack, blank, gradient, noise, working_pixel
from kestrel_slope_sheets import paint, shapes, weather

TURQUOISE, WHITE, RASPBERRY, YELLOW = (0.012, 0.350, 0.360), (0.760, 0.765, 0.750), (0.590, 0.026, 0.160), (0.820, 0.520, 0.025)
ROOF, BLUE = (0.165, 0.180, 0.195), (0.040, 0.078, 0.230)

TRIMS = {
    "TrimNineties": {
        **_stack(("turquoise", 160), ("white", 96), ("raspberry", 64), ("cushion", 96), ("roof", 128), ("darkGlass", 128), ("zinc", 64)),
        "sesselbahn6": Band(736, 864, (0, 768)),
        "seats6": Band(736, 864, (768, 896)),
        "strokes": Band(864, 1024, (0, 1024)),
    },
}
scans.TRIMS.update(TRIMS)
LIBRARY["TrimNineties"] = _m("TrimNineties", "Enamelled panels, upholstery, roof, dark glass and lettering of about 1993", repeat=SHEET_METRES, size=SHEET, maps="TrimNineties", scanned=True, sheet=True)


def cushion(rng, h: int, w: int) -> Surface:
    """Woven blue upholstery with a coat of plastic: a fine weave, paler where many have sat, a welded seam along both edges."""
    s = blank(h, w, BLUE, 0.60)
    worn, fine = noise(h, w, 5, rng, 4), noise(h, w, 260, rng, 2)
    s.color = s.color * (0.85 + 0.35 * worn + 0.25 * (fine - 0.5))[..., None]
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    seam = np.exp(-(((np.minimum(y, 1 - y) - 0.08) / 0.012) ** 2)) * np.ones((1, w), np.float32)
    s.slope = gradient(0.00016 * fine - 0.0014 * seam, working_pixel())
    s.rough = np.clip(0.62 - 0.16 * worn, 0, 1)
    return s


def zinc(rng, h: int, w: int) -> Surface:
    """Hot-dip zinc after some winters, seen from where a guest stands: an even dull grey, its crystals no larger than a thumbnail and hardly paler or darker
    than each other. (`galvanised` of the older sheets has crystals as large as a hand, which on a thick tube look like a chessboard.)"""
    s = scans.bare_metal(rng, h, w, (0.520, 0.535, 0.545), 0.50, 0.08, tarnish=0.10, dark=(0.60, 0.60, 0.58))
    ident = scans.voronoi(w, 300, rng, rows=h)[2]
    spangle = (ident * 0.6180339887 % 1.0).astype(np.float32)
    s.color = np.clip(s.color * (0.975 + 0.05 * spangle)[..., None], 0, 1)
    s.rough = np.clip(s.rough + 0.10 + 0.05 * (spangle - 0.5), 0.2, 1)
    s.metal = np.clip(s.metal * 0.72, 0.3, 1)
    return s


def dark_glass(rng, h: int, w: int) -> Surface:
    """Tinted glass with nothing lit behind it: almost black, smooth, dust along its lower edge."""
    s = blank(h, w, (0.014, 0.020, 0.024), 0.06)
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    dust = np.clip(y * 4 - 3.1, 0, 1) * (0.4 + 0.6 * noise(h, w, 14, rng, 4))
    s.color = s.color + 0.11 * dust[..., None]
    s.rough = np.clip(0.06 + 0.03 * noise(h, w, 5, rng, 3) + 0.35 * dust, 0, 1)
    return s


def strokes(d, first: float, wide: float):
    """One slanting brush stroke: broad below, frayed into three above."""
    def draw(pen, W, H):
        lean = 0.75 * H
        for k, (low, high) in enumerate(((0.0, 0.30), (0.38, 0.62), (0.72, 0.84))):
            x0, x1 = (first + wide * low) * W, (first + wide * high) * W
            top = (0.10 + 0.06 * k) * H
            t = (0.92 * H - top) / H
            pen.polygon([(x0, 0.92 * H), (x1, 0.92 * H), (x1 + lean * t, top), (x0 + lean * t, top)], fill=255)

    return draw


def trim_nineties(rng) -> Surface:
    sheet = Sheet("TrimNineties", rng)
    for band, color in (("turquoise", TURQUOISE), ("white", WHITE), ("raspberry", RASPBERRY), ("roof", ROOF)):
        sheet.put(band, modern.coat(rng, *sheet.size(band), color, dirt=0.26, orange_peel=0.6))
    sheet.put("cushion", cushion(rng, *sheet.size("cushion")))
    sheet.put("darkGlass", dark_glass(rng, *sheet.size("darkGlass")))
    sheet.put("zinc", zinc(rng, *sheet.size("zinc")))
    modern.plate(rng, sheet, "sesselbahn6", TURQUOISE, modern.SIGN_WHITE, [("6ER-SESSELBAHN", 0.5, 1.0)], 0.46, edge=0.0)
    modern.plate(rng, sheet, "seats6", modern.SIGN_WHITE, RASPBERRY, [("6", 0.5, 1.0)], 0.62, edge=0.0)
    h, w = sheet.size("strokes")
    s = modern.coat(rng, h, w, WHITE, dirt=0.22, orange_peel=0.4)
    layers = [(shapes(h, w, strokes(None, x, wide)), ink) for x, wide, ink in ((0.03, 0.30, TURQUOISE), (0.36, 0.20, RASPBERRY), (0.58, 0.11, YELLOW), (0.71, 0.16, TURQUOISE))]
    sheet.put("strokes", weather(paint(s, layers, None, 0.00003), rng, 0.16, 0.30))
    slope.TRIMS.setdefault("TrimNineties", TRIMS["TrimNineties"])
    slope.weathered_dull(sheet, ("sesselbahn6", "seats6", "strokes"))
    return sheet.surface


SETS = {"TrimNineties": (trim_nineties, 93)}
scans.SETS.update(SETS)
slope.SETS.update(SETS)  # so that build_slope_sheets.py builds it
