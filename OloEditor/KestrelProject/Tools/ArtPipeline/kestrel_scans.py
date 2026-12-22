"""KESTREL's scan-based surfaces: CC0 photogrammetry turned into tiling sets and trim sheets (#2147).

The sets in kestrel_materials.py are synthesised from noise, which reads as painted plastic close
up. These are built from Poly Haven scans (https://polyhaven.com, CC0-1.0): real boards, enamel,
stone and render, cut, regraded and composed into the few sets the 1950s resort needs.
`build_scans.py` runs it (any Python 3.10+ with numpy, scipy and Pillow; no Blender).

Two kinds of set come out, both <Name>Color/Normal/ORM.png with the conventions of
kestrel_materials.py:

- A tile (RubbleStone, LimeRender, ShingleRoof, SnowSettled) repeats in both directions.
- A trim sheet (TrimTimber, TrimJoinery, TrimLift, TrimSki) is a stack of horizontal bands, each
  repeating along U only, plus cells that are used once. One sheet dresses a whole kit of parts,
  so a chair or a tower is one material and one draw call. `TRIMS` is the layout: the generators
  map a face to `<Sheet>:<band>` (kestrel_art.Builder), this module paints the same rectangle.

The scans are downloaded once into a cache outside the repository and checked against the
SHA-256 pinned in SCANS; the repository holds only the built sets.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import urllib.request
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from kestrel_materials import fbm, import_settings, value_noise, voronoi, write_png

HERE = Path(__file__).resolve().parent
PINS = HERE / "scan_pins.json"  # "<asset>/<map>/<resolution>" -> {url, sha256}

SHEET = 1024  # pixels per side of a trim sheet
SHEET_METRES = 2.0  # metres along U that one sheet covers
PIXELS_PER_METRE = SHEET / SHEET_METRES


def cache_dir() -> Path:
    root = os.environ.get("KESTREL_SCAN_CACHE")
    path = Path(root) if root else Path.home() / ".cache" / "kestrel-scans"
    path.mkdir(parents=True, exist_ok=True)
    return path


# --- trim layout --------------------------------------------------------------------------------


@dataclass(frozen=True)
class Band:
    """Rows [y0, y1) of the sheet, in pixels from the top. `cell` = (x0, x1): used once, not tiled."""

    y0: int
    y1: int
    cell: tuple[int, int] | None = None

    @property
    def metres(self) -> float:
        return (self.y1 - self.y0) / PIXELS_PER_METRE


def _stack(*bands: tuple[str, int]) -> dict[str, Band]:
    out, y = {}, 0
    for name, height in bands:
        out[name] = Band(y, y + height)
        y += height
    if y > SHEET:
        raise ValueError(f"bands take {y} rows, the sheet has {SHEET}")
    return out


TRIMS: dict[str, dict[str, Band]] = {
    # Weathered larch and spruce, for every board, beam and rafter of a building or a platform.
    "TrimTimber": _stack(
        ("dark0", 128), ("dark1", 128), ("dark2", 128), ("grey0", 128), ("grey1", 128), ("brown0", 128), ("hewn", 160), ("end", 96)
    ),
    # Painted joinery, ironwork and the few pictures a facade carries.
    "TrimJoinery": {
        **_stack(("green0", 128), ("green1", 128), ("cream", 64), ("stain", 64), ("iron", 64), ("zinc", 64), ("red", 32), ("brass", 32), ("white", 64)),
        "glassLace": Band(640, 896, (0, 192)),
        "glassCheck": Band(640, 896, (192, 384)),
        "glassDark": Band(640, 896, (384, 576)),
        "prices": Band(640, 896, (576, 768)),
        "map": Band(640, 896, (768, 1024)),
        "signTickets": Band(896, 1024, (0, 640)),
        "signLift": Band(896, 1024, (640, 1024)),
    },
    # Everything on a lift that is not a building.
    "TrimLift": {
        **_stack(("green", 160), ("greenWorn", 128), ("cream", 96), ("grey", 96), ("zinc", 96), ("slat0", 64), ("slat1", 64), ("concrete", 128), ("steel", 32), ("rubber", 32)),
        "rope": Band(896, 928),
        "red": Band(928, 960),
        "plate": Band(960, 1024, (0, 128)),
        "danger": Band(960, 1024, (128, 256)),
        "white": Band(960, 1024, (256, 512)),
        "black": Band(960, 1024, (512, 768)),
        "brass": Band(960, 1024, (768, 1024)),
    },
    # The ski rack: 1950s skis, bindings, poles and the rack's timber.
    "TrimSki": _stack(
        ("hickory", 96), ("honey", 96), ("redLacquer", 96), ("blueLacquer", 96), ("blackLacquer", 96), ("base", 64), ("steel", 32),
        ("leather", 64), ("bamboo", 64), ("grip", 32), ("webbing", 32), ("timber0", 128), ("timber1", 128),
    ),
}


# --- surfaces in memory -------------------------------------------------------------------------


@dataclass
class Surface:
    """Colour (sRGB 0..1), the height gradient (rise per metre along +U and +V-up), AO, roughness, metalness."""

    color: np.ndarray
    slope: np.ndarray
    ao: np.ndarray
    rough: np.ndarray
    metal: np.ndarray

    @property
    def shape(self):
        return self.ao.shape

    def copy(self) -> "Surface":
        return Surface(*(a.copy() for a in (self.color, self.slope, self.ao, self.rough, self.metal)))

    def rows(self, y0, y1) -> "Surface":
        return Surface(self.color[y0:y1], self.slope[y0:y1], self.ao[y0:y1], self.rough[y0:y1], self.metal[y0:y1])

    def columns(self, x0, x1) -> "Surface":
        return Surface(self.color[:, x0:x1], self.slope[:, x0:x1], self.ao[:, x0:x1], self.rough[:, x0:x1], self.metal[:, x0:x1])

    def paste(self, other: "Surface", y: int, x: int = 0) -> None:
        h, w = other.shape
        for mine, theirs in ((self.color, other.color), (self.slope, other.slope), (self.ao, other.ao), (self.rough, other.rough), (self.metal, other.metal)):
            mine[y : y + h, x : x + w] = theirs

    def turned(self) -> "Surface":
        """A quarter turn anticlockwise: a vertical board's length runs along U."""
        slope = np.rot90(self.slope)
        return Surface(np.rot90(self.color), np.stack([-slope[..., 1], slope[..., 0]], -1), np.rot90(self.ao), np.rot90(self.rough), np.rot90(self.metal))

    def rolled(self, dx: int, dy: int = 0) -> "Surface":
        return Surface(*(np.roll(a, (dy, dx), (0, 1)) for a in (self.color, self.slope, self.ao, self.rough, self.metal)))

    def resized(self, height: int, width: int) -> "Surface":
        def one(a, linear=False):
            a = np.asarray(a, np.float32)
            if linear:
                a = np.clip(a, 0, 1) ** 2.2
            planes = a[..., None] if a.ndim == 2 else a
            out = np.stack([_resize(planes[..., k], height, width) for k in range(planes.shape[-1])], -1)
            out = out[..., 0] if a.ndim == 2 else out
            return np.clip(out, 0, 1) ** (1 / 2.2) if linear else out

        return Surface(one(self.color, True), one(self.slope), one(self.ao), one(self.rough), one(self.metal))


