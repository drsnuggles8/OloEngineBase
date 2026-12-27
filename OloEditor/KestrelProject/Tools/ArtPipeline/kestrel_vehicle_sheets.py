"""Paint and trim for vehicles: cars, coaches, lorries and tractors of every decade (#2147 part 2).

Two kinds of map set:

- **Paint**, one per colour: `CarPaintDove`, `CarPaintIvory` ... Only the colour map belongs to the paint; relief and ORM are
  one pair for all of them (`CarPaintNormal`, `CarPaintORM`), so another colour costs 1.3 MiB. All paints have the same
  layout, so a car changes its colour by changing this one material: same mesh, same buffer. A paint map holds everything
  that depends on the colour or on the single car: the body with the road's dirt and salt on its lower part, a second colour
  for a roof, the seats, and four number plates (one per body shape).
- **TrimVehicle**, shared by all: chrome, rubber, tyre, frame black, cloth, wood, lamps, instruments. Later decades add
  their own strips to a sheet of their own and keep this one for what does not change.

Importing this module adds the sheets to kestrel_scans.TRIMS and to kestrel_materials.LIBRARY. Build the maps with
build_vehicle_sheets.py. Number plates are invented: white on black as in Austria until 1989, with a letter no province had.
"""

from __future__ import annotations

import math
from pathlib import Path

import numpy as np

import kestrel_scans as scans
from kestrel_materials import LIBRARY, _m, import_settings, value_noise, write_png
from kestrel_scans import MAP_SCALE, ORM_DIVISOR, SHEET, SHEET_METRES, Band, Sheet, Surface, _stack, blank, blur, gradient, luma, noise, working_pixel

# --- layout -------------------------------------------------------------------------------------

