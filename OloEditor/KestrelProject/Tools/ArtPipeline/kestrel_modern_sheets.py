"""The trim sheet of the years about 1980 (#2353): ribbed sheet steel, moulded plastic, vinyl, zinc, tyres and the signs of a fast chairlift.

Importing this module adds TrimModern to kestrel_scans.TRIMS and SETS and to kestrel_materials.LIBRARY. Build its maps with

    python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py TrimModern

Lettering is German and names no real place, maker or lift.
"""

from __future__ import annotations

import math

import numpy as np

import kestrel_scans as scans
import kestrel_slope_sheets as slope
from kestrel_materials import LIBRARY, _m, value_noise
from kestrel_scans import MAP_SCALE, SHEET, SHEET_METRES, Band, Sheet, Surface, _stack, blank, blur, gradient, noise, px, working_pixel
from kestrel_slope_sheets import letters, paint, screws, shapes, weather

WHITE, ORANGE, BROWN = (0.735, 0.725, 0.680), (0.700, 0.215, 0.030), (0.130, 0.072, 0.045)
INK, SIGN_WHITE, SIGN_BLUE, SIGN_YELLOW = (0.030, 0.031, 0.034), (0.820, 0.820, 0.790), (0.030, 0.140, 0.350), (0.850, 0.600, 0.030)

TRIMS = {
    "TrimModern": {
        **_stack(("ribWhite", 160), ("ribOrange", 96), ("ribBrown", 64), ("panel", 96), ("plasticOrange", 64), ("plasticBrown", 48), ("vinyl", 48), ("galvanised", 80), ("cast", 32), ("tyre", 48)),
        "sesselbahn": Band(736, 864, (0, 640)),
        "seats": Band(736, 864, (640, 768)),
        "chairNumber": Band(736, 864, (768, 896)),
        "console": Band(736, 864, (896, 1024)),
        "wait": Band(864, 1024, (0, 224)),
        "barShut": Band(864, 1024, (224, 480)),
        "barOpen": Band(864, 1024, (480, 736)),
        "tipsUp": Band(864, 1024, (736, 1024)),
    },
}
scans.TRIMS.update(TRIMS)
LIBRARY["TrimModern"] = _m("TrimModern", "Ribbed sheet, plastic, vinyl, zinc, tyres and signs of about 1980", repeat=SHEET_METRES, size=SHEET * MAP_SCALE, maps="TrimModern", scanned=True, sheet=True)
# A hood one looks through: scratched acrylic glass with a brown tint. The kit adds the alpha, as kestrel_machine_kit does for a windscreen.
LIBRARY["HoodGlass"] = _m("HoodGlass", "Tinted acrylic of a weather hood, seen through", color=(0.105, 0.078, 0.055), metallic=1.0, roughness=0.04)

RIB = 0.20  # metres from rib to rib: ten to the sheet's width


def coat(rng, h: int, w: int, color, dirt: float = 0.35, orange_peel: float = 1.0) -> Surface:
    """Factory enamel baked on zinc: even and hard, a little chalk, rain streaks, no brush and hardly a chip."""
    s = blank(h, w, color, 0.40)
    cloud, fine = noise(h, w, 6, rng, 4), noise(h, w, 120, rng, 3)
    s.color = s.color * (0.95 + 0.08 * cloud)[..., None]
    s.slope = gradient(0.00006 * orange_peel * fine, working_pixel())
    s.rough = np.clip(0.36 + 0.14 * cloud, 0.2, 1)
    down = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    streak = np.clip((value_noise(max(h, w), 120, rng, stretch=(1, 14)).astype(np.float32)[:h, :w] - 0.56) * 3.0, 0, 1) * (0.3 + 0.7 * down)
    film = np.clip(dirt * (0.5 * streak + 0.7 * np.clip(down * 3 - 2.1, 0, 1) * (0.5 + cloud)), 0, 0.7)
    s.color = s.color * (1 - film[..., None]) + np.array([0.24, 0.22, 0.19], np.float32) * film[..., None]
    s.rough = np.clip(s.rough + 0.3 * film, 0, 1)
    return s


def ribbed(rng, h: int, w: int, color) -> Surface:
    """Trapezoid sheet: flat pans and raised ribs that run up the wall, a screw with its washer in every second pan near both edges."""
    s = coat(rng, h, w, color)
    u = (np.arange(w, dtype=np.float32) + 0.5) / w * SHEET_METRES / RIB % 1.0
    d = np.abs(u - 0.5) * RIB  # from the rib's middle, in metres
    rise = np.clip((0.034 - d) / 0.016, 0, 1)
    rise = rise * rise * (3 - 2 * rise)
    high = np.broadcast_to(0.026 * rise, (h, w)).astype(np.float32)
    s.slope = s.slope + gradient(high, working_pixel())
    foot = np.exp(-(((d - 0.036) / 0.010) ** 2))  # dirt and shade collect at the rib's foot
    s.color = s.color * (1 - 0.16 * foot)[None, :, None]
    s.ao = np.clip(s.ao * (1 - 0.30 * foot)[None, :], 0, 1)
    pans = round(SHEET_METRES / RIB)
    spots = [((k + 0.0) / pans, y) for k in range(1, pans, 2) for y in (0.06, 0.94)]
    return screws(s, spots, 5.0)