def _resize(plane: np.ndarray, height: int, width: int) -> np.ndarray:
    from PIL import Image

    return np.asarray(Image.fromarray(plane.astype(np.float32), "F").resize((width, height), Image.Resampling.BOX if height * 2 <= plane.shape[0] and plane.shape[0] % height == 0 and plane.shape[1] % width == 0 else Image.Resampling.LANCZOS))


def blank(height: int, width: int, color=(0.5, 0.5, 0.5), rough=0.6, metal=0.0) -> Surface:
    return Surface(
        np.broadcast_to(np.asarray(color, np.float32), (height, width, 3)).copy(),
        np.zeros((height, width, 2), np.float32),
        np.ones((height, width), np.float32),
        np.full((height, width), rough, np.float32),
        np.full((height, width), metal, np.float32),
    )


# --- the scans ----------------------------------------------------------------------------------


def _pins() -> dict:
    return json.loads(PINS.read_text(encoding="utf-8")) if PINS.is_file() else {}


def _request(url: str) -> bytes:
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "kestrel-art/1.0"}), timeout=300) as r:
        return r.read()


def scan_file(asset: str, kind: str, resolution: str = "2k", pin: bool = False) -> Path:
    """The cached file of one scan map; downloaded when missing, refused when its hash is not the pinned one."""
    key = f"{asset}/{kind}/{resolution}"
    pins = _pins()
    if key not in pins:
        if not pin:
            raise KeyError(f"{key} is not pinned in {PINS.name}; run build_scans.py --pin after checking its licence")
        entry = json.loads(_request(f"https://api.polyhaven.com/files/{asset}"))[kind][resolution]
        chosen = entry["png"] if kind == "nor_gl" else entry["jpg"]
        pins[key] = {"url": chosen["url"], "sha256": hashlib.sha256(_request(chosen["url"])).hexdigest()}
        PINS.write_text(json.dumps(dict(sorted(pins.items())), indent=1) + "\n", encoding="utf-8", newline="\n")
    want = pins[key]
    path = cache_dir() / Path(want["url"]).name
    if not path.is_file():
        path.write_bytes(_request(want["url"]))
    if hashlib.sha256(path.read_bytes()).hexdigest() != want["sha256"]:
        raise SystemExit(f"{path}: not the pinned scan {key}; delete it to download again")
    return path


_loaded: dict[str, Surface] = {}


def scan(asset: str, pin: bool = False) -> Surface:
    if asset not in _loaded:
        from PIL import Image

        def rgb(kind):
            return np.asarray(Image.open(scan_file(asset, kind, pin=pin)).convert("RGB"), np.float32) / 255.0

        normal = rgb("nor_gl") * 2 - 1
        nz = np.maximum(normal[..., 2], 0.15)
        slope = np.stack([-normal[..., 0] / nz, -normal[..., 1] / nz], -1)
        arm = rgb("arm")
        _loaded[asset] = Surface(rgb("Diffuse"), slope, arm[..., 0], arm[..., 1], arm[..., 2])
    return _loaded[asset].copy()


# --- grading ------------------------------------------------------------------------------------


def luma(color: np.ndarray) -> np.ndarray:
    return color @ np.array([0.2126, 0.7152, 0.0722], np.float32)


def blur(a: np.ndarray, radius: float) -> np.ndarray:
    from scipy.ndimage import gaussian_filter

    sigma = (radius, radius) if a.ndim == 2 else (radius, radius, 0)
    return gaussian_filter(a, sigma, mode="wrap")


def regrade(s: Surface, mean, contrast=1.0, saturation=1.0, flatten: float = 0.0) -> Surface:
    """Move the average colour to `mean` (sRGB), scaling the detail around it.

    `flatten` > 0 first removes brightness variation broader than that many pixels, so a large
    stain in the scan does not repeat visibly across a wall.
    """
    c = s.color
    if flatten > 0:
        broad = blur(luma(c), flatten)
        c = c * (broad.mean() / np.maximum(broad, 0.02))[..., None]
    grey = luma(c)[..., None]
    c = grey + (c - grey) * saturation
    average = c.reshape(-1, 3).mean(0)
    s.color = np.clip(np.asarray(mean, np.float32) * (1 + ((c / np.maximum(average, 1e-3)) - 1) * contrast), 0.01, 0.98).astype(np.float32)
    return s


def mix(a: Surface, b: Surface, t: np.ndarray) -> Surface:
    t = np.clip(t, 0, 1).astype(np.float32)
    k = t[..., None]
    return Surface(a.color * (1 - k) + b.color * k, a.slope * (1 - k) + b.slope * k, a.ao * (1 - t) + b.ao * t, a.rough * (1 - t) + b.rough * t, a.metal * (1 - t) + b.metal * t)


def gradient(height: np.ndarray, metres_per_pixel: float) -> np.ndarray:
    """The slope of a height field in metres; row 0 is the top, so +V is up."""
    dx = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) * 0.5 / metres_per_pixel
    dy = (np.roll(height, 1, 0) - np.roll(height, -1, 0)) * 0.5 / metres_per_pixel
    return np.stack([dx, dy], -1).astype(np.float32)


def noise(height: int, width: int, cells: int, rng, octaves=4) -> np.ndarray:
    """fbm noise that tiles across `width`; a strip of a square tile."""
    square = fbm(width, cells, rng, octaves=octaves).astype(np.float32)
    return square[:height] if height <= width else np.concatenate([square] * math.ceil(height / width))[:height]


def edge_worn(s: Surface, amount: float, pixels: int, rng, under=(0.40, 0.33, 0.26)) -> Surface:
    """Darken and wear a band's two long edges, where a board's arris catches hands and weather."""
    h, w = s.shape
    distance = np.minimum(np.arange(h), np.arange(h)[::-1])[:, None].astype(np.float32)
    t = np.clip(1 - distance / pixels, 0, 1) * (0.45 + 0.9 * noise(h, w, 24, rng))
    s.color = s.color * (1 - amount * 0.5 * t[..., None]) + np.asarray(under, np.float32) * (amount * 0.5 * t[..., None])
    s.ao = s.ao * (1 - 0.25 * amount * t)
    return s


# --- lettering ----------------------------------------------------------------------------------
# A plain 1950s signwriter's grotesque, drawn as strokes on a 4 x 6 grid: no font file, no licence.

