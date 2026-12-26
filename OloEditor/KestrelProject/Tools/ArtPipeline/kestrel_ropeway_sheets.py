"""One trim sheet for the lifts of 1955 to 1965 and the resort's things beside them (#2147).

TrimRopeway holds a cabin's enamels, its aluminium, floor and slats, so that a cabin is one material and its glass; the boards and plates of gondola, cable
car, funicular, goods ropeway, ticket check and toboggan run; and what lies on the terrace's plates.

Importing this module adds the sheet to kestrel_scans.TRIMS and SETS and to kestrel_materials.LIBRARY. Build the maps with

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py TrimRopeway

Lettering is German, as a valley in Austria had it, and names no real place, maker or lift. No prices.
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_scans as scans
import kestrel_slope_sheets as slope
from kestrel_materials import LIBRARY, _m
from kestrel_scans import MAP_SCALE, SHEET, SHEET_METRES, Band, Sheet, Surface, _stack, blank, blur, gradient, noise, px, working_pixel
from kestrel_slope_sheets import CREAM, GREEN, INK, IVORY, RED, boarded, chipped, enamelled, letters, paint, screws, shapes, weather

RED_CAB, CREAM_CAB, BLUE_CAB = (0.520, 0.050, 0.035), (0.780, 0.745, 0.625), (0.105, 0.270, 0.400)
FOOD = ("bread", "sausage", "dumpling", "soup", "strudel", "beer", "salad", "schnitzel")

TRIMS = {
    "TrimRopeway": {
        **_stack(("cabRed", 112), ("cabCream", 96), ("cabBlue", 112), ("aluminium", 64), ("linoleum", 48), ("barrier", 32), ("slat", 48)),
        "gondelbahn": Band(512, 624, (0, 608)),
        "seilbahn": Band(512, 624, (608, 1024)),
        "standseilbahn": Band(624, 736, (0, 640)),
        "rodelbahn": Band(624, 736, (640, 1024)),
        "vorzeigen": Band(736, 832, (0, 384)),
        "kasse": Band(736, 832, (384, 592)),
        "einstieg": Band(736, 832, (592, 808)),
        "ausstieg": Band(736, 832, (808, 1024)),
        "verboten": Band(832, 928, (0, 384)),
        "persons4": Band(832, 928, (384, 608)),
        "persons25": Band(832, 928, (608, 832)),
        "cab7": Band(832, 928, (832, 928)),
        "cab2": Band(832, 928, (928, 1024)),
        **{name: Band(928, 1024, (128 * k, 128 * k + 128)) for k, name in enumerate(FOOD)},
    },
}
scans.TRIMS.update(TRIMS)
LIBRARY["TrimRopeway"] = _m("TrimRopeway", "Cabin enamel, aluminium and slats, boards of the ropeways and the toboggan run, food", repeat=SHEET_METRES, size=SHEET * MAP_SCALE, maps="TrimRopeway", scanned=True, sheet=True)


def board(rng, sheet: Sheet, band: str, ground, ink, lines, edge=None, cap: float = 0.40, wear: float = 0.60, fixings=()) -> None:
    """A painted board with one or more lines: (text, height of its middle, size). `cap` is one line's letter height as a share of the board."""
    h, w = sheet.size(band)
    s = boarded(rng, h, w, ground, wear, 1130 if ground != CREAM and ground != IVORY else 720)
    layers = [(scans.frame_mask(h, w, 10, 6), edge or ink)]
    for text, y, size in lines:
        layers.append((letters(text, h, w, cap * h * size, 0.19 * cap * h * size, y=y, fit_to=0.80), ink))
    paint(s, layers, rng)
    sheet.put(band, weather(screws(s, fixings) if fixings else s, rng, 0.45, 0.6))


def plate(rng, sheet: Sheet, band: str, ground, ink, lines, cap: float = 0.40) -> None:
    """An enamelled plate, a little chipped."""
    h, w = sheet.size(band)
    s = enamelled(rng, h, w, ground, 0.02)
    paint(s, [(scans.frame_mask(h, w, 7, 5), ink), *((letters(text, h, w, cap * h * size, 0.19 * cap * h * size, y=y, fit_to=0.82), ink) for text, y, size in lines)], rng)
    sheet.put(band, weather(chipped(s, rng, 0.35), rng, 0.30))