def plastic(rng, h: int, w: int, color, grain: float = 1.0) -> Surface:
    """Moulded polyethylene: coloured right through, a fine leather grain, scuffs of ski edges, bleached on top."""
    s = blank(h, w, color, 0.46)
    fine, broad = noise(h, w, 240, rng, 3), noise(h, w, 7, rng, 5)
    down = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    pale = np.clip(0.32 - 0.5 * down + 0.3 * (broad - 0.5), 0, 0.35)[..., None]
    s.color = s.color * (0.93 + 0.12 * broad)[..., None]
    s.color = s.color * (1 - pale) + (0.55 * np.asarray(color, np.float32) + 0.32) * pale
    scuff = np.clip((value_noise(w, 900, rng, stretch=(26, 1), rows=h).astype(np.float32) - 0.80) * 9, 0, 1) * np.clip(broad * 2 - 0.7, 0, 1)
    s.color = s.color * (1 - 0.22 * scuff[..., None]) + 0.10 * scuff[..., None]
    s.slope = gradient(0.00011 * grain * fine - 0.00016 * scuff, working_pixel())
    s.rough = np.clip(0.42 + 0.14 * broad + 0.25 * scuff, 0.2, 1)
    return s


def vinyl(rng, h: int, w: int) -> Surface:
    """Black cushion cover: leather grain, a welded seam along both edges."""
    s = blank(h, w, (0.032, 0.031, 0.032), 0.52)
    cells = noise(h, w, 170, rng, 4)
    s.color = s.color * (0.8 + 0.5 * cells)[..., None]
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    seam = np.exp(-(((np.minimum(y, 1 - y) - 0.12) / 0.018) ** 2)) * np.ones((1, w), np.float32)
    s.slope = gradient(0.00026 * cells - 0.0016 * seam, working_pixel())
    s.rough = np.clip(0.44 + 0.22 * cells, 0, 1)
    return s


def tyre(rng, h: int, w: int) -> Surface:
    """A small drive tyre round its whole width: worn smooth in the middle, three grooves, grey with rubbed-off zinc."""
    s = blank(h, w, (0.040, 0.040, 0.042), 0.82)
    y = np.linspace(-1, 1, h, dtype=np.float32)[:, None]
    groove = sum(np.exp(-(((y - at) / 0.035) ** 2)) for at in (-0.34, 0.0, 0.34)) * np.ones((1, w), np.float32)
    wear = np.clip(1 - np.abs(y) * 1.7, 0, 1) * (0.6 + 0.6 * noise(h, w, 12, rng, 4))
    s.color = s.color * (1 - 0.7 * groove[..., None]) + np.array([0.085, 0.085, 0.085], np.float32) * wear[..., None]
    s.slope = gradient(-0.0030 * groove + 0.0002 * noise(h, w, 90, rng, 3), working_pixel())
    s.rough = np.clip(0.82 - 0.18 * wear, 0, 1)
    return s


def zinc(rng, h: int, w: int) -> Surface:
    """Hot-dip zinc after some winters, seen from where a guest stands: an even dull grey, its crystals no larger than a thumbnail and hardly paler or darker
    than each other. (`galvanised` of kestrel_scans has crystals as large as a hand, which on a thick tube look like a chessboard.)"""
    s = scans.bare_metal(rng, h, w, (0.520, 0.535, 0.545), 0.50, 0.08, tarnish=0.10, dark=(0.60, 0.60, 0.58))
    ident = scans.voronoi(w, 300, rng, rows=h)[2]
    spangle = (ident * 0.6180339887 % 1.0).astype(np.float32)
    s.color = np.clip(s.color * (0.975 + 0.05 * spangle)[..., None], 0, 1)
    s.rough = np.clip(s.rough + 0.10 + 0.05 * (spangle - 0.5), 0.2, 1)
    s.metal = np.clip(s.metal * 0.72, 0.3, 1)
    return s


def plate(rng, sheet: Sheet, band: str, ground, ink, lines, cap: float, edge: float = 7.0, draw=None) -> None:
    """A screen-printed aluminium plate: `lines` are (text, height of its middle, size)."""
    h, w = sheet.size(band)
    s = coat(rng, h, w, ground, dirt=0.22, orange_peel=0.4)
    layers = [(scans.frame_mask(h, w, edge, 4), ink)] if edge else []
    layers += [(letters(text, h, w, cap * h * size, 0.21 * cap * h * size, y=y, fit_to=0.84), ink) for text, y, size in lines]
    if draw:
        layers += [(shapes(h, w, draw), ink)]
    sheet.put(band, weather(paint(s, layers, None, 0.00003), rng, 0.22, 0.35))