GLYPHS = {
    "A": [[(0, 0), (2, 6), (4, 0)], [(0.75, 2), (3.25, 2)]],
    "B": [[(0, 0), (0, 6), (2.6, 6), (3.6, 5.3), (3.6, 3.9), (2.6, 3.2), (0, 3.2)], [(2.6, 3.2), (4, 2.4), (4, 0.8), (2.8, 0), (0, 0)]],
    "C": [[(4, 4.8), (3.1, 6), (1, 6), (0, 4.8), (0, 1.2), (1, 0), (3.1, 0), (4, 1.2)]],
    "D": [[(0, 0), (0, 6), (2.4, 6), (4, 4.6), (4, 1.4), (2.4, 0), (0, 0)]],
    "E": [[(3.8, 6), (0, 6), (0, 0), (3.8, 0)], [(0, 3.1), (3.1, 3.1)]],
    "F": [[(3.8, 6), (0, 6), (0, 0)], [(0, 3.1), (3.1, 3.1)]],
    "G": [[(4, 4.8), (3.1, 6), (1, 6), (0, 4.8), (0, 1.2), (1, 0), (3.1, 0), (4, 1.2), (4, 2.8), (2.4, 2.8)]],
    "H": [[(0, 0), (0, 6)], [(4, 0), (4, 6)], [(0, 3), (4, 3)]],
    "I": [[(0, 0), (0, 6)]],
    "K": [[(0, 0), (0, 6)], [(4, 6), (0, 2.2)], [(1.4, 3.5), (4, 0)]],
    "L": [[(0, 6), (0, 0), (3.6, 0)]],
    "N": [[(0, 0), (0, 6), (4, 0), (4, 6)]],
    "O": [[(1, 0), (0, 1.2), (0, 4.8), (1, 6), (3, 6), (4, 4.8), (4, 1.2), (3, 0), (1, 0)]],
    "P": [[(0, 0), (0, 6), (2.8, 6), (4, 5), (4, 3.6), (2.8, 2.7), (0, 2.7)]],
    "R": [[(0, 0), (0, 6), (2.8, 6), (4, 5), (4, 3.8), (2.8, 2.9), (0, 2.9)], [(2.2, 2.9), (4, 0)]],
    "S": [[(3.9, 4.9), (3, 6), (1, 6), (0, 5), (0, 4), (1, 3.2), (3, 2.8), (4, 2), (4, 1), (3, 0), (1, 0), (0.1, 1.1)]],
    "T": [[(0, 6), (4, 6)], [(2, 6), (2, 0)]],
    "U": [[(0, 6), (0, 1.2), (1, 0), (3, 0), (4, 1.2), (4, 6)]],
    "0": [[(1, 0), (0, 1.2), (0, 4.8), (1, 6), (3, 6), (4, 4.8), (4, 1.2), (3, 0), (1, 0)]],
    "1": [[(0.6, 4.6), (2.2, 6), (2.2, 0)]],
    "2": [[(0, 4.8), (1, 6), (3, 6), (4, 5), (4, 3.9), (0, 0), (4, 0)]],
    "3": [[(0, 5), (1, 6), (3, 6), (4, 5), (4, 4), (3, 3.2), (1.6, 3.2)], [(3, 3.2), (4, 2.2), (4, 1), (3, 0), (1, 0), (0, 1)]],
    "5": [[(3.8, 6), (0.4, 6), (0.2, 3.4), (2.8, 3.6), (4, 2.6), (4, 1.1), (3, 0), (1, 0), (0, 0.9)]],
    "7": [[(0, 6), (4, 6), (1.4, 0)]],
}


def lettering(text: str, height: int, width: int, cap: float, weight: float, y: float = 0.5, spacing=1.9) -> np.ndarray:
    """An anti-aliased mask of `text`, centred across `width`, cap height `cap` pixels, at `y` of the height."""
    from PIL import Image, ImageDraw

    k = 4
    unit = cap / 6
    widths = [0.0 if g == "I" else 4.0 for g in text]
    total = sum(0 if g != " " else -1.2 for g in text) + sum(widths) + spacing * (len(text) - 1)
    image = Image.new("L", (width * k, height * k), 0)
    draw = ImageDraw.Draw(image)
    x = width / 2 - total * unit / 2
    base = height * y + cap / 2
    r = weight / 2
    for glyph, advance in zip(text, widths):
        if glyph == " ":
            x += (4.0 - 1.2 + spacing) * unit
            continue
        for stroke in GLYPHS[glyph]:
            points = [((x + px * unit) * k, (base - py * unit) * k) for px, py in stroke]
            draw.line(points, fill=255, width=round(weight * k), joint="curve")
            for px, py in points:
                draw.ellipse((px - r * k, py - r * k, px + r * k, py + r * k), fill=255)
        x += (advance + spacing) * unit
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


# --- tiles --------------------------------------------------------------------------------------


def _boards(asset: str, edges: list[tuple[int, int]]) -> list[Surface]:
    """The boards of a planked scan between their joints, each turned so its length runs along U."""
    s = scan(asset)
    boards = [s.columns(a, b).turned() for a, b in edges]
    if asset == "wood_planks_grey":  # its cross-head screws are fifty years too young: grain from further along covers them
        x = np.arange(boards[0].shape[1], dtype=np.float32)[None, :]
        cover = np.clip((70 - np.abs(x - 307)) / 25, 0, 1)
        boards = [mix(b, b.rolled(-420), np.broadcast_to(cover, b.shape)) for b in boards]
    return boards


# Joint positions measured in the 2048-pixel scans (dark columns of the mean), 14 pixels clear of the joint.
WEATHERED = [(138, 330), (358, 559), (587, 792), (820, 1018), (1046, 1248), (1507, 1710), (1738, 1933)]
OLD = [(347, 628), (656, 920), (948, 1208), (1529, 1784)]
GREY = [(18, 394), (422, 803), (831, 1214), (1242, 1625)]


def rubble_stone(rng) -> Surface:
    s = scan("old_stone_wall")
    # Alpine gneiss: cooler and darker than the scan's sandstone, with grey lime mortar.
    regrade(s, (0.50, 0.485, 0.46), contrast=1.05, saturation=0.45, flatten=300)
    s.slope *= 1.15
    s.rough = np.clip(s.rough, 0.6, 1)
    return s.resized(1024, 1024)


def lime_render(rng) -> Surface:
    """Limewashed render; V spans one storey (3 m), so splash dirt sits at the foot and drips under the eaves."""
    size = 2048
    s = scan("white_plaster_02")
    regrade(s, (0.865, 0.845, 0.795), contrast=0.35, saturation=0.5, flatten=160)
    up = 1 - (np.arange(size, dtype=np.float32) / size)[:, None]  # 0 at the foot, 1 under the eaves
    broad = noise(size, size, 5, rng, 5)
    fine = noise(size, size, 40, rng, 4)
    splash = np.clip((0.17 + 0.16 * (broad - 0.5) - up) * 7, 0, 1) * (0.35 + 0.65 * fine)
    streaks = value_noise(size, 110, rng, stretch=(1, 26)).astype(np.float32) * value_noise(size, 28, rng, stretch=(1, 7)).astype(np.float32)
    drips = np.clip((streaks - 0.42) * 3.0, 0, 1) * np.clip((up - 0.45) * 2.0, 0, 1)
    k = (0.42 * splash)[..., None]
    s.color = s.color * (1 - k) + np.array([0.40, 0.36, 0.30], np.float32) * k
    s.color *= 1 - 0.09 * blur(drips, 2.0)[..., None]
    s.color *= (0.965 + 0.07 * broad)[..., None]
    # Hand-trowelled unevenness, broad enough to catch a low sun.
    s.slope = s.slope * 0.8 + gradient(0.010 * noise(size, size, 9, rng, 4), 3.0 / size)
    s.rough = np.clip(0.86 + 0.08 * fine, 0, 1)
    s.metal[:] = 0
    # The top and bottom rows meet nothing (a wall never shows more than one storey), but keep mips clean.
    return s.resized(1024, 1024)