def cabin_enamel(rng, h: int, w: int, color) -> Surface:
    """`coachwork` for a cabin that is five winters old and never meets a stone: a chip here and there, hail and hands, a film towards the foot."""
    s = scans.steel_paint(rng, h, w, color, int(rng.integers(0, 1500)), 0.03)
    s.slope = s.slope * 0.12 + gradient(0.0006 * noise(h, w, 5, rng, 3), working_pixel())
    down = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    film = np.clip((down - 0.55) * 1.3 + 0.45 * (noise(h, w, 9, rng, 5) - 0.5), 0, 1) * 0.40
    s.color = s.color * (1 - 0.40 * film[..., None]) + np.array([0.33, 0.30, 0.265], np.float32) * (0.40 * film[..., None])
    s.rough = np.clip(s.rough - 0.06 + 0.30 * film, 0.2, 1)
    return s


def linoleum(rng, h: int, w: int) -> Surface:
    """Ribbed floor covering, trodden grey."""
    s = blank(h, w, (0.095, 0.088, 0.080), 0.72)
    y = np.arange(h, dtype=np.float32)[:, None]
    ribs = 0.5 + 0.5 * np.sin(math.tau * y / px(9))
    dirt = noise(h, w, 9, rng, 5)
    s.color = s.color * (0.75 + 0.35 * ribs + 0.5 * dirt)[..., None]
    s.slope = gradient(np.broadcast_to(0.0011 * ribs, (h, w)).astype(np.float32), working_pixel())
    s.rough = np.clip(0.60 + 0.3 * dirt, 0, 1)
    return s


def stripes(rng, h: int, w: int) -> Surface:
    """A barrier's pole: red and white by turns, half a metre each, worn where hands take it."""
    s = scans.painted_wood(rng, h, w, 720, IVORY, 0.72)
    x = np.arange(w, dtype=np.float32)[None, :] / w * SHEET_METRES * 2
    red = np.clip(np.sin(math.pi * 2 * x) * 60, 0, 1) * np.ones((h, 1), np.float32)
    return weather(paint(s, [(red, RED)], rng), rng, 0.35, 0.2)


def food(rng, h: int, w: int, kind: str) -> Surface:
    """What a plate or a glass shows from above or from the side: baked crust, soup, beer. Seen from a metre and more."""
    tone, second, rough = {
        "bread": ((0.330, 0.165, 0.065), (0.520, 0.330, 0.160), 0.75), "sausage": ((0.330, 0.105, 0.050), (0.470, 0.190, 0.095), 0.34),
        "dumpling": ((0.640, 0.560, 0.410), (0.460, 0.350, 0.210), 0.60), "soup": ((0.440, 0.270, 0.090), (0.560, 0.390, 0.160), 0.14),
        "strudel": ((0.560, 0.360, 0.160), (0.780, 0.680, 0.540), 0.66), "beer": ((0.560, 0.290, 0.035), (0.660, 0.380, 0.070), 0.10),
        "salad": ((0.150, 0.260, 0.050), (0.360, 0.440, 0.140), 0.48), "schnitzel": ((0.540, 0.300, 0.095), (0.690, 0.450, 0.190), 0.70),
    }[kind]
    s = blank(h, w, tone, rough)
    fine, broad = noise(h, w, 46 if kind != "soup" else 12, rng, 5), noise(h, w, 9, rng, 4)
    mix = np.clip((0.65 * fine + 0.35 * broad - 0.38) * (3.4 if kind in ("salad", "schnitzel", "bread") else 1.8), 0, 1)
    s.color = s.color * (1 - mix[..., None]) + np.asarray(second, np.float32) * mix[..., None]
    if kind == "soup":  # rings of fat and chives
        y, x = np.mgrid[0:h, 0:w].astype(np.float32)
        for _ in range(46):
            cx, cy, r = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(px(2), px(6))
            s.color = s.color + np.clip(1.5 - np.abs(np.hypot(x - cx, y - cy) - r), 0, 1)[..., None] * 0.10
        green = np.clip((noise(h, w, 90, rng, 3) - 0.70) * 20, 0, 1)
        s.color = s.color * (1 - green[..., None]) + np.array([0.10, 0.22, 0.04], np.float32) * green[..., None]
    if kind not in ("soup", "beer"):
        s.slope = gradient(0.0018 * blur(fine, px(1.0)), working_pixel())
    return s