DIRT_TOP = 0.80  # metres above the ground: over this the paint is clean
SILL = 0.16  # metres above the ground: the lowest line of the body strip
PAINT_TRIM = {
    "body": Band(0, 600),  # the foot is SILL, row 90 is DIRT_TOP, above it only clean paint
    "second": Band(600, 696),
    "seat": Band(696, 792),
    **{f"plate{k}": Band(792 + 116 * (k // 2), 792 + 116 * (k // 2) + 114, (512 * (k % 2), 512 * (k % 2) + 504)) for k in range(4)},
}
CLEAN_ROW = 90
PLATE = (0.44, 0.10)  # metres; a plate cell has this shape

TRIMS = {
    "TrimVehicle": {
        **_stack(("chrome", 64), ("steel", 48), ("black", 80), ("rubber", 48), ("tyre", 96), ("tread", 96), ("wheel", 64), ("cloth", 96), ("mat", 48), ("wood", 64), ("bakelite", 24), ("silver", 24), ("strap", 32), ("gap", 32)),
        "headlamp": Band(816, 1022, (0, 206)),
        "tail": Band(816, 918, (208, 310)),
        "amber": Band(920, 1022, (208, 310)),
        "instruments": Band(816, 918, (312, 518)),
        "louvres": Band(920, 1022, (312, 518)),
        "mesh": Band(816, 1022, (520, 726)),
        "radiator": Band(816, 1022, (728, 934)),
    },
}


# name: (body, second colour, seats), as they look on a colour chart (sRGB)
PAINTS = {
    "Dove": ((0.235, 0.385, 0.500), (0.800, 0.770, 0.665), (0.420, 0.405, 0.380)),
    "Ivory": ((0.810, 0.775, 0.655), (0.810, 0.775, 0.655), (0.430, 0.120, 0.090)),
    "Wine": ((0.265, 0.038, 0.048), (0.265, 0.038, 0.048), (0.560, 0.480, 0.360)),
    "Reed": ((0.395, 0.540, 0.450), (0.815, 0.795, 0.700), (0.330, 0.375, 0.330)),
    "Fawn": ((0.560, 0.455, 0.325), (0.300, 0.185, 0.120), (0.360, 0.235, 0.160)),
    "Night": ((0.050, 0.064, 0.100), (0.050, 0.064, 0.100), (0.360, 0.080, 0.070)),
}
SHAPES = ("Round", "Bubble", "Family", "Estate")  # which plate is whose
PLATES = {
    "Dove": ("R 2.417", "R 11.306", "R 7.052", "R 9.731"),
    "Ivory": ("R 5.093", "R 3.875", "R 12.640", "R 4.128"),
    "Wine": ("R 8.264", "R 6.519", "R 1.983", "R 10.457"),
    "Reed": ("R 3.701", "R 9.248", "R 5.836", "R 12.095"),
    "Fawn": ("R 10.582", "R 2.760", "R 8.419", "R 6.334"),
    "Night": ("R 1.146", "R 7.392", "R 4.875", "R 2.608"),
}

# Working vehicles wear one livery each: (body, second colour, seats) and what stands in the four plate cells: (text, ground, ink).
BLACK, WHITE = (0.030, 0.031, 0.034), (0.860, 0.855, 0.820)
WORK = {
    "Post": (((0.725, 0.560, 0.040), (0.835, 0.805, 0.700), (0.330, 0.190, 0.115)),
        (("R 20.153", BLACK, WHITE), ("TALPOST", (0.725, 0.560, 0.040), (0.060, 0.050, 0.045)), ("TALBAHNHOF", BLACK, WHITE), ("LINIE 4", WHITE, BLACK))),
    "Lorry": (((0.155, 0.255, 0.290), (0.420, 0.105, 0.065), (0.270, 0.170, 0.110)),
        (("R 14.902", BLACK, WHITE), ("TALFRACHT", (0.155, 0.255, 0.290), WHITE), ("HOLZ", (0.155, 0.255, 0.290), WHITE), ("3,5 T", (0.155, 0.255, 0.290), WHITE))),
    "Farm": (((0.470, 0.085, 0.045), (0.560, 0.500, 0.340), (0.300, 0.200, 0.130)),
        (("R 877", BLACK, WHITE), ("R 877", BLACK, WHITE), ("16 PS", (0.470, 0.085, 0.045), WHITE), ("R 877", BLACK, WHITE))),
    # The touring coach of about 1975 (#2353): cream over a brown band. The firm's name is a cell of this map, so another language is another map.
    "Touring": (((0.835, 0.790, 0.665), (0.265, 0.150, 0.085), (0.460, 0.235, 0.095)),
        (("R 52.318", BLACK, WHITE), ("ANNA FAHRT REISEN", (0.265, 0.150, 0.085), (0.880, 0.835, 0.700)), ("SKICLUB", WHITE, BLACK), ("48 SITZE", WHITE, BLACK))),
}
SALTED = {"Touring"}  # beside the cars after 1965: driven on roads strewn with salt
COLOURS = {**PAINTS, **{name: livery for name, (livery, _) in WORK.items()}}
CELLS = {**{name: tuple((text, BLACK, WHITE) for text in numbers) for name, numbers in PLATES.items()}, **{name: cells for name, (_, cells) in WORK.items()}}

# The cars after 1965 (#2353), one paint for each year they stand for; plates in the order of MODERN_SHAPES, black on white from 1990 on.
# SquareHatchback wears the first, SmoothSaloon the third.
MODERN = {
    "Mandarin": ((0.820, 0.330, 0.060), (0.820, 0.330, 0.060), (0.225, 0.150, 0.100)),
    "Marine": ((0.075, 0.120, 0.225), (0.075, 0.120, 0.225), (0.250, 0.265, 0.290)),
    "Silver": ((0.640, 0.655, 0.665), (0.640, 0.655, 0.665), (0.085, 0.085, 0.090)),
}
MODERN_SHAPES = ("Angular", "Wedge", "Tall", "Slant")
_INK, _FIELD = (0.030, 0.031, 0.034), (0.860, 0.860, 0.845)
COLOURS.update(MODERN)
CELLS.update({
    "Mandarin": (("R 31.482", BLACK, WHITE), ("TAL 904 C", _FIELD, _INK), ("TAL 118 FB", _FIELD, _INK), ("R 44.106", BLACK, WHITE)),
    "Marine": (("R 28.067", BLACK, WHITE), ("TAL 263 A", _FIELD, _INK), ("TAL 541 GS", _FIELD, _INK), ("R 41.958", BLACK, WHITE)),
    "Silver": (("R 35.719", BLACK, WHITE), ("TAL 387 B", _FIELD, _INK), ("TAL 692 KM", _FIELD, _INK), ("R 38.274", BLACK, WHITE)),
})

scans.TRIMS.update(TRIMS)
LIBRARY["TrimVehicle"] = _m("TrimVehicle", "Chrome, rubber, tyre, frame, cloth and lamps of vehicles", repeat=SHEET_METRES, size=SHEET * MAP_SCALE, maps="TrimVehicle", scanned=True, sheet=True)
for _name in COLOURS:
    scans.TRIMS[f"CarPaint{_name}"] = PAINT_TRIM
    LIBRARY[f"CarPaint{_name}"] = _m(f"CarPaint{_name}", f"Vehicle paint, {_name.lower()}, with road dirt, a second colour, seats and plates", repeat=SHEET_METRES, size=SHEET, maps=f"CarPaint{_name}", scanned=True, sheet=True)
# Window glass one looks through. `alpha` is read by kestrel_vehicle_kit: the shared binder writes opaque materials only.
# It is written as a thin dark metal: a blended surface shows only `alpha` of its reflection, and as glass proper (4 %) that is nothing.
# 0.34 x 0.24 gives the 8 % that the two faces of a pane throw back, and takes a third of the light from what is behind.
LIBRARY["CarGlass"] = _m("CarGlass", "Car window glass, seen through", color=(0.235, 0.250, 0.245), metallic=1.0, roughness=0.02)
# The ribbed glass before a headlamp's reflector: TrimVehicle's own maps, so no memory of its own, but blended.
scans.TRIMS["CarLens"] = TRIMS["TrimVehicle"]
LIBRARY["CarLens"] = _m("CarLens", "Ribbed lamp glass, seen through", repeat=SHEET_METRES, size=SHEET * MAP_SCALE, maps="TrimVehicle", scanned=True, sheet=True)

GLYPHS = {
    ",": [[(0.1, 0.1), (-0.3, -1.1)]],
    "4": [[(3.0, 0), (3.0, 6), (0, 1.8), (4.2, 1.8)]],
    "6": [[(3.6, 5.2), (2.8, 6), (1.2, 6), (0, 4.6), (0, 1.2), (1, 0), (3, 0), (4, 1.1), (4, 2.5), (3, 3.5), (1, 3.5), (0, 2.4)]],
    "8": [[(1.2, 3.2), (0.3, 4), (0.3, 5.2), (1.2, 6), (2.8, 6), (3.7, 5.2), (3.7, 4), (2.8, 3.2), (1.2, 3.2), (0, 2.2), (0, 1), (1, 0), (3, 0), (4, 1), (4, 2.2), (2.8, 3.2)]],
    "9": [[(0.4, 0.8), (1.2, 0), (2.8, 0), (4, 1.4), (4, 4.8), (3, 6), (1, 6), (0, 4.9), (0, 3.5), (1, 2.5), (3, 2.5), (4, 3.6)]],
}
for _glyph, _strokes in GLYPHS.items():
    scans.GLYPHS.setdefault(_glyph, _strokes)


# --- paint --------------------------------------------------------------------------------------


def road_film(rng, height: int, width: int) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """What a winter road leaves on a body: (dust, salt, drops), each 0..1; row 0 is DIRT_TOP and the last row the sill."""
    down = np.linspace(0, 1, height, dtype=np.float32)[:, None]
    broad = noise(height, width, 6, rng, 4)
    grain = noise(height, width, 110, rng, 5)
    reach = np.clip((down - 0.30 + 0.30 * (broad - 0.5)) / 0.62, 0, 1) ** 1.15
    dust = np.clip(reach * (0.95 + 0.55 * (broad - 0.5)) + 0.26 * (grain - 0.5) * np.sqrt(reach) * (0.25 + 0.75 * reach) + 0.35 * np.clip((down - 0.78) / 0.22, 0, 1), 0, 1)
    # Spray: droplets thrown up behind the wheels, more of them the lower they are, each dried to a ring.
    drops = np.zeros((height, width), np.float32)
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    for _ in range(900):
        cy = height * (1 - rng.random() ** 1.5 * 0.66)
        cx, r = rng.uniform(0, width), rng.uniform(1.0, 3.0) * width / 2048 * (1 + 0.8 * rng.random() ** 6)
        a, b = int(max(0, cy - 3 * r)), int(min(height, cy + 3 * r + 1))
        c, d = int(max(0, cx - 3 * r)), int(min(width, cx + 3 * r + 1))
        if a >= b or c >= d:
            continue
        g = np.hypot(x[a:b, c:d] - cx, (y[a:b, c:d] - cy) * 0.8) / r
        drops[a:b, c:d] = np.maximum(drops[a:b, c:d], np.clip(1.15 - g, 0, 1) * rng.uniform(0.35, 1.0))
    # Melt water ran down through it and left pale salt at the edges of its tracks.
    run = value_noise(width, 150, rng, stretch=(1, 16), rows=height).astype(np.float32)
    track = np.clip((run - 0.60) * 4, 0, 1) * np.clip(down * 2.2 - 0.5, 0, 1)
    crust = np.clip((noise(height, width, 160, rng, 4) - 0.56) * 6, 0, 1) * np.clip((noise(height, width, 8, rng, 4) - 0.42) * 4, 0, 1)
    salt = np.clip(0.75 * crust * reach + 0.5 * np.clip(blur(track, 3 * width / 2048) - 0.8 * track, 0, 1), 0, 1)
    dust = np.clip(dust * (1 - 0.16 * track), 0, 1)
    return np.clip(dust, 0, 1), salt, drops


def painted_body(colour, film, rng, height: int, width: int, salted: bool = False) -> Surface:
    """Two coats of enamel, waxed once a year: colour, and the road's film on its lower part. `salted`: a road strewn with salt, as since about 1965, dries pale grey;
    a grey as dark as the grit of the 1950s looks like rust on an orange car. Only the colour differs, so all paints still share their relief."""
    clean = round(height * CLEAN_ROW / 600)
    dust, salt, drops = (np.concatenate([np.zeros((clean, width), np.float32), f]) for f in film)
    s = blank(height, width, colour, 0.065)
    s.color *= (0.985 + 0.03 * noise(height, width, 4, rng, 3))[..., None]
    # The film is thin: on a pale car it darkens a little, on a dark one it greys a lot.
    thin = 0.80 - 0.30 * float(np.dot(colour, (0.2126, 0.7152, 0.0722)))
    dry = (dust, (0.735, 0.745, 0.760), min(0.84, thin + 0.18)) if salted else (dust, (0.500, 0.498, 0.490), thin)
    if salted:  # it covers where the wheels throw it and hardly tints the rest: half a film of grey over orange is brown
        dry = (dust**1.7, *dry[1:])
    for mask, tone, strength in (dry, (drops, (0.520, 0.515, 0.505), 0.28 * thin), (salt, (0.700, 0.705, 0.705), 0.34)):
        k = (mask * strength)[..., None]
        s.color = s.color * (1 - k) + np.asarray(tone, np.float32) * k
    cover = np.clip(dust * 0.95 + 0.6 * drops + 0.7 * salt, 0, 1)
    s.rough = np.clip(0.050 + 0.72 * cover, 0, 1)
    # Waxed enamel throws back more than bare plastic: a little of it is written as metal, which a two-value material has no other way to say.
    s.metal = np.full((height, width), 0.14, np.float32) * (1 - cover)
    grain = noise(height, width, 220, rng, 3)
    s.slope = gradient((0.00016 * grain + 0.00012 * drops) * cover, SHEET_METRES / width)
    # No occlusion: a film of dirt hides no sky, its colour already darkens the paint (#2215).
    return s


def upholstery(colour, rng, height: int, width: int) -> Surface:
    """Leathercloth in pleats a hand wide, worn paler on the ridges."""
    s = blank(height, width, colour, 0.52)
    x = np.arange(width, dtype=np.float32)[None, :] / width * 32
    pleat = np.abs(np.sin(math.pi * x)) ** 0.5 * np.ones((height, 1), np.float32)
    grain = noise(height, width, 160, rng, 3)
    s.color = np.clip(s.color * (0.55 + 0.45 * pleat + 0.12 * (grain - 0.5) + 0.12 * (noise(height, width, 6, rng, 4) - 0.5))[..., None], 0, 1)
    s.slope = np.clip(gradient(0.006 * pleat + 0.0003 * grain, SHEET_METRES / width), -0.9, 0.9)
    s.ao = 0.55 + 0.45 * pleat
    return s


def number_plate(text: str, ground, colour, film, rng, height: int, width: int, on_paint: bool = False) -> Surface:
    """Painted tin with a rim and letters, spattered at its lower edge: number plates, black with white figures, and signs.
    `on_paint`: written straight on a coach's band of the same colour, so without a rim and as clean as the band."""
    from PIL import Image

    s = blank(height, width, ground, 0.30)
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    inset = np.minimum(np.minimum(x, width - 1 - x), np.minimum(y, height - 1 - y)) / height
    rim = np.clip((inset - 0.045) * 60, 0, 1) * np.clip((0.085 - inset) * 60, 0, 1)
    w, h = width, height
    wide = max(1.0, len(text) / 8.0)  # a long word is drawn on a wider board and narrowed to the cell
    ink = scans.lettering(text, h * 2, round(w * 2 * wide), 0.56 * h * 2 / MAP_SCALE, 0.118 * h * 2 / MAP_SCALE, y=0.5, spacing=1.75)
    ink = np.asarray(Image.fromarray((ink * 255).astype(np.uint8)).resize((w, h), Image.Resampling.LANCZOS), np.float32) / 255
    white = (ink if on_paint else np.maximum(rim, ink))[..., None]
    s.color = s.color * (1 - white) + np.asarray(colour, np.float32) * white
    if on_paint:
        return s
    dust = np.clip(film[0][-height:, :width] * 0.55 * np.linspace(0.15, 1, height, dtype=np.float32)[:, None] + 0.35 * film[2][-height:, :width], 0, 1)[..., None]
    s.color = s.color * (1 - dust) + np.array([0.47, 0.465, 0.455], np.float32) * dust
    s.rough = np.clip(0.30 + 0.45 * dust[..., 0], 0, 1)
    return s


def paint_map(name: str) -> Surface:
    """One paint's whole map, SHEET pixels a side. The random numbers are the same for each paint, so their relief and ORM are too."""
    body, second, seat = COLOURS[name]
    rng = np.random.default_rng(61)
    out = blank(SHEET, SHEET)
    k = 2  # painted at twice the size
    rows = 600 * k
    film = road_film(rng, rows - round(rows * CLEAN_ROW / 600), SHEET * k)
    out.paste(painted_body(body, film, rng, rows, SHEET * k, name in MODERN or name in SALTED).resized(600, SHEET), 0)
    zero = tuple(np.zeros((96 * k - round(96 * k * CLEAN_ROW / 600), SHEET * k), np.float32) for _ in range(3))
    out.paste(painted_body(second, zero, rng, 96 * k, SHEET * k).resized(96, SHEET), 600)
    out.paste(upholstery(seat, rng, 96 * k, SHEET * k).resized(96, SHEET), 696)
    for i in range(4):
        b = PAINT_TRIM[f"plate{i}"]
        h, w = b.y1 - b.y0, b.cell[1] - b.cell[0]
        out.paste(number_plate(*CELLS[name][i], film, rng, h * k, w * k, CELLS[name][i][1] == second).resized(h, w), b.y0, b.cell[0])
    return out


# --- trim ---------------------------------------------------------------------------------------


def chrome(rng, height, width) -> Surface:
    s = blank(height, width, (0.86, 0.865, 0.86), 0.055, 1.0)
    haze = np.clip((noise(height, width, 12, rng, 5) - 0.50) * 2.6, 0, 1)
    pits = 0.6 * np.clip((noise(height, width, 230, rng, 4) - 0.78) * 9, 0, 1) * np.clip((noise(height, width, 7, rng, 3) - 0.55) * 3, 0, 1)
    s.color = np.clip(s.color * (1 - 0.16 * haze)[..., None], 0, 1)
    s.color = s.color * (1 - pits[..., None]) + np.array([0.34, 0.20, 0.12], np.float32) * pits[..., None]
    s.rough = np.clip(0.055 + 0.16 * haze + 0.5 * pits, 0, 1)
    s.metal = 1 - 0.8 * pits
    s.slope = gradient(-0.00006 * pits, working_pixel())
    return s


def frame_black(rng, height, width) -> Surface:
    """Bitumen paint under the body with the road's grey on it."""
    s = blank(height, width, (0.040, 0.040, 0.042), 0.72)
    dust = np.clip((noise(height, width, 8, rng, 5) - 0.34) * 1.5, 0, 1)
    s.color = np.clip(s.color * (1 - 0.7 * dust[..., None]) + np.array([0.27, 0.25, 0.225], np.float32) * 0.7 * dust[..., None], 0, 1)
    rust = np.clip((noise(height, width, 30, rng, 5) - 0.64) * 6, 0, 1)[..., None]
    s.color = s.color * (1 - rust) + np.array([0.20, 0.095, 0.05], np.float32) * rust
    s.rough = np.clip(0.62 + 0.25 * dust, 0, 1)
    s.slope = gradient(0.0008 * noise(height, width, 60, rng, 4), working_pixel())
    return s


def rubber(rng, height, width, tone=0.030) -> Surface:
    s = blank(height, width, (tone, tone, tone * 1.03), 0.58)
    bloom = noise(height, width, 14, rng, 5)
    s.color = np.clip(s.color * (0.7 + 0.8 * bloom)[..., None] + 0.018 * bloom[..., None], 0, 1)
    s.rough = np.clip(0.50 + 0.22 * bloom, 0, 1)
    s.slope = gradient(0.0002 * noise(height, width, 90, rng, 3), working_pixel())
    return s


def tyre_wall(rng, height, width) -> Surface:
    """A tyre's side from the rim (last row) to the shoulder (row 0): scuff rib, fine ribs, dust thrown up from the road. No maker's name."""
    s = rubber(rng, height, width, 0.040)
    v = np.arange(height, dtype=np.float32)[:, None] / height
    ribs = np.exp(-(((v - 0.30) / 0.030) ** 2)) + 0.8 * np.exp(-(((v - 0.86) / 0.035) ** 2)) + 0.35 * np.clip(np.sin(v * math.tau * 26), 0, 1) * ((v > 0.38) & (v < 0.52))
    x = np.arange(width, dtype=np.float32)[None, :] / width
    knobs = np.clip(np.sin(x * math.tau * 60) * 4, 0, 1) * ((v > 0.04) & (v < 0.22))
    height_map = (0.0032 * ribs + 0.0034 * knobs) * np.ones((height, width), np.float32)
    # The tyre's size, moulded twice round the wall. No maker's name: there is none.
    words = np.zeros((height, width), np.float32)
    for left in (0.10, 0.60):
        words = np.maximum(words, scans.lettering("5.20-13  WINTER", height, width, 11.5, 1.9, y=0.665, spacing=2.4, left=left))
    height_map = height_map + 0.0022 * words
    s.slope = s.slope + np.clip(gradient(blur(height_map, 2), working_pixel()), -1, 1)
    dust = np.clip(0.55 * (1 - v) + 0.34 + 0.8 * (noise(height, width, 10, rng, 5) - 0.5), 0, 1) * (1 - 0.35 * knobs)
    raised = np.clip(ribs + words, 0, 1)[..., None]
    s.color = s.color * (1 - 0.36 * dust[..., None]) + np.array([0.29, 0.295, 0.30], np.float32) * 0.36 * dust[..., None]
    s.color = np.clip(s.color + 0.085 * raised, 0, 1)
    snow = np.clip((noise(height, width, 26, rng, 4) - 0.60) * 7, 0, 1) * np.clip(1.0 - v * 3.2, 0, 1)
    s.color = s.color * (1 - 0.8 * snow[..., None]) + np.array([0.80, 0.82, 0.85], np.float32) * 0.8 * snow[..., None]
    s.rough = np.clip(s.rough + 0.2 * dust, 0, 1)
    s.ao = np.clip(1 - 0.25 * (1 - knobs) * (v < 0.22), 0, 1).astype(np.float32) * np.ones((height, width), np.float32)
    return s


def tyre_tread(rng, height, width) -> Surface:
    """A winter tread across the band: two zigzag ribs between rows of blocks, snow packed in the grooves."""
    s = rubber(rng, height, width, 0.040)
    v = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / width
    zig = 0.030 * (np.abs(((x * 80) % 1.0) - 0.5) * 4 - 1)
    groove = np.zeros((height, width), np.float32)
    for centre in (0.27, 0.50, 0.73):
        groove = np.maximum(groove, np.clip(1.6 - np.abs(v - centre - zig) / 0.020, 0, 1))
    blocks = np.clip(1.5 - np.abs(((x * 80 + 0.25) % 1.0) - 0.5) / 0.10, 0, 1) * ((v < 0.24) | (v > 0.76))
    groove = np.maximum(groove, blocks)
    s.slope = s.slope + np.clip(gradient(-0.007 * blur(groove, 1.5), working_pixel()), -1.1, 1.1)
    s.ao = 1 - 0.7 * groove
    pack = groove * np.clip((noise(height, width, 18, rng, 4) - 0.30) * 3.5, 0, 1)
    s.color = np.clip(s.color * (1 - 0.7 * groove[..., None]), 0, 1)
    s.color = s.color * (1 - 0.85 * pack[..., None]) + np.array([0.74, 0.76, 0.79], np.float32) * 0.85 * pack[..., None]
    dust = np.clip((noise(height, width, 12, rng, 4) - 0.3) * 1.2, 0, 1)[..., None] * 0.35
    s.color = s.color * (1 - dust) + np.array([0.36, 0.34, 0.32], np.float32) * dust
    return s


def wheel_enamel(rng, height, width) -> Surface:
    """Ivory stove enamel on a wheel disc; brake dust and salt."""
    s = blank(height, width, (0.780, 0.745, 0.640), 0.24)
    v = np.linspace(0, 1, height, dtype=np.float32)[:, None]
    grime = np.clip((noise(height, width, 11, rng, 5) - 0.26) * 1.7 + 0.30 * np.abs(2 * v - 1) ** 2 + 0.7 * (noise(height, width, 70, rng, 4) - 0.5), 0, 1)
    s.color = s.color * (1 - 0.72 * grime[..., None]) + np.array([0.40, 0.392, 0.375], np.float32) * 0.72 * grime[..., None]
    s.rough = np.clip(0.26 + 0.50 * grime, 0, 1)
    return s


def headliner(rng, height, width) -> Surface:
    s = blank(height, width, (0.52, 0.48, 0.41), 0.95)
    s.color = np.clip(s.color * (0.80 + 0.3 * noise(height, width, 200, rng, 3) + 0.14 * noise(height, width, 6, rng, 4))[..., None], 0, 1)
    s.slope = gradient(0.0006 * noise(height, width, 220, rng, 2), working_pixel())
    return s


def lamp_glass(rng, height: int, width: int) -> Surface:
    """The glass before a headlamp's bowl: upright ribs, a band of finer ones across the middle, a smooth rim. Clear: the bowl and
    the bulb behind it are modelled."""
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    u, v = (x + 0.5) / width * 2 - 1, (y + 0.5) / height * 2 - 1
    r = np.hypot(u, v)
    s = blank(height, width, (0.66, 0.68, 0.675), 0.05, 0.45)
    middle = np.clip((0.30 - np.abs(v)) * 30, 0, 1)
    broad, fine = np.abs(np.sin(u * math.pi * 13)), np.abs(np.sin(u * math.pi * 26))
    ribs = (broad * (1 - middle) + 0.6 * fine * middle) * np.clip((0.985 - r) * 60, 0, 1)
    s.slope = np.clip(gradient(0.0021 * ribs, 0.18 / width), -0.55, 0.55)
    s.color = np.clip(s.color * (0.70 + 0.30 * ribs)[..., None], 0, 1)
    return s


def lens(rng, height: int, width: int, colour) -> Surface:
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    u, v = (x + 0.5) / width * 2 - 1, (y + 0.5) / height * 2 - 1
    s = blank(height, width, colour, 0.12)
    ribs = 0.5 + 0.5 * np.cos(v * math.pi * 12)
    glow = np.exp(-((u / 0.55) ** 2 + ((v + 0.1) / 0.6) ** 2))
    s.color = np.clip(s.color * (0.55 + 0.55 * glow + 0.22 * ribs)[..., None], 0, 1)
    s.slope = np.clip(gradient(0.0012 * ribs, working_pixel()), -0.5, 0.5)
    return s


def instruments(rng, height: int, width: int) -> Surface:
    """A round speedometer to 120 between two small dials, in ivory. No maker's name; the figures are ticks."""
    s = blank(height, width, (0.045, 0.045, 0.048), 0.35)
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    for cx, radius in ((0.50, 0.44), (0.16, 0.24), (0.84, 0.24)):
        d = np.hypot(x - cx * width, y - 0.5 * height) / height
        a = np.arctan2(y - 0.5 * height, x - cx * width)
        ring = np.clip((radius - d) * 160, 0, 1) * np.clip((d - radius * 0.90) * 160, 0, 1)
        face = np.clip((radius * 0.90 - d) * 160, 0, 1)
        s.color = s.color * (1 - face[..., None]) + np.array([0.74, 0.70, 0.58], np.float32) * face[..., None]
        s.color = s.color * (1 - ring[..., None]) + np.array([0.70, 0.70, 0.69], np.float32) * ring[..., None]
        s.metal = np.maximum(s.metal, ring)
        turn = (a / math.tau + 0.75) % 1.0
        ticks = (np.abs(((turn * 16) % 1.0) - 0.5) > 0.42) * (d > radius * 0.62) * (d < radius * 0.80) * (turn > 0.12) * (turn < 0.88)
        hand = (np.abs(np.sin(a - 2.3)) * d < 0.012) * (np.cos(a - 2.3) > 0) * (d < radius * 0.72)
        mark = np.clip(ticks.astype(np.float32) + hand + (d < 0.03), 0, 1)[..., None]
        s.color = s.color * (1 - mark) + np.array([0.06, 0.05, 0.05], np.float32) * mark
    return s


def louvres(rng, height: int, width: int) -> Surface:
    s = frame_black(rng, height, width)
    s.color = np.full_like(s.color, 0.33)
    v = np.arange(height, dtype=np.float32)[:, None] / height
    step = (v * 8) % 1.0
    slit = np.clip((step - 0.62) * 12, 0, 1) * np.clip((0.97 - step) * 30, 0, 1) * np.ones((1, width), np.float32)
    s.color = s.color * (1 - 0.94 * slit[..., None])
    s.ao = 1 - 0.8 * slit
    return s


def grille_mesh(rng, height: int, width: int) -> Surface:
    """Woven wire before a dark engine bay."""
    s = blank(height, width, (0.012, 0.012, 0.013), 0.8)
    y, x = np.mgrid[0:height, 0:width].astype(np.float32)
    n = 26
    a, b = np.abs(((x / width * n) % 1.0) - 0.5), np.abs(((y / height * n) % 1.0) - 0.5)
    wire = np.clip(1.4 - np.minimum(a, b) / 0.10, 0, 1)
    s.color = s.color * (1 - wire[..., None]) + np.array([0.30, 0.30, 0.29], np.float32) * wire[..., None]
    s.metal = 0.7 * wire
    s.rough = 0.8 - 0.35 * wire
    s.slope = np.clip(gradient(0.0014 * wire, working_pixel()), -0.8, 0.8)
    s.ao = 0.35 + 0.65 * wire
    return s


def radiator(rng, height: int, width: int) -> Surface:
    """A radiator's core for a mouth three times as wide as high: upright gills a few millimetres apart, soldered to level tubes."""
    s = blank(height, width, (0.190, 0.190, 0.192), 0.42, 0.45)
    x = np.arange(width, dtype=np.float32)[None, :] / width
    v = np.arange(height, dtype=np.float32)[:, None] / height
    gill = 0.5 + 0.5 * np.cos(x * math.tau * 78)
    tube = np.clip(np.cos(v * math.tau * 11) * 3 - 1.6, 0, 1)
    face = np.maximum(gill * (1 - tube), 0.75 * tube) * np.ones((height, width), np.float32)
    s.color = np.clip(s.color * (0.18 + 1.05 * face + 0.25 * (noise(height, width, 14, rng, 4) - 0.5))[..., None], 0, 1)
    s.ao = 0.35 + 0.65 * face
    return s


def trim_vehicle(rng) -> Surface:
    sheet = Sheet("TrimVehicle", rng)
    sheet.put("chrome", chrome(rng, *sheet.size("chrome")))
    sheet.put("steel", scans.bare_metal(rng, *sheet.size("steel"), (0.56, 0.565, 0.56), 0.34, 0.12, tarnish=0.25, dark=(0.40, 0.36, 0.31)))
    sheet.put("black", frame_black(rng, *sheet.size("black")))
    sheet.put("rubber", rubber(rng, *sheet.size("rubber")))
    sheet.put("tyre", tyre_wall(rng, *sheet.size("tyre")))
    sheet.put("tread", tyre_tread(rng, *sheet.size("tread")))
    sheet.put("wheel", wheel_enamel(rng, *sheet.size("wheel")))
    sheet.put("cloth", headliner(rng, *sheet.size("cloth")))
    mat = rubber(rng, *sheet.size("mat"), 0.045)
    ribs = 0.5 + 0.5 * np.cos(np.arange(mat.shape[0], dtype=np.float32)[:, None] / mat.shape[0] * math.tau * 12)
    mat.slope = mat.slope + np.clip(gradient(0.0016 * ribs * np.ones(mat.shape, np.float32), working_pixel()), -0.8, 0.8)
    sheet.put("mat", mat)
    old = scans._boards("old_planks_02", scans.OLD)
    sheet.put("wood", scans.timber(old[2], rng, *sheet.size("wood"), (0.55, 0.385, 0.225), 0.85, 1.0, 0.25))
    dark = blank(*sheet.size("bakelite"), (0.70, 0.655, 0.54), 0.22)
    dark.color = np.clip(dark.color * (0.94 + 0.12 * noise(*dark.shape, 10, rng, 4))[..., None], 0, 1)
    sheet.put("bakelite", dark)
    bright = blank(*sheet.size("silver"), (0.95, 0.955, 0.95), 0.13, 1.0)  # a lamp's silvered bowl
    sheet.put("silver", bright)
    sheet.put("strap", scans.regrade(scans.fit(scan_leather(), *sheet.size("strap")), (0.25, 0.145, 0.085)))
    sheet.put("gap", blank(*sheet.size("gap"), (0.006, 0.006, 0.007), 0.95))
    sheet.put("headlamp", lamp_glass(rng, *sheet.size("headlamp")))
    sheet.put("tail", lens(rng, *sheet.size("tail"), (0.42, 0.015, 0.012)))
    sheet.put("amber", lens(rng, *sheet.size("amber"), (0.72, 0.30, 0.03)))
    sheet.put("instruments", instruments(rng, *sheet.size("instruments")))
    sheet.put("louvres", louvres(rng, *sheet.size("louvres")))
    sheet.put("mesh", grille_mesh(rng, *sheet.size("mesh")))
    sheet.put("radiator", radiator(rng, *sheet.size("radiator")))
    return sheet.surface


def scan_leather() -> Surface:
    return scans.scan("brown_leather")


scans.SETS["TrimVehicle"] = (trim_vehicle, 60)


def bake_paints(stage: Path) -> list[str]:
    """Every paint's colour map, and the relief and ORM they share. Returns the file names."""
    names = []

    def write(file: str, kind: str, pixels) -> None:
        write_png(stage / file, pixels, best_filter=True)
        (stage / (file + ".oloimport")).write_text(import_settings(kind), encoding="utf-8", newline="\n")
        names.extend([file, file + ".oloimport"])

    shared = None
    for name in COLOURS:
        s = paint_map(name)
        write(f"CarPaint{name}Color.png", "Color", s.color)
        n = np.stack([-s.slope[..., 0], -s.slope[..., 1], np.ones(s.shape, np.float32)], -1)
        n /= np.linalg.norm(n, axis=-1, keepdims=True)
        small = s.resized(SHEET // ORM_DIVISOR, SHEET // ORM_DIVISOR)
        # The plates differ in ink only, which has no relief and hardly any gloss of its own; the first paint's maps serve all.
        shared = shared or (n * 0.5 + 0.5, np.stack([small.ao, small.rough, small.metal], -1))
    write("CarPaintNormal.png", "Normal", shared[0])
    write("CarPaintORM.png", "ORM", shared[1])
    return names