def shingle_roof(rng) -> Surface:
    """Split larch shingles laid in courses: every shingle is its own piece of scanned grey board."""
    size, metres, rows = 2048, 2.4, 12
    boards = [regrade(b, tone, 1.1, 0.9) for b, tone in zip(
        _boards("wood_planks_grey", GREY) + _boards("old_planks_02", OLD),
        [(0.40, 0.385, 0.365), (0.37, 0.355, 0.335), (0.42, 0.405, 0.38), (0.385, 0.365, 0.34), (0.375, 0.34, 0.305), (0.355, 0.325, 0.29), (0.39, 0.355, 0.32), (0.36, 0.33, 0.30)])]
    out = blank(size, size)
    height = np.zeros((size, size), np.float32)
    course = size / rows
    pixel = metres / size
    for r in range(rows):
        y0, y1 = round(r * course), round((r + 1) * course)
        x = int(rng.integers(0, 90))
        start = x
        while x < start + size:
            width = int(rng.uniform(0.075, 0.165) / pixel)
            if start + size - (x + width) < 0.07 / pixel:
                width = start + size - x
            tall = y1 - y0
            butt = int(rng.integers(0, 22))  # this shingle's butt ends a little short of the course line
            b = boards[int(rng.integers(len(boards)))]
            # The grain runs down the slope: take a patch along the board's length and turn it upright.
            bh, bw = b.shape
            across = int(rng.integers(0, max(1, bh - width))) if bh > width else 0
            along = int(rng.integers(0, bw))
            patch = b.rolled(-along).columns(0, tall).rows(across, min(bh, across + width)).turned().resized(tall, width)
            tone = 1 + rng.normal(0, 0.085)
            v = np.linspace(0, 1, tall, dtype=np.float32)[:, None]  # 0 under the course above, 1 at the butt
            u = np.linspace(0, 1, width, dtype=np.float32)[None, :]
            gap = np.clip(np.minimum(u, 1 - u) * width / 5.0, 0, 1)
            drop = np.clip((tall - butt - np.arange(tall, dtype=np.float32))[:, None] / 5.0, 0, 1)
            solid = gap * drop
            # Shadow and moss-dark damp just under the course above; the butt bleaches.
            shade = np.clip(0.42 + v * 3.4, 0, 1) * (0.93 + 0.12 * v)
            patch.color = np.clip(patch.color * tone * (shade * (0.22 + 0.78 * solid))[..., None], 0.01, 1)
            patch.ao = patch.ao * np.clip(0.45 + v * 3.0, 0, 1) * (0.35 + 0.65 * solid)
            cup = rng.normal(0, 0.0035)
            lift = 0.016 * v * solid + cup * (4 * (u - 0.5) ** 2) * solid + float(rng.uniform(0, 0.004)) * solid
            columns = np.arange(x, x + width) % size
            for name in ("color", "slope", "ao", "rough", "metal"):
                getattr(out, name)[y0:y1, columns] = getattr(patch, name)
            height[y0:y1, columns] = lift
            x += width
    out.slope = out.slope * 0.8 + np.clip(gradient(blur(height, 1.0), pixel), -2.2, 2.2)
    out.rough = np.clip(out.rough + 0.08, 0.62, 1)
    out.metal[:] = 0
    # Broad weathering over whole areas of roof, so the tile does not read as confetti.
    broad = noise(size, size, 3, rng, 4)
    out.color = np.clip(out.color * (0.86 + 0.28 * broad)[..., None], 0, 1)
    return out.resized(1024, 1024)


def snow_settled(rng) -> Surface:
    s = scan("snow_02")
    # Grass stalks pierce the scanned snow; their dents would repeat across every roof. Fill them in.
    tone = luma(s.color)
    stalks = np.clip(blur((tone < blur(tone, 60) - 0.05).astype(np.float32), 26) * 14, 0, 1)
    settled = gradient(0.012 * noise(2048, 2048, 14, rng, 5) + 0.030 * noise(2048, 2048, 4, rng, 3), 2.0 / 2048)
    s.slope = s.slope * (1 - stalks[..., None]) + settled
    fine = np.clip(tone / np.maximum(blur(tone, 60), 0.05), 0.9, 1.08) * (1 - stalks) + stalks
    s.color = np.clip(np.array([0.925, 0.938, 0.955], np.float32) * (1 + (fine - 1) * 0.35)[..., None], 0, 0.97).astype(np.float32)
    s.slope = np.clip(s.slope, -0.7, 0.7) * 0.7
    s.ao = np.clip(s.ao, 0.85, 1)
    s.rough = np.clip(0.60 + 0.12 * noise(2048, 2048, 60, rng, 3), 0, 1)
    s.metal[:] = 0
    return s.resized(512, 512)


# --- trim sheets --------------------------------------------------------------------------------


class Sheet:
    def __init__(self, name: str, rng):
        self.name, self.layout, self.rng = name, TRIMS[name], rng
        self.surface = blank(SHEET, SHEET)

    def put(self, band: str, s: Surface) -> None:
        b = self.layout[band]
        x0, x1 = b.cell or (0, SHEET)
        self.surface.paste(s.resized(b.y1 - b.y0, x1 - x0), b.y0, x0)

    def size(self, band: str) -> tuple[int, int]:
        """The band's working size: twice its final size."""
        b = self.layout[band]
        x0, x1 = b.cell or (0, SHEET)
        return (b.y1 - b.y0) * 2, (x1 - x0) * 2


def fit(s: Surface, height: int, width: int, offset: int = 0) -> Surface:
    """A strip of a tiling scan at its own scale: `height` rows from `offset`, the full tile along U."""
    h, w = s.shape
    rows = (np.arange(height) + offset) % h
    strip = Surface(s.color[rows], s.slope[rows], s.ao[rows], s.rough[rows], s.metal[rows])
    return strip if w == width else strip.resized(height, width)