def trim_ropeway(rng) -> Surface:
    sheet = Sheet("TrimRopeway", rng)
    for band, color in (("cabRed", RED_CAB), ("cabCream", CREAM_CAB), ("cabBlue", BLUE_CAB)):
        sheet.put(band, cabin_enamel(rng, *sheet.size(band), color))
    sheet.put("aluminium", scans.bare_metal(rng, *sheet.size("aluminium"), (0.560, 0.565, 0.560), 0.42, 0.10, tarnish=0.12, dark=(0.33, 0.33, 0.32)))
    sheet.put("linoleum", linoleum(rng, *sheet.size("linoleum")))
    sheet.put("barrier", stripes(rng, *sheet.size("barrier")))
    old = scans._boards("old_planks_02", scans.OLD)
    sheet.put("slat", scans.timber(old[2], rng, *sheet.size("slat"), (0.50, 0.290, 0.130), 0.8, 0.6, 0.3))
    board(rng, sheet, "gondelbahn", GREEN, CREAM, [("GONDELBAHN", 0.5, 1.0)], cap=0.42, wear=0.55)
    board(rng, sheet, "seilbahn", GREEN, CREAM, [("SEILBAHN", 0.5, 1.0)], cap=0.42, wear=0.55)
    board(rng, sheet, "standseilbahn", GREEN, CREAM, [("STANDSEILBAHN", 0.5, 1.0)], cap=0.40, wear=0.55)
    board(rng, sheet, "rodelbahn", CREAM, INK, [("RODELBAHN", 0.5, 1.0)], edge=RED, cap=0.40)
    board(rng, sheet, "vorzeigen", IVORY, INK, [("FAHRKARTEN", 0.32, 1.1), ("BITTE VORZEIGEN", 0.68, 0.85)], cap=0.24, fixings=((0.03, 0.5), (0.97, 0.5)))
    board(rng, sheet, "kasse", GREEN, CREAM, [("KASSE", 0.5, 1.0)], cap=0.36, wear=0.55)
    board(rng, sheet, "einstieg", CREAM, INK, [("EINSTIEG", 0.5, 1.0)], cap=0.29)
    board(rng, sheet, "ausstieg", CREAM, INK, [("AUSSTIEG", 0.5, 1.0)], cap=0.29)
    plate(rng, sheet, "verboten", (0.800, 0.620, 0.060), INK, [("PERSONENVERKEHR", 0.31, 0.95), ("VERBOTEN", 0.68, 1.15)], cap=0.24)
    plate(rng, sheet, "persons4", IVORY, INK, [("4 PERSONEN", 0.32, 1.0), ("320 KG", 0.70, 0.9)], cap=0.24)
    plate(rng, sheet, "persons25", IVORY, INK, [("25 PERSONEN", 0.32, 1.0), ("2000 KG", 0.70, 0.9)], cap=0.24)
    for band, text in (("cab7", "7"), ("cab2", "2")):
        h, w = sheet.size(band)
        s = cabin_enamel(rng, h, 2 * SHEET * MAP_SCALE, CREAM_CAB).columns(0, w)
        sheet.put(band, paint(s, [(letters(text, h, w, 0.62 * h, 0.105 * h), INK)], rng))
    for kind in FOOD:
        sheet.put(kind, food(rng, *sheet.size(kind), kind))
    slope.TRIMS.setdefault("TrimRopeway", TRIMS["TrimRopeway"])
    slope.weathered_dull(sheet, ("gondelbahn", "seilbahn", "standseilbahn", "rodelbahn", "vorzeigen", "kasse", "einstieg", "ausstieg", "verboten"))
    return sheet.surface


SETS = {"TrimRopeway": (trim_ropeway, 51)}
scans.SETS.update(SETS)
slope.SETS.update(SETS)  # so that build_slope_sheets.py builds it
