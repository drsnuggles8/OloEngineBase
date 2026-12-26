"""The skis of the 1970s (#2380): eight printed tops, the black running base, and what their bindings and poles are made of.

Importing this module adds TrimSkiSeventies to kestrel_scans.TRIMS and SETS and to kestrel_materials.LIBRARY. Build its maps with

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py TrimSkiSeventies

A design's strip runs from the tail (left) to the tip (right) over the ski's whole length, whatever that is, and across it once. The words are plain German words of
skiing and snow; no maker, model or real pattern is copied.
"""

from __future__ import annotations

import numpy as np

import kestrel_modern_sheets as modern
import kestrel_scans as scans
import kestrel_slope_sheets as slope
from kestrel_materials import LIBRARY, _m
from kestrel_scans import MAP_SCALE, SHEET, SHEET_METRES, Sheet, _stack, noise
from kestrel_slope_sheets import letters, paint, shapes, weather

RED, YELLOW, ORANGE, BLUE, SKY, WHITE, BLACK, GOLD, BROWN, SILVER, GREEN = (0.700, 0.050, 0.040), (0.880, 0.690, 0.060), (0.850, 0.300, 0.030), (0.040, 0.130, 0.420), (0.180, 0.450, 0.720), (0.850, 0.845, 0.820), (0.035, 0.035, 0.040), (0.700, 0.520, 0.200), (0.230, 0.110, 0.050), (0.560, 0.570, 0.580), (0.060, 0.330, 0.170)
DESIGNS = ("schuss", "firn", "grat", "pulver", "wedel", "sturm", "slalom", "gipfel")
TRIMS = {"TrimSkiSeventies": _stack(*((name, 88) for name in DESIGNS), ("sole", 72), ("edge", 40), ("alloy", 56), ("black", 48), ("red", 40), ("yellow", 40))}
scans.TRIMS.update(TRIMS)
LIBRARY["TrimSkiSeventies"] = _m("TrimSkiSeventies", "Printed skis of the 1970s, their bases, bindings and poles", repeat=SHEET_METRES, size=SHEET * MAP_SCALE, maps="TrimSkiSeventies", scanned=True, sheet=True)


def bars(h: int, w: int, *spans, slant: float = 0.0):
    """A mask of bars across the ski, from and to as shares of its length; `slant` leans them forwards by that share."""
    return shapes(h, w, lambda d, W, H: [d.polygon([(a * W, H), (c * W, H), ((c + slant) * W, 0), ((a + slant) * W, 0)], fill=255) for a, c in spans])


def stripes(h: int, w: int, *spans, x0: float = 0.0, x1: float = 1.0):
    """A mask of stripes along the ski, from and to as shares of its width."""
    return shapes(h, w, lambda d, W, H: [d.rectangle((x0 * W, a * H, x1 * W, c * H), fill=255) for a, c in spans])


def word(h: int, w: int, text: str, x: float, tall: float = 0.50, wide: float = 0.34):
    """A word along the ski. The strip is squeezed lengthwise by 2.3, so its letters are drawn narrow: on the ski they come out a little broad, as they were."""
    return letters(text, h, w, tall * h, 0.105 * h, x=x, y=0.5, spacing=2.4, fit_to=wide * 0.58)