def enamel(rng, height, width, color, offset, wear: float, rust=(0.30, 0.15, 0.08)) -> Surface:
    """Brushed or sprayed enamel on steel, from the green_metal_rust scan's own dents, runs and rust."""
    s = fit(scan("green_metal_rust"), height, width, offset)
    c = s.color
    paint = 1 - np.clip((c[..., 0] - c[..., 1] + 0.015) / 0.05, 0, 1)  # the scan's rust is redder than its paint
    detail = luma(c) / np.maximum(blur(luma(c), 60), 0.05)
    painted = np.asarray(color, np.float32) * np.clip(1 + (detail - 1) * 0.8, 0.75, 1.2)[..., None]
    grime = noise(height, width, 7, rng, 5)
    painted = painted * (0.88 + 0.22 * grime)[..., None]
    ragged = noise(height, width, 60, rng, 5) + 0.45 * noise(height, width, 11, rng, 3)
    chip = np.clip((ragged - np.quantile(ragged, 1 - 0.12 * wear)) * 22, 0, 1)  # wear 0.1: 1.2 % of the paint is gone
    bare = np.maximum(1 - paint, chip)
    halo = np.clip(blur(bare, 5) * 1.6, 0, 1) * (1 - bare)
    rusty = np.asarray(rust, np.float32) * (0.7 + 0.7 * noise(height, width, 60, rng, 3))[..., None]
    s.color = painted * (1 - bare[..., None]) + rusty * bare[..., None]
    s.color = s.color * (1 - 0.25 * halo[..., None]) + np.asarray(rust, np.float32) * (0.25 * halo[..., None])
    s.slope = s.slope * 0.7 + gradient(-0.0006 * blur(chip, 0.8), 1 / (PIXELS_PER_METRE * 2))
    s.rough = np.clip(0.36 + 0.16 * grime + 0.42 * bare, 0.2, 1)
    s.metal = np.zeros_like(s.rough)
    s.ao = np.clip(s.ao, 0.8, 1)
    return s


def bare_metal(rng, height, width, color, rough, spread=0.10, along=True, tarnish=0.0, dark=(0.18, 0.15, 0.12)) -> Surface:
    s = blank(height, width, color, rough, 1.0)
    brushed = value_noise(width, 420, rng, stretch=(60, 1) if along else (1, 60))[:height].astype(np.float32)
    cloud = noise(height, width, 10, rng, 5)
    s.color = np.clip(s.color * (1 + spread * (brushed - 0.5) + 2 * spread * (cloud - 0.5))[..., None], 0, 1)
    t = np.clip((noise(height, width, 14, rng, 5) - (0.75 - tarnish * 0.45)) * 5, 0, 1)
    s.color = s.color * (1 - t[..., None]) + np.asarray(dark, np.float32) * t[..., None]
    s.rough = np.clip(rough + 0.18 * (cloud - 0.5) + 0.35 * t, 0.12, 1)
    s.metal = 1 - 0.85 * t
    s.slope = gradient(0.00012 * brushed + 0.0004 * cloud, 1 / (PIXELS_PER_METRE * 2))
    return s


def galvanised(rng, height, width) -> Surface:
    s = bare_metal(rng, height, width, (0.60, 0.615, 0.62), 0.46, 0.10, tarnish=0.25, dark=(0.66, 0.66, 0.63))
    ident = voronoi(width, 64, rng)[2][:height]
    spangle = (ident * 0.6180339887 % 1.0).astype(np.float32)
    s.color = np.clip(s.color * (0.92 + 0.16 * spangle)[..., None], 0, 1)
    s.rough = np.clip(s.rough + 0.12 * (spangle - 0.5), 0.2, 1)
    s.metal = np.clip(s.metal, 0.35, 1)
    return s


def twisted(rng, height, width, strands: float, color, rough, metal, depth, lay=1.0) -> Surface:
    """Rope or webbing: `strands` ridges cross the band diagonally for every band height travelled."""
    s = blank(height, width, color, rough, metal)
    y = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / height
    count = max(1, round(width / height * strands))
    phase = (x * (count / (width / height)) + y * lay * strands) % 1.0
    ridge = np.sqrt(np.clip(1 - (2 * phase - 1) ** 2, 0, 1))
    s.color = np.clip(s.color * (0.35 + 0.75 * ridge + 0.15 * noise(height, width, 60, rng, 3))[..., None], 0, 1)
    s.ao = 0.4 + 0.6 * ridge
    s.slope = np.clip(gradient(depth * ridge, 1 / (PIXELS_PER_METRE * 2)), -1.5, 1.5)
    return s


def timber(piece: Surface, rng, height, width, tone, contrast=1.05, saturation=0.9, worn=0.55, crop=None) -> Surface:
    h, _ = piece.shape
    if crop and crop < h:
        o = int(rng.integers(0, h - crop))
        piece = piece.rows(o, o + crop)
    s = regrade(piece.resized(height, width), tone, contrast, saturation, flatten=0)
    s.metal[:] = 0
    s.rough = np.clip(s.rough, 0.55, 1)
    return edge_worn(s, worn, 14, rng)


def end_grain(rng, height, width) -> Surface:
    """Sawn ends: growth rings about a heart below the band, checked by drying."""
    s = blank(height, width, (0.40, 0.33, 0.25), 0.85)
    y = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / height
    cell = 1.0  # one end every band height
    dx = (x % cell) - 0.5
    dy = y - 0.62
    a = np.arctan2(dy, dx)
    r = np.hypot(dx * 1.05, dy) * (1 + 0.05 * np.sin(3 * a + 1.3))
    rings = 0.5 + 0.5 * np.sin(r * 95)
    checks = np.clip(1 - np.abs(np.sin(a * 2.5 + 0.8)) * (6 + 60 * r), 0, 1)
    s.color = np.clip(s.color * (0.80 + 0.28 * rings - 0.6 * checks + 0.25 * (noise(height, width, 30, rng) - 0.5))[..., None], 0, 1)
    s.slope = gradient(0.0012 * rings - 0.004 * checks, 1 / (PIXELS_PER_METRE * 2))
    s.ao = 1 - 0.6 * checks
    return s


def trim_timber(rng) -> Surface:
    sheet = Sheet("TrimTimber", rng)
    dark, old, grey = _boards("weathered_planks", WEATHERED), _boards("old_planks_02", OLD), _boards("wood_planks_grey", GREY)
    # South walls burn nearly black-brown, north and weather sides go silver.
    for band, piece, tone in (("dark0", dark[0], (0.375, 0.268, 0.188)), ("dark1", dark[4], (0.325, 0.232, 0.166)), ("dark2", dark[2], (0.415, 0.300, 0.208)),
                              ("grey0", grey[1], (0.445, 0.415, 0.375)), ("grey1", grey[2], (0.40, 0.37, 0.335)), ("brown0", old[1], (0.42, 0.315, 0.225))):
        sheet.put(band, timber(piece, rng, *sheet.size(band), tone))
    rough = scan("rough_wood").turned()  # a hewn beam's checks, at twice the scan's 0.5 m
    h, w = sheet.size("hewn")
    wide = Surface(*(np.concatenate([a, a], 1) for a in (rough.color, rough.slope, rough.ao, rough.rough, rough.metal)))
    sheet.put("hewn", timber(wide.rows(200, 200 + 1000), rng, h, w, (0.345, 0.268, 0.200), 1.0, 0.85))
    sheet.put("end", end_grain(rng, *sheet.size("end")))
    return sheet.surface