def bar_picture(up: bool):
    """The sign every guest knows: a chair from the side, its bar, and an arrow the way the bar goes."""
    def draw(d, W, H):
        t = round(0.030 * H)
        seat = [(0.66, 0.22), (0.62, 0.48), (0.40, 0.48)]
        d.line([(x * W, y * H) for x, y in seat], fill=255, width=2 * t, joint="curve")
        bar = [(0.64, 0.24), (0.42, 0.30), (0.37, 0.58)] if not up else [(0.64, 0.24), (0.57, 0.12), (0.36, 0.10)]
        d.line([(x * W, y * H) for x, y in bar], fill=255, width=t, joint="curve")
        x, tip, back = 0.24, (0.12 if up else 0.52), (0.44 if up else 0.18)
        d.line([(x * W, back * H), (x * W, tip * H)], fill=255, width=t)
        s = 0.08 if up else -0.08
        d.polygon([(x * W, (tip - 0.4 * s) * H), ((x - 0.05) * W, (tip + s) * H), ((x + 0.05) * W, (tip + s) * H)], fill=255)

    return draw


def trim_modern(rng) -> Surface:
    sheet = Sheet("TrimModern", rng)
    for band, color in (("ribWhite", WHITE), ("ribOrange", ORANGE), ("ribBrown", BROWN)):
        sheet.put(band, ribbed(rng, *sheet.size(band), color))
    sheet.put("panel", coat(rng, *sheet.size("panel"), WHITE))
    sheet.put("plasticOrange", plastic(rng, *sheet.size("plasticOrange"), ORANGE))
    sheet.put("plasticBrown", plastic(rng, *sheet.size("plasticBrown"), BROWN))
    sheet.put("vinyl", vinyl(rng, *sheet.size("vinyl")))
    sheet.put("galvanised", zinc(rng, *sheet.size("galvanised")))
    sheet.put("cast", scans.bare_metal(rng, *sheet.size("cast"), (0.430, 0.430, 0.420), 0.52, 0.12, along=False, tarnish=0.30, dark=(0.22, 0.21, 0.20)))
    sheet.put("tyre", tyre(rng, *sheet.size("tyre")))
    plate(rng, sheet, "sesselbahn", ORANGE, SIGN_WHITE, [("SESSELBAHN", 0.5, 1.0)], 0.46, edge=0.0)
    plate(rng, sheet, "seats", SIGN_WHITE, ORANGE, [("4", 0.5, 1.0)], 0.62, edge=0.0)
    plate(rng, sheet, "chairNumber", SIGN_WHITE, INK, [], 0.46)  # blank: the game writes each chair's own number, as on the piste signs
    h, w = sheet.size("console")
    s = coat(rng, h, w, (0.300, 0.310, 0.300), 0.15)

    def rings(d, W, H):
        for x, y, r in ((0.22, 0.24, 0.10), (0.50, 0.24, 0.10), (0.78, 0.24, 0.10)):
            d.ellipse(((x - r) * W, (y - r) * H, (x + r) * W, (y + r) * H), fill=255)

    paint(s, [(shapes(h, w, rings), SIGN_WHITE), (shapes(h, w, lambda d, W, H: [d.ellipse(((0.14 + 0.12 * k) * W, 0.50 * H, (0.21 + 0.12 * k) * W, 0.57 * H), fill=255) for k in range(6)]), (0.05, 0.36, 0.09)),
              (shapes(h, w, lambda d, W, H: d.ellipse((0.36 * W, 0.66 * H, 0.64 * W, 0.94 * H), fill=255)), SIGN_YELLOW), (shapes(h, w, lambda d, W, H: d.ellipse((0.41 * W, 0.71 * H, 0.59 * W, 0.89 * H), fill=255)), (0.55, 0.02, 0.02))], None, 0.0002)
    sheet.put("console", s)
    plate(rng, sheet, "wait", SIGN_YELLOW, INK, [("HIER", 0.34, 1.0), ("WARTEN", 0.66, 1.0)], 0.20)
    plate(rng, sheet, "barShut", SIGN_BLUE, SIGN_WHITE, [("BÜGEL", 0.665, 1.0), ("SCHLIESSEN", 0.845, 1.0)], 0.100, draw=bar_picture(False))
    plate(rng, sheet, "barOpen", SIGN_BLUE, SIGN_WHITE, [("BÜGEL", 0.665, 1.0), ("ÖFFNEN", 0.845, 1.0)], 0.100, draw=bar_picture(True))
    plate(rng, sheet, "tipsUp", SIGN_BLUE, SIGN_WHITE, [("SKISPITZEN", 0.36, 1.0), ("HOCH", 0.68, 1.25)], 0.18)
    slope.TRIMS.setdefault("TrimModern", TRIMS["TrimModern"])
    slope.weathered_dull(sheet, ("sesselbahn", "seats", "wait", "barShut", "barOpen", "tipsUp"))
    return sheet.surface


SETS = {"TrimModern": (trim_modern, 61)}
scans.SETS.update(SETS)
slope.SETS.update(SETS)  # so that build_slope_sheets.py builds it