def tops(h: int, w: int) -> dict:
    """Each design: (ground, [(mask, colour), ...])."""
    waves = lambda phase, colour: (shapes(h, w, lambda d, W, H: d.line([(u / 60 * W, H * (0.5 + phase + 0.16 * np.sin(u / 60 * 19))) for u in range(61)], fill=255, width=round(H * 0.12))), colour)  # noqa: E731
    return {
        "schuss": (RED, [(bars(h, w, (0.02, 0.10), (0.90, 0.93), (0.945, 0.96), slant=0.02), WHITE), (word(h, w, "SCHUSS", 0.74), WHITE), (stripes(h, w, (0.10, 0.17), (0.83, 0.90), x0=0.12, x1=0.44), WHITE)]),
        "firn": (YELLOW, [(bars(h, w, (0.00, 0.13), (0.15, 0.17), (0.19, 0.20), (0.93, 1.00), slant=0.02), BLACK), (word(h, w, "FIRN", 0.72, 0.56, 0.26), BLACK)]),
        "grat": (BLUE, [(stripes(h, w, (0.10, 0.24), (0.76, 0.90)), WHITE), (stripes(h, w, (0.40, 0.60), x1=0.42), RED), (word(h, w, "GRAT", 0.75, 0.40, 0.24), WHITE), (bars(h, w, (0.92, 1.0)), RED)]),
        "pulver": (BLACK, [(word(h, w, "PULVER", 0.72, 0.46, 0.32), GOLD), (stripes(h, w, (0.06, 0.12), (0.88, 0.94)), GOLD), (bars(h, w, (0.03, 0.05), (0.07, 0.09), (0.11, 0.13)), GOLD)]),
        "wedel": (ORANGE, [waves(-0.16, BROWN), waves(0.0, YELLOW), waves(0.16, WHITE), (bars(h, w, (0.57, 0.88)), ORANGE), (word(h, w, "WEDEL", 0.725, 0.50, 0.27), BROWN)]),
        "sturm": (SILVER, [(bars(h, w, (0.86, 1.00), slant=-0.03), RED), (bars(h, w, (0.82, 0.84), (0.00, 0.08), slant=-0.03), BLACK), (word(h, w, "STURM", 0.68, 0.52, 0.27), BLACK), (stripes(h, w, (0.44, 0.56), x0=0.10, x1=0.42), RED)]),
        "slalom": (WHITE, [(stripes(h, w, (0.08, 0.26)), RED), (stripes(h, w, (0.32, 0.50)), YELLOW), (stripes(h, w, (0.56, 0.74)), SKY), (bars(h, w, (0.55, 0.90)), WHITE), (word(h, w, "SLALOM", 0.725, 0.48, 0.31), BLUE)]),
        "gipfel": (GREEN, [(bars(h, w, *((0.02 + 0.045 * k, 0.045 + 0.045 * k) for k in range(5)), slant=0.02), WHITE), (word(h, w, "GIPFEL", 0.72, 0.48, 0.30), WHITE), (shapes(h, w, lambda d, W, H: d.polygon([(0.89 * W, 0.94 * H), (0.955 * W, 0.5 * H), (0.89 * W, 0.06 * H)], fill=255)), YELLOW)]),
    }


def seventies_skis(rng):
    sheet = Sheet("TrimSkiSeventies", rng)
    for name in DESIGNS:
        h, w = sheet.size(name)
        ground, layers = tops(h, w)[name]
        s = paint(modern.coat(rng, h, w, ground, dirt=0.05, orange_peel=0.3), layers, None, 0.00002)
        s.rough = np.clip(0.20 + 0.10 * noise(h, w, 9, rng, 3), 0.12, 1)  # a printed sheet under clear plastic
        sheet.put(name, weather(s, rng, 0.10, 0.25))
    sheet.put("sole", modern.plastic(rng, *sheet.size("sole"), (0.045, 0.046, 0.050), 0.5))
    sheet.put("edge", scans.bare_metal(rng, *sheet.size("edge"), (0.560, 0.560, 0.550), 0.34, 0.12, tarnish=0.18, dark=(0.26, 0.20, 0.15)))
    sheet.put("alloy", scans.bare_metal(rng, *sheet.size("alloy"), (0.640, 0.645, 0.640), 0.36, 0.08, along=False, tarnish=0.08, dark=(0.35, 0.34, 0.33)))
    for band, colour in (("black", (0.040, 0.041, 0.045)), ("red", RED), ("yellow", YELLOW)):
        sheet.put(band, modern.plastic(rng, *sheet.size(band), colour))
    return sheet.surface


SETS = {"TrimSkiSeventies": (seventies_skis, 75)}
scans.SETS.update(SETS)
slope.SETS.update(SETS)  # so that build_slope_sheets.py builds it
slope.TRIMS.setdefault("TrimSkiSeventies", TRIMS["TrimSkiSeventies"])