def painted_wood(rng, height, width, offset, color, keep: float) -> Surface:
    """The green_rough_planks scan's flaking paint in another colour; `keep` hides part of the flaking."""
    s = scan("green_rough_planks").rows(offset, offset + 330).resized(height, width)
    c = s.color
    flake = np.clip((luma(c) - 0.52) * 7, 0, 1) * np.clip((noise(height, width, 8, rng, 4) - keep) * 6, 0, 1)
    detail = np.clip(luma(c) / np.maximum(blur(luma(c), 40), 0.05), 0.75, 1.12)
    paint = np.asarray(color, np.float32) * detail[..., None] * (0.90 + 0.2 * noise(height, width, 6, rng, 4))[..., None]
    wood = np.array([0.46, 0.41, 0.345], np.float32) * (0.8 + 0.4 * noise(height, width, 50, rng, 3))[..., None]
    s.color = np.clip(paint * (1 - flake[..., None]) + wood * flake[..., None], 0, 1)
    s.slope *= 0.8
    s.rough = np.clip(0.50 + 0.12 * noise(height, width, 20, rng) + 0.35 * flake, 0, 1)
    s.metal[:] = 0
    return edge_worn(s, 0.35, 10, rng)


def pane(rng, height, width, curtain: str) -> Surface:
    """What a small casement pane shows by day: a dark room, and a curtain hung just behind the glass."""
    y = np.linspace(0, 1, height, dtype=np.float32)[:, None]
    x = np.linspace(0, 1, width, dtype=np.float32)[None, :]
    room = 0.035 + 0.05 * (1 - y) * (0.6 + 0.4 * np.sin(x * 3.0))
    s = blank(height, width, (1, 1, 1), 0.10, 0.0)
    s.color = np.stack([room * 1.15, room, room * 0.85], -1).astype(np.float32)
    if curtain != "dark":
        folds = 0.5 + 0.5 * np.sin(x * math.tau * 5.5 + 1.2 * np.sin(x * 9 + y * 2.0))
        cloth = np.zeros((height, width), np.float32)
        if curtain == "lace":  # a lace half curtain on a brass rod
            hem = 0.93 + 0.02 * np.sin(x * math.tau * 14)
            cloth = ((y > 0.48) & (y < hem)).astype(np.float32)
            grid = voronoi(width, 26, rng)[0][: min(height, width)]
            holes = np.concatenate([grid] * math.ceil(height / grid.shape[0]))[:height]
            opacity = cloth * np.clip(0.80 - 0.5 * np.clip(holes - 0.5, 0, 1) * 2, 0, 1)
            shade = np.array([0.80, 0.77, 0.69], np.float32) * (0.50 + 0.50 * folds)[..., None]
        else:  # two red check curtains tied back
            edge = 0.10 + 0.30 * np.abs(y - 0.62) ** 1.2
            cloth = ((x < edge) | (x > 1 - edge)).astype(np.float32)
            check = ((np.sin(x * math.tau * 22) > 0).astype(np.float32) + (np.sin(y * math.tau * 28) > 0)) * 0.5
            shade = (np.array([0.78, 0.74, 0.66], np.float32) * (1 - check[..., None]) + np.array([0.52, 0.10, 0.08], np.float32) * check[..., None]) * (0.45 + 0.55 * folds)[..., None]
            opacity = cloth * 0.95
        s.color = s.color * (1 - opacity[..., None]) + shade * opacity[..., None] * 0.72
    # Old drawn glass is not flat, and collects dirt in the corners.
    s.slope = gradient(0.0022 * noise(height, width, 3, rng, 2), 1 / (PIXELS_PER_METRE * 2))
    corner = np.clip(1.25 - 6 * np.minimum(np.minimum(x, 1 - x), np.minimum(y, 1 - y)), 0, 1) ** 2
    dirt = corner * (0.3 + 0.7 * noise(height, width, 12, rng))
    s.color = np.clip(s.color + 0.10 * dirt[..., None], 0, 1)
    s.rough = np.clip(0.07 + 0.45 * dirt, 0, 1)
    return s


def picture(base: Surface, layers) -> Surface:
    """Paint flat colours through masks onto `base`."""
    for mask, color in layers:
        base.color = base.color * (1 - mask[..., None]) + np.asarray(color, np.float32) * mask[..., None]
    return base


def frame_mask(height, width, inset: float, line: float) -> np.ndarray:
    y = np.minimum(np.arange(height), np.arange(height)[::-1])[:, None].astype(np.float32)
    x = np.minimum(np.arange(width), np.arange(width)[::-1])[None, :].astype(np.float32)
    d = np.minimum(x, y)
    return ((d >= inset) & (d < inset + line)).astype(np.float32)


def aged(s: Surface, rng, amount=0.5) -> Surface:
    h, w = s.shape
    t = np.clip((noise(h, w, 7, rng, 5) - 0.45) * 2.2, 0, 1) * amount
    s.color = np.clip(s.color * (1 - 0.35 * t[..., None]) * (0.94 + 0.1 * noise(h, w, 40, rng, 3))[..., None], 0, 1)
    return s


def trim_joinery(rng) -> Surface:
    sheet = Sheet("TrimJoinery", rng)
    sheet.put("green0", painted_wood(rng, *sheet.size("green0"), 340, (0.155, 0.285, 0.205), 0.52))
    sheet.put("green1", painted_wood(rng, *sheet.size("green1"), 1130, (0.14, 0.265, 0.19), 0.44))
    sheet.put("cream", painted_wood(rng, *sheet.size("cream"), 720, (0.80, 0.765, 0.67), 0.70))
    sheet.put("white", painted_wood(rng, *sheet.size("white"), 720, (0.84, 0.83, 0.79), 0.74))
    sheet.put("stain", timber(_boards("weathered_planks", WEATHERED)[1], rng, *sheet.size("stain"), (0.275, 0.175, 0.115), 0.8, 1.0, 0.3))
    sheet.put("iron", bare_metal(rng, *sheet.size("iron"), (0.115, 0.11, 0.105), 0.58, 0.25, tarnish=0.35, dark=(0.17, 0.10, 0.065)))
    sheet.put("zinc", galvanised(rng, *sheet.size("zinc")))
    sheet.put("red", enamel(rng, *sheet.size("red"), (0.56, 0.085, 0.06), 900, 0.12))
    sheet.put("brass", bare_metal(rng, *sheet.size("brass"), (0.72, 0.55, 0.27), 0.34, 0.12, tarnish=0.35, dark=(0.25, 0.18, 0.09)))
    for band, kind in (("glassLace", "lace"), ("glassCheck", "check"), ("glassDark", "dark")):
        sheet.put(band, pane(rng, *sheet.size(band), kind))
    # The boards: dark letters on cream, cream on green for the lift.
    h, w = sheet.size("signTickets")
    board = painted_wood(rng, h, w, 720, (0.82, 0.77, 0.63), 0.60)
    picture(board, [(frame_mask(h, w, 14, 7), (0.13, 0.22, 0.16)), (lettering("KASSA", h, w, 130, 25), (0.11, 0.15, 0.12))])
    sheet.put("signTickets", aged(board, rng))
    h, w = sheet.size("signLift")
    board = painted_wood(rng, h, w, 1130, (0.145, 0.27, 0.195), 0.55)
    picture(board, [(frame_mask(h, w, 12, 6), (0.84, 0.79, 0.66)), (lettering("SESSELLIFT", h, w, 78, 14), (0.86, 0.81, 0.68))])
    sheet.put("signLift", aged(board, rng))
    # The price board: slate with chalk-white rows; no real prices, because money is a tunable.
    h, w = sheet.size("prices")
    slate = aged(blank(h, w, (0.13, 0.145, 0.14), 0.75), rng, 0.6)
    rows = np.zeros((h, w), np.float32)
    for k in range(7):
        y = 130 + k * 52
        length = [150, 118, 170, 96, 140, 124, 158][k]
        rows[y : y + 7, 36 : 36 + length] = 0.75
        rows[y - 9 : y + 13, w - 96 : w - 82] = 0.7
        rows[y - 9 : y + 13, w - 70 : w - 56] = 0.7
    chalk = rows * np.clip(noise(h, w, 80, rng, 3) * 1.7, 0, 1)
    picture(slate, [(lettering("PREISE", h, w, 46, 8, y=0.12), (0.82, 0.80, 0.74)), (blur(chalk, 0.8), (0.80, 0.79, 0.74)), (frame_mask(h, w, 0, 14), (0.24, 0.16, 0.11))])
    sheet.put("prices", slate)
    # The panorama of the runs: a painted mountain with red lift lines and blue runs.
    h, w = sheet.size("map")
    x = np.linspace(0, 1, w, dtype=np.float32)[None, :]
    y = np.linspace(0, 1, h, dtype=np.float32)[:, None]
    sky = np.array([0.52, 0.66, 0.74], np.float32) * (1 - 0.0 * y)[..., None] + np.array([0.26, 0.20, 0.12], np.float32) * (0.75 * y)[..., None]
    poster = blank(h, w, (1, 1, 1), 0.55)
    poster.color = np.broadcast_to(sky, (h, w, 3)).astype(np.float32).copy()
    ridge = 0.30 - 0.16 * np.exp(-(((x - 0.42) / 0.16) ** 2)) - 0.10 * np.exp(-(((x - 0.76) / 0.11) ** 2)) + 0.035 * value_noise(w, 22, rng)[:1].astype(np.float32)
    snowfield = np.clip((y - ridge) * 60, 0, 1)
    relief = 0.80 + 0.22 * noise(h, w, 9, rng, 5) - 0.10 * np.clip((x - 0.42) * 2, -1, 1)
    wood = np.clip((y - 0.62 + 0.16 * (noise(h, w, 12, rng, 4) - 0.5)) * 14, 0, 1)
    picture(poster, [(snowfield, (0.90, 0.92, 0.93))])
    poster.color = poster.color * np.where(snowfield > 0.5, relief, 1)[..., None]
    picture(poster, [(wood * snowfield * 0.85, (0.20, 0.30, 0.22))])

    from PIL import Image, ImageDraw

    lines = Image.new("RGBA", (w * 2, h * 2), (0, 0, 0, 0))
    draw = ImageDraw.Draw(lines)
    for color, width, points in (((30, 70, 150, 255), 9, [(0.42, 0.24), (0.36, 0.42), (0.44, 0.56), (0.33, 0.72), (0.40, 0.90)]),
                                 ((170, 35, 30, 255), 8, [(0.44, 0.24), (0.56, 0.40), (0.50, 0.58), (0.60, 0.74), (0.47, 0.90)]),
                                 ((30, 70, 150, 255), 8, [(0.76, 0.28), (0.70, 0.46), (0.76, 0.62), (0.62, 0.78), (0.50, 0.90)]),
                                 ((25, 25, 25, 255), 5, [(0.43, 0.90), (0.43, 0.23)]), ((25, 25, 25, 255), 5, [(0.55, 0.88), (0.76, 0.27)])):
        draw.line([(px * w * 2, py * h * 2) for px, py in points], fill=color, width=width, joint="curve")
    overlay = np.asarray(lines.resize((w, h), Image.Resampling.BOX), np.float32) / 255.0
    poster.color = poster.color * (1 - overlay[..., 3:]) + overlay[..., :3]
    picture(poster, [(frame_mask(h, w, 0, 12), (0.24, 0.16, 0.11))])
    sheet.put("map", aged(poster, rng, 0.6))
    return sheet.surface


def trim_lift(rng) -> Surface:
    sheet = Sheet("TrimLift", rng)
    green = (0.225, 0.365, 0.262)  # the dark enamel green of Austrian lift steelwork
    sheet.put("green", enamel(rng, *sheet.size("green"), green, 700, 0.10))
    sheet.put("greenWorn", enamel(rng, *sheet.size("greenWorn"), (0.245, 0.375, 0.280), 80, 0.24))
    sheet.put("cream", enamel(rng, *sheet.size("cream"), (0.76, 0.71, 0.58), 1150, 0.17))
    sheet.put("grey", enamel(rng, *sheet.size("grey"), (0.40, 0.415, 0.42), 1500, 0.20))
    sheet.put("red", enamel(rng, *sheet.size("red"), (0.58, 0.075, 0.05), 1300, 0.14))
    sheet.put("zinc", galvanised(rng, *sheet.size("zinc")))
    old = _boards("old_planks_02", OLD)
    sheet.put("slat0", timber(old[2], rng, *sheet.size("slat0"), (0.53, 0.385, 0.25), 0.95, 1.0, 0.5, crop=140))
    sheet.put("slat1", timber(old[0], rng, *sheet.size("slat1"), (0.48, 0.35, 0.235), 0.95, 1.0, 0.5, crop=140))
    h, w = sheet.size("concrete")
    slab = fit(scan("concrete_wall_008"), h, w, 200)
    regrade(slab, (0.50, 0.485, 0.45), 1.15, 0.6, flatten=200)
    slab.color *= (0.82 + 0.32 * noise(h, w, 8, rng, 5))[..., None]
    slab.metal[:] = 0
    sheet.put("concrete", slab)
    sheet.put("steel", bare_metal(rng, *sheet.size("steel"), (0.56, 0.55, 0.53), 0.30, 0.18, tarnish=0.15))
    tyre = blank(*sheet.size("rubber"), (0.075, 0.072, 0.07), 0.82)
    tyre.color *= (0.7 + 0.7 * noise(*tyre.shape, 20, rng, 4))[..., None]
    sheet.put("rubber", tyre)
    sheet.put("rope", twisted(rng, *sheet.size("rope"), 3.0, (0.30, 0.285, 0.26), 0.45, 0.85, 0.0022))
    h, w = sheet.size("plate")
    number = enamel(rng, h, w, (0.86, 0.84, 0.78), 300, 0.10)
    sheet.put("plate", picture(number, [(frame_mask(h, w, 6, 5), (0.08, 0.08, 0.08)), (lettering("7", h, w, 70, 14), (0.08, 0.08, 0.08))]))
    h, w = sheet.size("danger")
    warning = enamel(rng, h, w, (0.80, 0.62, 0.12), 500, 0.12)
    flash = np.zeros((h, w), np.float32)
    from PIL import Image, ImageDraw

    bolt = Image.new("L", (w, h), 0)
    ImageDraw.Draw(bolt).polygon([(w * 0.56, h * 0.12), (w * 0.36, h * 0.56), (w * 0.50, h * 0.54), (w * 0.42, h * 0.90), (w * 0.66, h * 0.42), (w * 0.52, h * 0.45), (w * 0.62, h * 0.12)], fill=255)
    flash = np.asarray(bolt, np.float32) / 255
    sheet.put("danger", picture(warning, [(frame_mask(h, w, 5, 6), (0.07, 0.07, 0.07)), (flash, (0.55, 0.05, 0.04))]))
    sheet.put("white", enamel(rng, *sheet.size("white"), (0.84, 0.835, 0.80), 900, 0.10))
    sheet.put("black", enamel(rng, *sheet.size("black"), (0.075, 0.075, 0.078), 1700, 0.12))
    sheet.put("brass", bare_metal(rng, *sheet.size("brass"), (0.70, 0.54, 0.28), 0.36, 0.12, tarnish=0.4, dark=(0.24, 0.17, 0.09)))
    return sheet.surface


def lacquer(rng, height, width, tone, offset, scratches: float, opaque: float) -> Surface:
    """A ski's top: straight-grained hickory under varnish, or under coloured lacquer (`opaque` 1)."""
    grain = scan("fine_grained_wood").turned()
    s = fit(grain, height, width, offset)
    regrade(s, tone, 1.0 - 0.75 * opaque, 1.0, flatten=120)
    streak = value_noise(width, 300, rng, stretch=(46, 1))[:height].astype(np.float32)
    s.color = np.clip(s.color * (1 + (0.42 * (streak - 0.5)) * (1 - 0.85 * opaque))[..., None], 0, 1)
    fine = value_noise(width, 1000, rng, stretch=(110, 1))[:height].astype(np.float32)
    scratch = np.clip((fine - (1.0 - scratches)) * 12, 0, 1) * np.clip(noise(height, width, 6, rng, 4) * 2.2 - 0.6, 0, 1)
    y = np.minimum(np.arange(height), np.arange(height)[::-1])[:, None].astype(np.float32)
    worn = np.clip((1.1 - y / 12.0) + (noise(height, width, 30, rng, 4) - 0.5) * 2.4 - 0.4, 0, 1)
    bare = np.clip(np.maximum(scratch * 0.8, worn), 0, 1)
    s.color = s.color * (1 - bare[..., None]) + np.array([0.50, 0.385, 0.26], np.float32) * (0.7 + 0.5 * streak)[..., None] * bare[..., None]
    s.rough = np.clip(0.22 + 0.10 * noise(height, width, 14, rng, 4) + 0.5 * bare, 0.12, 1)
    s.metal[:] = 0
    s.slope = s.slope * 0.25 + gradient(-0.00025 * bare, 1 / (PIXELS_PER_METRE * 2))
    s.ao[:] = 1
    return s


def bamboo(rng, height, width) -> Surface:
    s = blank(height, width, (0.66, 0.50, 0.27), 0.38)
    streak = value_noise(width, 260, rng, stretch=(40, 1))[:height].astype(np.float32)
    s.color = np.clip(s.color * (0.80 + 0.4 * streak)[..., None] * (0.85 + 0.3 * noise(height, width, 9, rng))[..., None], 0, 1)
    x = np.arange(width, dtype=np.float32)[None, :] / width
    ring = np.exp(-((((x * 9) % 1.0) - 0.5) / 0.022) ** 2)  # a node every 22 cm
    s.color = s.color * (1 - 0.45 * ring[..., None])
    s.slope = gradient(0.0018 * np.broadcast_to(ring, (height, width)), 1 / (PIXELS_PER_METRE * 2))
    return s


def trim_ski(rng) -> Surface:
    sheet = Sheet("TrimSki", rng)
    for band, tone, offset, scratches, opaque in (("hickory", (0.43, 0.255, 0.125), 100, 0.30, 0.0), ("honey", (0.63, 0.43, 0.22), 520, 0.26, 0.0),
                                                  ("redLacquer", (0.50, 0.07, 0.055), 800, 0.24, 1.0), ("blueLacquer", (0.09, 0.17, 0.33), 1100, 0.24, 1.0),
                                                  ("blackLacquer", (0.065, 0.06, 0.06), 1400, 0.28, 1.0), ("base", (0.36, 0.24, 0.14), 1700, 0.42, 0.2)):
        sheet.put(band, lacquer(rng, *sheet.size(band), tone, offset, scratches, opaque))
    sheet.put("steel", bare_metal(rng, *sheet.size("steel"), (0.60, 0.59, 0.57), 0.34, 0.16, tarnish=0.35, dark=(0.28, 0.17, 0.10)))
    for band, tone in (("leather", (0.30, 0.165, 0.085)), ("grip", (0.16, 0.10, 0.065))):
        h, w = sheet.size(band)
        hide = scan("brown_leather")
        hide = Surface(*(np.concatenate([a] * 2, 1) for a in (hide.color, hide.slope, hide.ao, hide.rough, hide.metal)))
        piece = regrade(hide.rows(300, 300 + h * 2).resized(h, w), tone, 1.2, 1.0, flatten=100)
        piece.color = np.clip(piece.color * (0.75 + 0.5 * noise(h, w, 12, rng, 5))[..., None], 0, 1)
        piece.rough = np.clip(piece.rough, 0.45, 0.9)
        piece.metal[:] = 0
        sheet.put(band, edge_worn(piece, 0.4, 8, rng, (0.12, 0.07, 0.04)))
    sheet.put("bamboo", bamboo(rng, *sheet.size("bamboo")))
    sheet.put("webbing", twisted(rng, *sheet.size("webbing"), 6.0, (0.52, 0.47, 0.36), 0.9, 0.0, 0.0012, lay=0.0))
    old, grey = _boards("old_planks_02", OLD), _boards("wood_planks_grey", GREY)
    sheet.put("timber0", timber(old[1], rng, *sheet.size("timber0"), (0.40, 0.325, 0.25)))
    sheet.put("timber1", timber(grey[2], rng, *sheet.size("timber1"), (0.41, 0.37, 0.32)))
    return sheet.surface


# Name -> (builder, seed). The seed is part of the asset: changing it changes the look.
SETS = {
    "RubbleStone": (rubble_stone, 11),
    "LimeRender": (lime_render, 12),
    "ShingleRoof": (shingle_roof, 13),
    "SnowSettled": (snow_settled, 14),
    "TrimTimber": (trim_timber, 21),
    "TrimJoinery": (trim_joinery, 22),
    "TrimLift": (trim_lift, 23),
    "TrimSki": (trim_ski, 24),
}


def bake(name: str, stage: Path) -> list[str]:
    """Write one set's three maps and their import settings into `stage`; returns the file names."""
    build, seed = SETS[name]
    s = build(np.random.default_rng(seed))
    n = np.stack([-s.slope[..., 0], -s.slope[..., 1], np.ones(s.shape, np.float32)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    maps = {"Color": s.color, "Normal": n * 0.5 + 0.5, "ORM": np.stack([s.ao, s.rough, s.metal], -1)}
    names = []
    for kind, pixels in maps.items():
        file = f"{name}{kind}.png"
        write_png(stage / file, pixels)
        (stage / (file + ".oloimport")).write_text(import_settings(kind), encoding="utf-8", newline="\n")
        names += [file, file + ".oloimport"]
    return names
