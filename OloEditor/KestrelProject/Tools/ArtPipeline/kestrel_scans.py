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

# The layout of a trim sheet is counted in units that no map size changes: the generators' texture coordinates depend on it.
SHEET = 1024  # layout units per side of a trim sheet
SHEET_METRES = 2.0  # metres along U that one sheet covers
PIXELS_PER_METRE = SHEET / SHEET_METRES  # layout units per metre
# How many map pixels one layout unit gets. At 2 a sheet's colour and normal maps are 2048 pixels, 1,024 per metre: at arm's
# length a 1080p picture shows about that many. The ORM map has half of it; its channels change slowly over a surface.
MAP_SCALE = 2
ORM_DIVISOR = 2


def px(units: float) -> float:
    """A length counted in the working pixels of a 1024-pixel map, as the painters below write them, at today's MAP_SCALE."""
    return units * MAP_SCALE


def working_pixel() -> float:
    """Metres per working pixel of a sheet: the painters work at twice the final size."""
    return 1 / (PIXELS_PER_METRE * 2 * MAP_SCALE)


def cache_dir() -> Path:
    root = os.environ.get("KESTREL_SCAN_CACHE")
    path = Path(root) if root else Path.home() / ".cache" / "kestrel-scans"
    path.mkdir(parents=True, exist_ok=True)
    return path


# --- trim layout --------------------------------------------------------------------------------


@dataclass(frozen=True)
class Band:
    """Rows [y0, y1) of the sheet, in layout units from the top. `cell` = (x0, x1): used once, not tiled."""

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
    # What only some buildings have: red shutters, a copper roof, an awning, painted window surrounds, signs and pictures.
    "TrimVillage": {
        **_stack(("red0", 96), ("red1", 96), ("oxblood", 64), ("copper", 64), ("awning", 96), ("fresco", 64)),
        "clock": Band(480, 736, (0, 256)),
        "leaded": Band(480, 736, (256, 384)),
        "menu": Band(480, 736, (384, 560)),
        "courses": Band(480, 736, (560, 736)),
        "rescue": Band(480, 736, (736, 880)),
        "poster": Band(480, 736, (880, 1024)),
        "signRestaurant": Band(736, 832, (0, 512)),
        "signSkiSchool": Band(736, 832, (512, 1024)),
        "signFirstAid": Band(832, 928, (0, 480)),
        "signGasthof": Band(832, 928, (480, 1024)),
        "signKiosk": Band(928, 1024, (0, 240)),
        "signPump": Band(928, 1024, (240, 560)),
        "signMeeting": Band(928, 1024, (560, 928)),
        "signParking": Band(928, 1024, (928, 1024)),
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


# A scan has to hold more pixels per metre than the map made from it. Most cover 1.5 to 2.7 m and need their 4096-pixel files;
# these are smaller pieces, or snow, whose 2048-pixel files already do.
SMALL_SCANS = ("brown_leather", "rough_wood", "snow_02", "white_plaster_02")


def scan_file(asset: str, kind: str, resolution: str = "4k", pin: bool = False) -> Path:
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
            return np.asarray(Image.open(scan_file(asset, kind, "2k" if asset in SMALL_SCANS else "4k", pin)).convert("RGB"), np.float32) / 255.0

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
    square = fbm(width, cells, rng, octaves=octaves, rows=min(height, width)).astype(np.float32)
    return square if height <= width else np.concatenate([square] * math.ceil(height / width))[:height]


def edge_worn(s: Surface, amount: float, pixels: int, rng, under=(0.40, 0.33, 0.26)) -> Surface:
    """Darken and wear a band's two long edges, where a board's arris catches hands and weather."""
    h, w = s.shape
    distance = np.minimum(np.arange(h), np.arange(h)[::-1])[:, None].astype(np.float32)
    t = np.clip(1 - distance / px(pixels), 0, 1) * (0.45 + 0.9 * noise(h, w, 24, rng))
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
    "J": [[(3.6, 6), (3.6, 1.2), (2.7, 0), (1, 0), (0, 1.1)]],
    "M": [[(0, 0), (0, 6), (2, 2.2), (4, 6), (4, 0)]],
    "V": [[(0, 6), (2, 0), (4, 6)]],
    "W": [[(-0.3, 6), (0.9, 0), (2, 4.2), (3.1, 0), (4.3, 6)]],
    "X": [[(0, 0), (4, 6)], [(0, 6), (4, 0)]],
    "Y": [[(0, 6), (2, 3), (4, 6)], [(2, 3), (2, 0)]],
    "Z": [[(0, 6), (4, 6), (0, 0), (4, 0)]],
    "Ä": [[(0, 0), (2, 6), (4, 0)], [(0.75, 2), (3.25, 2)], [(1.0, 7.4), (1.05, 7.4)], [(3.0, 7.4), (2.95, 7.4)]],
    "Ö": [[(1, 0), (0, 1.2), (0, 4.8), (1, 6), (3, 6), (4, 4.8), (4, 1.2), (3, 0), (1, 0)], [(1.2, 7.4), (1.25, 7.4)], [(2.8, 7.4), (2.75, 7.4)]],
    "Ü": [[(0, 6), (0, 1.2), (1, 0), (3, 0), (4, 1.2), (4, 6)], [(1.0, 7.4), (1.05, 7.4)], [(3.0, 7.4), (2.95, 7.4)]],
    "-": [[(0.8, 2.8), (3.2, 2.8)]],
    ".": [[(0, 0), (0.05, 0)]],
}
NARROW = {"I": 0.0, ".": 0.0}


def _rounded(stroke, steps: int = 6):
    """A glyph's stroke with its gentle corners turned into curves; right and sharp angles stay corners."""
    closed = stroke[0] == stroke[-1]
    out = [] if closed else [stroke[0]]
    for i in range(0 if closed else 1, len(stroke) - 1):
        a, b, c = np.array(stroke[i - 1] if i else stroke[-2], float), np.array(stroke[i], float), np.array(stroke[i + 1], float)
        u, v = b - a, c - b
        if np.dot(u, v) < 0.25 * np.linalg.norm(u) * np.linalg.norm(v):
            out.append(tuple(b))
            continue
        for s in np.linspace(0, 1, steps + 1):
            out.append(tuple((1 - s) ** 2 * (a + b) / 2 + 2 * s * (1 - s) * b + s**2 * (b + c) / 2))
    return [*out, out[0] if closed else stroke[-1]]


def lettering(text: str, height: int, width: int, cap: float, weight: float, y: float = 0.5, spacing=1.9, left: float | None = None) -> np.ndarray:
    """An anti-aliased mask of `text`, centred across `width`, cap height px(`cap`), stroke px(`weight`), at `y` of the height.

    `left` starts it at that part of the width instead."""
    from PIL import Image, ImageDraw

    cap, weight = px(cap), px(weight)
    k = 4
    unit = cap / 6
    widths = [NARROW.get(g, 4.0) for g in text]
    total = sum(0 if g != " " else -1.2 for g in text) + sum(widths) + spacing * (len(text) - 1)
    image = Image.new("L", (width * k, height * k), 0)
    draw = ImageDraw.Draw(image)
    x = width / 2 - total * unit / 2 if left is None else width * left
    base = height * y + cap / 2
    r = weight / 2
    for glyph, advance in zip(text, widths):
        if glyph == " ":
            x += (4.0 - 1.2 + spacing) * unit
            continue
        for stroke in GLYPHS[glyph]:
            points = [((x + gx * unit) * k, (base - gy * unit) * k) for gx, gy in _rounded(stroke)]
            draw.line(points, fill=255, width=round(weight * k), joint="curve")
            for gx, gy in points:
                draw.ellipse((gx - r * k, gy - r * k, gx + r * k, gy + r * k), fill=255)
        x += (advance + spacing) * unit
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


# --- tiles --------------------------------------------------------------------------------------


def _boards(asset: str, edges: list[tuple[int, int]]) -> list[Surface]:
    """The boards of a planked scan between their joints, each turned so its length runs along U."""
    s = scan(asset)
    boards = [s.columns(a, b).turned() for a, b in edges]
    if asset == "wood_planks_grey":  # its cross-head screws are fifty years too young: grain from further along covers them
        x = np.arange(boards[0].shape[1], dtype=np.float32)[None, :]
        cover = np.clip((140 - np.abs(x - 614)) / 50, 0, 1)
        boards = [mix(b, b.rolled(-840), np.broadcast_to(cover, b.shape)) for b in boards]
    return boards


# Joint positions measured in the 4096-pixel scans (dark columns of the mean), clear of the joint.
OLD = [(694, 1256), (1312, 1840), (1896, 2416), (3058, 3568)]
GREY = [(36, 788), (844, 1606), (1662, 2428), (2484, 3250)]
WORN = [(446, 808), (1690, 2070), (2274, 2572), (2624, 2976), (3150, 3540)]


def rubble_stone(rng) -> Surface:
    s = scan("old_stone_wall")
    # Alpine gneiss: cooler and darker than the scan's sandstone, with grey lime mortar.
    regrade(s, (0.50, 0.485, 0.46), contrast=1.05, saturation=0.45, flatten=600)
    s.slope *= 1.15
    s.rough = np.clip(s.rough, 0.6, 1)
    return s.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


def spread(s: Surface, across: int, down: int, size: int, rng) -> Surface:
    """A small tiling scan at its real scale over a larger tile: `across` by `down` copies of it.

    Three shifted layers, blended through broad noise, keep a stain from returning in every copy.
    """
    one = s.resized(-(-size // down), -(-size // across))
    h, w = one.shape
    layers = []
    for _ in range(3):
        rows = (np.arange(size) + int(rng.integers(h))) % h
        columns = (np.arange(size) + int(rng.integers(w))) % w
        layers.append(Surface(*(a[rows][:, columns] for a in (one.color, one.slope, one.ao, one.rough, one.metal))))
    out = layers[0]
    for layer in layers[1:]:
        out = mix(out, layer, (noise(size, size, 9, rng, 5) - 0.5) * 9 + 0.5)
    return out


def lime_render(rng) -> Surface:
    """Limewashed render, 2 m along U; V spans one storey (3 m), so splash dirt sits at the foot and drips under the eaves."""
    size = 2048 * MAP_SCALE
    s = scan("white_plaster_02")
    regrade(s, (0.865, 0.845, 0.795), contrast=0.42, saturation=0.5, flatten=160)
    # The scan is 1 m of trowelled plaster. Two across and three up are its real grain; the same scan once over the whole
    # storey is the coarser throw of the trowel, which is what a wall shows from a few steps away.
    broad_throw = s.resized(size, size)
    s = spread(s, 2, 3, size, rng)
    s.color = np.clip(s.color * (broad_throw.color / broad_throw.color.reshape(-1, 3).mean(0)), 0, 1)
    s.slope = 0.7 * s.slope + 0.95 * broad_throw.slope
    s.ao = s.ao * broad_throw.ao
    up = 1 - (np.arange(size, dtype=np.float32) / size)[:, None]  # 0 at the foot, 1 under the eaves
    broad = noise(size, size, 5, rng, 5)
    fine = noise(size, size, 40, rng, 4)
    splash = np.clip((0.17 + 0.16 * (broad - 0.5) - up) * 7, 0, 1) * (0.35 + 0.65 * fine)
    streaks = value_noise(size, 110, rng, stretch=(1, 26)).astype(np.float32) * value_noise(size, 28, rng, stretch=(1, 7)).astype(np.float32)
    drips = np.clip((streaks - 0.42) * 3.0, 0, 1) * np.clip((up - 0.45) * 2.0, 0, 1)
    k = (0.42 * splash)[..., None]
    s.color = s.color * (1 - k) + np.array([0.40, 0.36, 0.30], np.float32) * k
    s.color *= 1 - 0.09 * blur(drips, px(2.0))[..., None]
    s.color *= (0.965 + 0.07 * broad)[..., None]
    # Hand-trowelled unevenness, broad enough to catch a low sun.
    hand = 0.010 * noise(size, size, 7, rng, 4)
    s.slope = s.slope * 0.8 + np.stack([gradient(hand, 2.0 / size)[..., 0], gradient(hand, 3.0 / size)[..., 1]], -1)
    s.rough = np.clip(0.86 + 0.08 * fine, 0, 1)
    s.metal[:] = 0
    return s.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


def shingle_roof(rng) -> Surface:
    """Split larch shingles laid in courses: every shingle is its own piece of scanned grey board."""
    size, metres, rows = 2048 * MAP_SCALE, 2.4, 12
    boards = [regrade(b, tone, 1.1, 0.5 if k > 3 else 0.9, flatten=0 if k < 4 else 160) for k, (b, tone) in enumerate(zip(
        _boards("wood_planks_grey", GREY) + _boards("wood_planks_dirt", WORN[1:]),
        [(0.40, 0.385, 0.365), (0.37, 0.355, 0.335), (0.42, 0.405, 0.38), (0.385, 0.365, 0.34), (0.375, 0.34, 0.305), (0.355, 0.325, 0.29), (0.39, 0.355, 0.32), (0.36, 0.33, 0.30)]))]
    out = blank(size, size)
    height = np.zeros((size, size), np.float32)
    course = size / rows
    pixel = metres / size
    for r in range(rows):
        y0, y1 = round(r * course), round((r + 1) * course)
        x = int(rng.integers(0, round(px(90))))
        start = x
        while x < start + size:
            width = int(rng.uniform(0.075, 0.165) / pixel)
            if start + size - (x + width) < 0.07 / pixel:
                width = start + size - x
            tall = y1 - y0
            butt = int(rng.integers(0, round(px(22))))  # this shingle's butt ends a little short of the course line
            b = boards[int(rng.integers(len(boards)))]
            # The grain runs down the slope: take a patch along the board's length and turn it upright.
            bh, bw = b.shape
            across = int(rng.integers(0, max(1, bh - width))) if bh > width else 0
            along = int(rng.integers(0, bw))
            patch = b.rolled(-along).columns(0, tall).rows(across, min(bh, across + width)).turned().resized(tall, width)
            tone = 1 + rng.normal(0, 0.085)
            v = np.linspace(0, 1, tall, dtype=np.float32)[:, None]  # 0 under the course above, 1 at the butt
            u = np.linspace(0, 1, width, dtype=np.float32)[None, :]
            gap = np.clip(np.minimum(u, 1 - u) * width / px(5.0), 0, 1)
            drop = np.clip((tall - butt - np.arange(tall, dtype=np.float32))[:, None] / px(5.0), 0, 1)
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
    out.slope = out.slope * 0.8 + np.clip(gradient(blur(height, px(1.0)), pixel), -2.2, 2.2)
    out.rough = np.clip(out.rough + 0.08, 0.62, 1)
    out.metal[:] = 0
    # Broad weathering over whole areas of roof, so the tile does not read as confetti.
    broad = noise(size, size, 3, rng, 4)
    out.color = np.clip(out.color * (0.86 + 0.28 * broad)[..., None], 0, 1)
    return out.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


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
    return s.resized(512 * MAP_SCALE, 512 * MAP_SCALE)


# --- trim sheets --------------------------------------------------------------------------------


class Sheet:
    def __init__(self, name: str, rng):
        self.name, self.layout, self.rng = name, TRIMS[name], rng
        self.surface = blank(SHEET * MAP_SCALE, SHEET * MAP_SCALE)

    def put(self, band: str, s: Surface) -> None:
        b = self.layout[band]
        x0, x1 = b.cell or (0, SHEET)
        self.surface.paste(s.resized((b.y1 - b.y0) * MAP_SCALE, (x1 - x0) * MAP_SCALE), b.y0 * MAP_SCALE, x0 * MAP_SCALE)

    def size(self, band: str) -> tuple[int, int]:
        """The band's working size: twice its final size. Lengths in pixels painted into it go through px()."""
        b = self.layout[band]
        x0, x1 = b.cell or (0, SHEET)
        return (b.y1 - b.y0) * 2 * MAP_SCALE, (x1 - x0) * 2 * MAP_SCALE


def fit(s: Surface, height: int, width: int, offset: int = 0) -> Surface:
    """A strip of a tiling scan at its own scale: `height` rows from px(`offset`), the full tile along U."""
    h, w = s.shape
    rows = (np.arange(height) + round(px(offset))) % h
    strip = Surface(s.color[rows], s.slope[rows], s.ao[rows], s.rough[rows], s.metal[rows])
    return strip if w == width else strip.resized(height, width)


def enamel(rng, height, width, color, offset, wear: float, rust=(0.30, 0.15, 0.08)) -> Surface:
    """Brushed or sprayed enamel on steel, from the green_metal_rust scan's own dents, runs and rust."""
    s = fit(scan("green_metal_rust"), height, width, offset)
    c = s.color
    paint = 1 - np.clip((c[..., 0] - c[..., 1] + 0.015) / 0.05, 0, 1)  # the scan's rust is redder than its paint
    detail = luma(c) / np.maximum(blur(luma(c), px(60)), 0.05)
    painted = np.asarray(color, np.float32) * np.clip(1 + (detail - 1) * 0.8, 0.75, 1.2)[..., None]
    grime = noise(height, width, 7, rng, 5)
    painted = painted * (0.88 + 0.22 * grime)[..., None]
    ragged = noise(height, width, 60, rng, 6) + 0.45 * noise(height, width, 11, rng, 3)
    chip = np.clip((ragged - np.quantile(ragged, 1 - 0.12 * wear)) * 22, 0, 1)  # wear 0.1: 1.2 % of the paint is gone
    bare = np.maximum(1 - paint, chip)
    halo = np.clip(blur(bare, px(5)) * 1.6, 0, 1) * (1 - bare)
    rusty = np.asarray(rust, np.float32) * (0.7 + 0.7 * noise(height, width, 60, rng, 3))[..., None]
    s.color = painted * (1 - bare[..., None]) + rusty * bare[..., None]
    s.color = s.color * (1 - 0.25 * halo[..., None]) + np.asarray(rust, np.float32) * (0.25 * halo[..., None])
    s.slope = s.slope * 0.7 + gradient(-0.0006 * blur(chip, px(0.8)), working_pixel())
    s.rough = np.clip(0.36 + 0.16 * grime + 0.42 * bare, 0.2, 1)
    s.metal = np.zeros_like(s.rough)
    s.ao = np.clip(s.ao, 0.8, 1)
    return s


def bare_metal(rng, height, width, color, rough, spread=0.10, along=True, tarnish=0.0, dark=(0.18, 0.15, 0.12)) -> Surface:
    s = blank(height, width, color, rough, 1.0)
    brushed = 0.6 * value_noise(width, 420, rng, stretch=(60, 1) if along else (1, 60), rows=height).astype(np.float32)
    brushed += 0.4 * value_noise(width, 1700, rng, stretch=(170, 1) if along else (1, 170), rows=height).astype(np.float32)
    cloud = noise(height, width, 10, rng, 5)
    s.color = np.clip(s.color * (1 + spread * (brushed - 0.5) + 2 * spread * (cloud - 0.5))[..., None], 0, 1)
    t = np.clip((noise(height, width, 14, rng, 5) - (0.75 - tarnish * 0.45)) * 5, 0, 1)
    s.color = s.color * (1 - t[..., None]) + np.asarray(dark, np.float32) * t[..., None]
    s.rough = np.clip(rough + 0.18 * (cloud - 0.5) + 0.35 * t, 0.12, 1)
    s.metal = 1 - 0.85 * t
    s.slope = gradient(0.00012 * brushed + 0.0004 * cloud, working_pixel())
    return s


def galvanised(rng, height, width) -> Surface:
    s = bare_metal(rng, height, width, (0.60, 0.615, 0.62), 0.46, 0.10, tarnish=0.25, dark=(0.66, 0.66, 0.63))
    ident = voronoi(width, 64, rng, rows=height)[2]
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
    s.slope = np.clip(gradient(depth * ridge, working_pixel()), -1.5, 1.5)
    return s


def timber(piece: Surface, rng, height, width, tone, contrast=1.05, saturation=0.9, worn=0.55, crop=None, flatten=0.0) -> Surface:
    h, _ = piece.shape
    if crop and crop < h:
        o = int(rng.integers(0, h - crop))
        piece = piece.rows(o, o + crop)
    s = regrade(piece.resized(height, width), tone, contrast, saturation, flatten=px(flatten))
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
    s.slope = gradient(0.0012 * rings - 0.004 * checks, working_pixel())
    s.ao = 1 - 0.6 * checks
    return s


def trim_timber(rng) -> Surface:
    sheet = Sheet("TrimTimber", rng)
    worn, grey = _boards("wood_planks_dirt", WORN), _boards("wood_planks_grey", GREY)
    # South walls burn nearly black-brown, north and weather sides go silver. The dark boards need raw, weathered grain:
    # a scan of varnished planks stayed soft at any resolution. Saturation and `flatten` take the scan's patches out.
    for band, piece, tone, contrast, saturation, flatten in (
        ("dark0", grey[0], (0.350, 0.246, 0.170), 1.25, 0.6, 700), ("dark1", worn[2], (0.300, 0.212, 0.150), 1.15, 0.35, 90), ("dark2", worn[4], (0.390, 0.280, 0.194), 1.15, 0.35, 90),
        ("grey0", grey[1], (0.445, 0.415, 0.375), 1.15, 0.9, 0), ("grey1", grey[2], (0.40, 0.37, 0.335), 1.15, 0.9, 0), ("brown0", worn[0], (0.42, 0.315, 0.225), 1.1, 0.5, 120)):
        sheet.put(band, timber(piece, rng, *sheet.size(band), tone, contrast, saturation, flatten=flatten))
    rough = scan("rough_wood").turned()  # a hewn beam's checks, at twice the scan's 0.5 m
    h, w = sheet.size("hewn")
    wide = Surface(*(np.concatenate([a, a], 1) for a in (rough.color, rough.slope, rough.ao, rough.rough, rough.metal)))
    sheet.put("hewn", timber(wide.rows(200, 200 + 1000), rng, h, w, (0.345, 0.268, 0.200), 1.0, 0.85))
    sheet.put("end", end_grain(rng, *sheet.size("end")))
    return sheet.surface


def painted_wood(rng, height, width, offset, color, keep: float) -> Surface:
    """The green_rough_planks scan's flaking paint in another colour; `keep` hides part of the flaking."""
    s = scan("green_rough_planks").rows(2 * offset, 2 * offset + 660).resized(height, width)
    c = s.color
    flake = np.clip((luma(c) - 0.52) * 7, 0, 1) * np.clip((noise(height, width, 8, rng, 4) - keep) * 6, 0, 1)
    detail = np.clip(luma(c) / np.maximum(blur(luma(c), px(40)), 0.05), 0.75, 1.12)
    paint = np.asarray(color, np.float32) * detail[..., None] * (0.90 + 0.2 * noise(height, width, 6, rng, 4))[..., None]
    wood = np.array([0.46, 0.41, 0.345], np.float32) * (0.8 + 0.4 * noise(height, width, 50, rng, 3))[..., None]
    s.color = np.clip(paint * (1 - flake[..., None]) + wood * flake[..., None], 0, 1)
    s.slope *= 0.8
    s.rough = np.clip(0.50 + 0.12 * noise(height, width, 20, rng) + 0.35 * flake, 0, 1)
    s.metal[:] = 0
    return edge_worn(s, 0.35, 10, rng)


def lace(x: np.ndarray, y: np.ndarray, hem: np.ndarray, aspect: float) -> np.ndarray:
    """How dense a lace half curtain is: open net, worked rosettes in staggered rows, an eyelet border above the scalloped hem."""
    v = y * aspect  # so a rosette is round
    step = 1 / 7
    row = np.floor(v / (step * 0.8))
    du = ((x / step + 0.5 * (row % 2)) % 1.0 - 0.5) * step
    dv = (v / (step * 0.8) % 1.0 - 0.5) * step * 0.8
    r, a = np.hypot(du, dv) / step, np.arctan2(dv, du)
    petals = np.clip((0.23 + 0.10 * np.cos(6 * a) - r) * 22, 0, 1) - 0.8 * np.clip((0.07 - r) * 40, 0, 1)
    below = (hem - y) * aspect
    border = np.clip((0.085 - below) * 60, 0, 1)
    eyelet = np.clip((0.017 - np.hypot(((x * 28) % 1.0 - 0.5) / 28, below - 0.050)) * 260, 0, 1)
    rod = np.clip((0.03 - (y - 0.48)) * 200, 0, 1)
    return np.clip(np.maximum.reduce([np.full_like(r, 0.46), 0.90 * np.clip(petals, 0, 1), 0.93 * border * (1 - 0.75 * eyelet), 0.92 * np.broadcast_to(rod, r.shape)]), 0, 1)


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
            hem = 0.93 + 0.012 * np.abs(np.sin(x * math.tau * 7))
            cloth = np.clip((y - 0.48) * 300, 0, 1) * np.clip((hem - y) * 300, 0, 1)
            opacity = cloth * lace(x, y, hem, height / width)
            shade = np.array([0.80, 0.77, 0.69], np.float32) * (0.50 + 0.50 * folds)[..., None]
        else:  # two red check curtains tied back
            edge = 0.10 + 0.30 * np.abs(y - 0.62) ** 1.2
            cloth = ((x < edge) | (x > 1 - edge)).astype(np.float32)
            check = ((np.sin(x * math.tau * 22) > 0).astype(np.float32) + (np.sin(y * math.tau * 28) > 0)) * 0.5
            shade = (np.array([0.78, 0.74, 0.66], np.float32) * (1 - check[..., None]) + np.array([0.52, 0.10, 0.08], np.float32) * check[..., None]) * (0.45 + 0.55 * folds)[..., None]
            opacity = cloth * 0.95
        s.color = s.color * (1 - opacity[..., None]) + shade * opacity[..., None] * 0.72
    # Old drawn glass is not flat, and collects dirt in the corners.
    s.slope = gradient(0.0022 * noise(height, width, 3, rng, 2), working_pixel())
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
    """A border px(`line`) wide, px(`inset`) from the edge."""
    inset, line = px(inset), px(line)
    y = np.minimum(np.arange(height), np.arange(height)[::-1])[:, None].astype(np.float32)
    x = np.minimum(np.arange(width), np.arange(width)[::-1])[None, :].astype(np.float32)
    d = np.minimum(x, y)
    return ((d >= inset) & (d < inset + line)).astype(np.float32)


def aged(s: Surface, rng, amount=0.5) -> Surface:
    h, w = s.shape
    t = np.clip((noise(h, w, 7, rng, 5) - 0.45) * 2.2, 0, 1) * amount
    s.color = np.clip(s.color * (1 - 0.35 * t[..., None]) * (0.94 + 0.1 * noise(h, w, 40, rng, 3))[..., None], 0, 1)
    return s


def chalk_list(rng, height: int, width: int, words, top: float, step: float, cap: float = 17, weight: float = 3.4) -> np.ndarray:
    """Chalked rows: a word, a dotted leader and a dash where the figure goes. Never a figure: money is a tunable."""
    mask = np.zeros((height, width), np.float32)
    x = np.arange(width, dtype=np.float32)
    for k, word in enumerate(words):
        y = top + step * k
        mask = np.maximum(mask, lettering(word, height, width, cap, weight, y=y, left=0.10))
        written = np.flatnonzero(mask[round(y * height)]).max(initial=0) if mask[round(y * height)].any() else 0
        row = round(y * height + px(cap) * 0.42)
        dots = (np.sin(x * math.tau / px(9.0)) > 0.35) & (x > written + px(12)) & (x < width * 0.80)
        mask[row : row + round(px(2.6)), dots] = 0.8
        dash = (x > width * 0.835) & (x < width * 0.90)
        mask[round(y * height) : round(y * height) + round(px(3)), dash] = 0.9
    return blur(mask * np.clip(noise(height, width, 80, rng, 3) * 1.8, 0, 1), px(0.6))


def panorama(rng, height: int, width: int) -> Surface:
    """A painted panorama of the resort: ranges behind ranges in evening light, forest at their feet, runs and lift lines."""
    from PIL import Image, ImageDraw

    y = np.linspace(0, 1, height, dtype=np.float32)[:, None]
    x = np.linspace(0, 1, width, dtype=np.float32)[None, :]
    poster = blank(height, width, (1, 1, 1), 0.55)
    glow = np.clip(1 - np.abs(y - 0.26) * 3.2, 0, 1)
    poster.color = (np.array([0.36, 0.55, 0.72], np.float32) * (1 - glow[..., None]) + np.array([0.86, 0.80, 0.70], np.float32) * glow[..., None]) * np.ones((1, width, 1), np.float32)
    ridged = lambda cells, octaves=6: 1 - np.abs(2 * noise(height, width, cells, rng, octaves) - 1)  # noqa: E731
    for k, (line, tall, shade) in enumerate(((0.32, 0.10, 0.78), (0.42, 0.26, 0.94), (0.70, 0.12, 1.0))):
        crest = value_noise(width, 5 + 3 * k, rng, rows=1).astype(np.float32) * 0.65 + value_noise(width, 17 + 6 * k, rng, rows=1).astype(np.float32) * 0.25 + value_noise(width, 70, rng, rows=1).astype(np.float32) * 0.10
        if k == 1:  # the resort's own mountain, with its shoulder
            crest = 0.35 * crest + 0.95 * np.exp(-(((x - 0.42) / 0.15) ** 2)) + 0.60 * np.exp(-(((x - 0.76) / 0.11) ** 2))
        ridge = line + tall * (0.5 - crest)
        inside = np.clip((y - ridge) * height / px(1.5), 0, 1)
        relief = ridged(7 + 3 * k)
        light = np.clip(0.5 + gradient(blur(relief, px(1.2)), 1 / width)[..., 0] * -0.075, 0, 1)
        snow = np.array([0.55, 0.63, 0.78], np.float32) * (1 - light[..., None]) + np.array([1.0, 0.965, 0.90], np.float32) * light[..., None]
        rock = np.clip((ridged(16) - 0.80) * 6, 0, 1) * np.clip(1.3 - (y - ridge) * 7, 0, 1) * (0.25 + 0.75 * (light < 0.5))
        tone = (snow * (1 - 0.72 * rock[..., None]) + np.array([0.30, 0.27, 0.27], np.float32) * (0.72 * rock[..., None])) * shade
        poster.color = poster.color * (1 - inside[..., None]) + tone * inside[..., None]
    # Forest: little pointed strokes, thicker towards the valley, clear along the runs.
    trees = Image.new("RGBA", (width, height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(trees)
    curves = {"blue": [(0.42, 0.31), (0.34, 0.42), (0.45, 0.54), (0.31, 0.67), (0.38, 0.80), (0.44, 0.93)], "red": [(0.44, 0.31), (0.55, 0.43), (0.49, 0.56), (0.61, 0.69), (0.50, 0.81), (0.47, 0.93)],
              "blue2": [(0.76, 0.38), (0.69, 0.47), (0.79, 0.55), (0.68, 0.70), (0.58, 0.83), (0.50, 0.93)]}
    runs = {name: _curve(points, 60) for name, points in curves.items()}
    every = np.concatenate(list(runs.values()))
    spots = rng.random((3600, 2))
    for sx, sy in spots[np.argsort(spots[:, 1])]:
        sy = 0.46 + 0.56 * sy
        if rng.random() > np.clip((sy - 0.50) * 2.2, 0, 0.9) or np.min(np.hypot(every[:, 0] - sx, every[:, 1] - sy)) < 0.026:
            continue
        s = (0.010 + 0.012 * sy) * height
        green = int(rng.integers(0, 22))
        draw.polygon([(sx * width, sy * height - s), (sx * width - s * 0.30, sy * height), (sx * width + s * 0.30, sy * height)], fill=(26 + green, 58 + green, 46 + green // 2, 255))
    for name, colour, line in (("blue", (28, 66, 150), 6), ("red", (178, 30, 26), 6), ("blue2", (28, 66, 150), 6)):
        draw.line([(gx * width, gy * height) for gx, gy in runs[name]], fill=(*colour, 255), width=round(px(line)), joint="curve")
    for a, b in (((0.43, 0.92), (0.43, 0.30)), ((0.56, 0.90), (0.76, 0.37))):
        draw.line([(a[0] * width, a[1] * height), (b[0] * width, b[1] * height)], fill=(24, 24, 24, 255), width=round(px(3)))
        for u in np.linspace(0, 1, 9):
            cx, cy, r = (a[0] + (b[0] - a[0]) * u) * width, (a[1] + (b[1] - a[1]) * u) * height, px(3.6)
            draw.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(24, 24, 24, 255))
    overlay = np.asarray(trees, np.float32) / 255.0
    poster.color = np.clip(poster.color * (1 - overlay[..., 3:]) + overlay[..., :3] * overlay[..., 3:], 0, 1).astype(np.float32)
    return poster


def _curve(points, count: int) -> np.ndarray:
    """A smooth line through `points` (Catmull-Rom), `count` samples a span."""
    p = np.array([points[0], *points, points[-1]], np.float64)
    out = []
    for a, b, c, d in zip(p, p[1:], p[2:], p[3:]):
        s = np.linspace(0, 1, count, endpoint=False)[:, None]
        out.append(0.5 * (2 * b + (c - a) * s + (2 * a - 5 * b + 4 * c - d) * s**2 + (3 * b - a - 3 * c + d) * s**3))
    return np.concatenate([*out, p[-1:]])


def trim_joinery(rng) -> Surface:
    sheet = Sheet("TrimJoinery", rng)
    sheet.put("green0", painted_wood(rng, *sheet.size("green0"), 340, (0.155, 0.285, 0.205), 0.52))
    sheet.put("green1", painted_wood(rng, *sheet.size("green1"), 1130, (0.14, 0.265, 0.19), 0.44))
    sheet.put("cream", painted_wood(rng, *sheet.size("cream"), 720, (0.80, 0.765, 0.67), 0.70))
    sheet.put("white", painted_wood(rng, *sheet.size("white"), 720, (0.84, 0.83, 0.79), 0.74))
    sheet.put("stain", timber(_boards("wood_planks_grey", GREY)[3], rng, *sheet.size("stain"), (0.255, 0.160, 0.105), 0.95, 0.5, 0.3, crop=380, flatten=300))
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
    picture(board, [(frame_mask(h, w, 12, 6), (0.84, 0.79, 0.66)), (lettering("SESSELLIFT", h, w, 70, 13), (0.86, 0.81, 0.68))])
    sheet.put("signLift", aged(board, rng))
    # The price board: slate with chalk-white rows; no real prices, because money is a tunable.
    h, w = sheet.size("prices")
    slate = aged(blank(h, w, (0.13, 0.145, 0.14), 0.75), rng, 0.6)
    chalk = chalk_list(rng, h, w, ("TAGESKARTE", "HALBTAG", "PUNKTEKARTE", "BERGFAHRT", "TALFAHRT", "KINDER", "GRUPPEN"), 0.27, 0.098)
    picture(slate, [(lettering("PREISE", h, w, 46, 8, y=0.12), (0.82, 0.80, 0.74)), (chalk, (0.80, 0.79, 0.74)), (frame_mask(h, w, 0, 14), (0.24, 0.16, 0.11))])
    sheet.put("prices", slate)
    h, w = sheet.size("map")
    poster = panorama(rng, h, w)
    picture(poster, [(frame_mask(h, w, 0, 12), (0.24, 0.16, 0.11))])
    sheet.put("map", aged(poster, rng, 0.6))
    return sheet.surface


def signboard(rng, sheet: Sheet, band: str, text: str, ground, ink, cap: float, weight: float, spacing=1.9, flaking=0.58, y=0.5) -> None:
    """A painted board with a border line and one line of lettering."""
    h, w = sheet.size(band)
    board = painted_wood(rng, h, w, 1130 if luma(np.array(ground)) < 0.4 else 720, ground, flaking)
    picture(board, [(frame_mask(h, w, 12, 5), ink), (lettering(text, h, w, cap, weight, y, spacing), ink)])
    sheet.put(band, aged(board, rng))


def copper(rng, height, width) -> Surface:
    """Copper sheet after two hundred winters: verdigris, streaked brown where the water runs."""
    s = blank(height, width, (0.36, 0.52, 0.46), 0.68)
    broad, fine = noise(height, width, 9, rng, 5), noise(height, width, 90, rng, 4)
    streak = value_noise(width, 160, rng, stretch=(14, 1), rows=height).astype(np.float32)
    brown = np.clip((0.55 * streak + 0.55 * broad - 0.62) * 4, 0, 1)
    s.color = np.clip(s.color * (0.72 + 0.35 * broad + 0.22 * fine)[..., None], 0, 1) * (1 - 0.7 * brown[..., None]) + np.array([0.20, 0.145, 0.105], np.float32) * (0.7 * brown[..., None])
    s.rough = np.clip(0.60 + 0.2 * fine - 0.12 * brown, 0, 1)
    s.metal = 0.35 * brown
    s.slope = gradient(0.0006 * broad + 0.00025 * fine, working_pixel())
    return s


def awning(rng, height, width) -> Surface:
    """Striped awning canvas, red and natural, 12.5 cm a stripe, faded and a little dirty along the seams."""
    x = np.arange(width, dtype=np.float32)[None, :] / width
    red = np.clip(np.sin(x * math.tau * 8) * 40, -1, 1) * 0.5 + 0.5
    s = blank(height, width, (1, 1, 1), 0.88)
    s.color = (np.array([0.80, 0.755, 0.65], np.float32) * (1 - red[..., None]) + np.array([0.56, 0.115, 0.085], np.float32) * red[..., None]) * np.ones((height, 1, 1), np.float32)
    weave = np.sin(x * math.tau * 900) * np.sin(np.arange(height, dtype=np.float32)[:, None] / height * math.tau * 110)
    seam = np.exp(-((((x * 8) % 1.0) - 0.5) / 0.035) ** 2) + np.exp(-((((x * 8 + 0.5) % 1.0) - 0.5) / 0.035) ** 2)
    s.color = np.clip(s.color * (0.93 + 0.05 * weave - 0.10 * seam)[..., None] * (0.84 + 0.26 * noise(height, width, 7, rng, 5))[..., None], 0, 1)
    s.slope = gradient(0.0002 * weave + 0.0008 * seam, working_pixel())
    return s


def fresco(rng, height, width) -> Surface:
    """A painted window surround on render: an ochre band between two brown lines, with a running scroll."""
    plaster = scan("white_plaster_02").resized(width // 2, width // 2)
    rows, columns = np.arange(height), np.arange(width) % (width // 2)
    s = Surface(*(a[rows][:, columns] for a in (plaster.color, plaster.slope, plaster.ao, plaster.rough, plaster.metal)))
    regrade(s, (0.865, 0.845, 0.795), 0.4, 0.5, flatten=160)
    y = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / height
    count = round(width / height / 1.6)
    phase = x / (width / height) * count * math.tau
    band = np.clip((0.40 - np.abs(y - 0.5)) * 60, 0, 1)
    lines = np.clip((0.025 - np.abs(np.abs(y - 0.5) - 0.40)) * 120, 0, 1)
    wave = 0.5 + 0.17 * np.sin(phase)
    scroll = np.clip((0.030 - np.abs(y - wave) * 0.8) * 90, 0, 1)
    u, v = (phase / math.pi % 1.0 - 0.5) * 0.8, y - 0.5 + 0.10 * np.sign(np.sin(phase))
    r, a = np.hypot(u, v), np.arctan2(v, u)
    leaf = np.clip((0.12 + 0.055 * np.cos(5 * a) - r) * 60, 0, 1)
    worn = 0.55 + 0.45 * np.clip(noise(height, width, 22, rng, 5) * 2.4 - 0.5, 0, 1)
    picture(s, [(band * worn * 0.80, (0.74, 0.56, 0.30)), (lines * worn, (0.36, 0.19, 0.12)), (scroll * worn, (0.40, 0.20, 0.13)), (leaf * worn, (0.33, 0.38, 0.24))])
    s.rough = np.clip(s.rough, 0.8, 1)
    s.metal[:] = 0
    return s


def clock_face(rng, height, width) -> Surface:
    """A tower clock: a dark enamelled square, a white ring with Roman hours, gilded hands at twenty past ten."""
    from PIL import Image, ImageDraw

    k = 2
    n = width * k
    c = n / 2
    image = Image.new("RGB", (n, n), (30, 34, 40))
    draw = ImageDraw.Draw(image)
    ring = lambda r, fill: draw.ellipse((c - r * c, c - r * c, c + r * c, c + r * c), fill=fill)  # noqa: E731
    ring(0.96, (176, 140, 66)), ring(0.93, (226, 220, 202)), ring(0.60, (176, 140, 66)), ring(0.58, (36, 42, 52))
    stroke = round(0.020 * n)
    for hour, text in enumerate(("XII", "I", "II", "III", "IIII", "V", "VI", "VII", "VIII", "IX", "X", "XI")):
        turn = math.radians(hour * 30)
        ux, uy, tx, ty = math.sin(turn), -math.cos(turn), math.cos(turn), math.sin(turn)
        place = lambda a, r: (c + (ux * r + tx * a) * c, c + (uy * r + ty * a) * c)  # noqa: E731,B023
        wide = {"I": 0.055, "V": 0.12, "X": 0.12}
        at = -sum(wide[g] for g in text) / 2
        for g in text:
            m, h = at + wide[g] / 2, wide[g] * 0.36
            if g == "I":
                draw.line([place(m, 0.66), place(m, 0.87)], fill=(28, 26, 26), width=stroke)
            elif g == "V":
                draw.line([place(m - h, 0.87), place(m, 0.66), place(m + h, 0.87)], fill=(28, 26, 26), width=stroke)
            else:
                draw.line([place(m - h, 0.87), place(m + h, 0.66)], fill=(28, 26, 26), width=stroke)
                draw.line([place(m + h, 0.87), place(m - h, 0.66)], fill=(28, 26, 26), width=stroke // 2)
            at += wide[g]
    for degrees, reach, wide in ((310, 0.52, 0.055), (120, 0.84, 0.040)):
        turn = math.radians(degrees)
        ux, uy, tx, ty = math.sin(turn), -math.cos(turn), math.cos(turn), math.sin(turn)
        draw.polygon([(c + (ux * r + tx * a) * c, c + (uy * r + ty * a) * c) for a, r in ((-wide * 0.6, -0.14), (-wide, reach * 0.55), (0, reach), (wide, reach * 0.55), (wide * 0.6, -0.14))], fill=(206, 164, 78))
    ring(0.055, (206, 164, 78))
    s = blank(height, width, (1, 1, 1), 0.42)
    s.color = np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255
    return aged(s, rng, 0.7)


def leaded(rng, height, width) -> Surface:
    """A church window from outside: small leaded lozenges of old glass, dark, each at its own angle."""
    y = np.arange(height, dtype=np.float32)[:, None] / width
    x = np.arange(width, dtype=np.float32)[None, :] / width
    a, b = (x + y * 0.72) * 7, (x - y * 0.72) * 7
    came = np.minimum(np.minimum(a % 1, 1 - a % 1), np.minimum(b % 1, 1 - b % 1))
    lead = np.clip((0.055 - came) * 40, 0, 1)
    seed = np.abs(np.sin(np.floor(a) * 12.9898 + np.floor(b) * 78.233) * 43758.5453) % 1.0
    s = blank(height, width, (1, 1, 1), 0.12)
    s.color = np.stack([0.060 + 0.055 * seed, 0.072 + 0.060 * seed, 0.080 + 0.045 * (1 - seed)], -1).astype(np.float32)
    s.color = s.color * (1 - lead[..., None]) + 0.075 * lead[..., None]
    s.rough = np.clip(0.08 + 0.10 * seed + 0.5 * lead, 0, 1).astype(np.float32)
    tilt = np.stack([(seed - 0.5) * 0.16, ((seed * 7.13) % 1.0 - 0.5) * 0.16], -1).astype(np.float32)
    s.slope = tilt * (1 - lead[..., None]) + np.clip(gradient(0.004 * blur(lead, px(0.8)), working_pixel()), -1, 1)
    return s


def trim_village(rng) -> Surface:
    sheet = Sheet("TrimVillage", rng)
    sheet.put("red0", painted_wood(rng, *sheet.size("red0"), 340, (0.46, 0.105, 0.080), 0.52))
    sheet.put("red1", painted_wood(rng, *sheet.size("red1"), 1130, (0.42, 0.095, 0.072), 0.46))
    sheet.put("oxblood", timber(_boards("wood_planks_grey", GREY)[1], rng, *sheet.size("oxblood"), (0.275, 0.115, 0.080), 0.9, 0.4, 0.4, crop=380, flatten=300))
    sheet.put("copper", copper(rng, *sheet.size("copper")))
    sheet.put("awning", awning(rng, *sheet.size("awning")))
    sheet.put("fresco", fresco(rng, *sheet.size("fresco")))
    sheet.put("clock", clock_face(rng, *sheet.size("clock")))
    sheet.put("leaded", leaded(rng, *sheet.size("leaded")))
    cream, dark, green, gold = (0.82, 0.77, 0.63), (0.11, 0.14, 0.12), (0.145, 0.27, 0.195), (0.80, 0.64, 0.33)
    for band, title, words in (("menu", "TAGESKARTE", ("SUPPE", "WÜRSTEL", "GULASCH", "KNÖDEL", "STRUDEL", "TEE", "GLÜHWEIN")), ("courses", "KURSE", ("ANFÄNGER", "BOGEN", "SCHWUNG", "PARALLEL", "KINDER", "TOUREN"))):
        h, w = sheet.size(band)
        slate = aged(blank(h, w, (0.13, 0.145, 0.14), 0.75), rng, 0.6)
        chalk = chalk_list(rng, h, w, words, 0.27, 0.098, 15, 3.2)
        picture(slate, [(lettering(title, h, w, 30 if len(title) > 6 else 42, 6, y=0.13), (0.82, 0.80, 0.74)), (chalk, (0.80, 0.79, 0.74)), (frame_mask(h, w, 0, 13), (0.24, 0.16, 0.11))])
        sheet.put(band, slate)
    # What to do in an accident, as every hut had it by the door: three pictures of the distress signal and a line of text each.
    h, w = sheet.size("rescue")
    card = blank(h, w, (0.84, 0.80, 0.69), 0.7)
    marks = np.zeros((h, w), np.float32)
    for k in range(9):
        x0, y0 = round(w * (0.16 + 0.25 * (k % 3))), round(h * (0.27 + 0.20 * (k // 3)))
        marks[y0 : y0 + round(h * 0.035), x0 : x0 + round(w * (0.05 if k < 3 else 0.17 if k < 6 else 0.05))] = 1
        for line in (0.075, 0.105):
            marks[y0 + round(h * line) : y0 + round(h * line) + round(px(3)), x0 : x0 + round(w * 0.18)] = 0.55
    picture(card, [(lettering("NOTSIGNAL", h, w, 24, 5, y=0.12), (0.45, 0.07, 0.05)), (marks, (0.16, 0.15, 0.14)), (frame_mask(h, w, 6, 3), (0.45, 0.07, 0.05)),
                   (lettering("UNFALL MELDEN", h, w, 15, 3, y=0.90), (0.16, 0.15, 0.14))])
    sheet.put("rescue", aged(card, rng, 0.7))
    h, w = sheet.size("poster")
    sheet.put("poster", aged(ski_poster(rng, h, w), rng, 0.6))
    signboard(rng, sheet, "signRestaurant", "RESTAURANT", cream, dark, 92, 17)
    signboard(rng, sheet, "signSkiSchool", "SKISCHULE", green, (0.86, 0.81, 0.68), 92, 17)
    signboard(rng, sheet, "signFirstAid", "ERSTE HILFE", (0.84, 0.82, 0.76), (0.48, 0.07, 0.05), 84, 16)
    signboard(rng, sheet, "signGasthof", "GASTHOF", (0.10, 0.17, 0.13), gold, 96, 18, spacing=2.4)
    signboard(rng, sheet, "signKiosk", "KIOSK", cream, (0.45, 0.08, 0.06), 88, 17)
    signboard(rng, sheet, "signPump", "PUMPENHAUS", (0.80, 0.79, 0.74), (0.10, 0.10, 0.11), 56, 11)
    signboard(rng, sheet, "signMeeting", "SAMMELPLATZ", cream, dark, 62, 12)
    h, w = sheet.size("signParking")
    plate = enamel(rng, h, w, (0.075, 0.175, 0.40), 300, 0.10)
    sheet.put("signParking", picture(plate, [(frame_mask(h, w, 6, 5), (0.86, 0.85, 0.80)), (lettering("P", h, w, 118, 26), (0.86, 0.85, 0.80))]))
    return sheet.surface


def ski_poster(rng, height: int, width: int) -> Surface:
    """A tourist-office poster in four flat colours: a peak, a blue shadow, a skier's track. No place named."""
    from PIL import Image, ImageDraw

    image = Image.new("RGB", (width, height), (232, 196, 120))
    draw = ImageDraw.Draw(image)
    at = lambda *points: [(gx * width, gy * height) for gx, gy in points]  # noqa: E731
    draw.polygon(at((0, 0.62), (0.18, 0.40), (0.30, 0.50), (0.58, 0.12), (0.80, 0.44), (0.90, 0.36), (1, 0.48), (1, 1), (0, 1)), fill=(238, 236, 226))
    draw.polygon(at((0.58, 0.12), (0.80, 0.44), (0.90, 0.36), (1, 0.48), (1, 0.86), (0.72, 0.62), (0.63, 0.40), (0.66, 0.30)), fill=(72, 112, 160))
    draw.polygon(at((0.18, 0.40), (0.30, 0.50), (0.36, 0.62), (0.24, 0.58)), fill=(72, 112, 160))
    track = _curve([(0.60, 0.34), (0.44, 0.50), (0.62, 0.62), (0.36, 0.74), (0.52, 0.84)], 24)
    draw.line([(gx * width, gy * height) for gx, gy in track], fill=(168, 40, 32), width=max(2, round(px(5))), joint="curve")
    draw.rectangle((0, height * 0.86, width, height), fill=(168, 40, 32))
    s = blank(height, width, (1, 1, 1), 0.6)
    s.color = np.asarray(image, np.float32) / 255
    return picture(s, [(lettering("SKI", height, width, 40, 9, y=0.93), (0.93, 0.90, 0.80)), (frame_mask(height, width, 0, 6), (0.92, 0.90, 0.82))])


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
    sheet.put("slat0", timber(old[2], rng, *sheet.size("slat0"), (0.53, 0.385, 0.25), 0.95, 1.0, 0.5, crop=280))
    sheet.put("slat1", timber(old[0], rng, *sheet.size("slat1"), (0.48, 0.35, 0.235), 0.95, 1.0, 0.5, crop=280))
    h, w = sheet.size("concrete")
    slab = fit(scan("concrete_wall_008"), h, w, 200)
    regrade(slab, (0.50, 0.485, 0.45), 1.15, 0.6, flatten=px(200))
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
    regrade(s, tone, 1.0 - 0.75 * opaque, 1.0, flatten=px(120))
    streak = value_noise(width, 300, rng, stretch=(46, 1), rows=height).astype(np.float32)
    s.color = np.clip(s.color * (1 + (0.42 * (streak - 0.5)) * (1 - 0.85 * opaque))[..., None], 0, 1)
    fine = value_noise(width, 1000, rng, stretch=(110, 1), rows=height).astype(np.float32)
    scratch = np.clip((fine - (1.0 - scratches)) * 12, 0, 1) * np.clip(noise(height, width, 6, rng, 4) * 2.2 - 0.6, 0, 1)
    y = np.minimum(np.arange(height), np.arange(height)[::-1])[:, None].astype(np.float32)
    worn = np.clip((1.1 - y / 12.0) + (noise(height, width, 30, rng, 4) - 0.5) * 2.4 - 0.4, 0, 1)
    bare = np.clip(np.maximum(scratch * 0.8, worn), 0, 1)
    s.color = s.color * (1 - bare[..., None]) + np.array([0.50, 0.385, 0.26], np.float32) * (0.7 + 0.5 * streak)[..., None] * bare[..., None]
    s.rough = np.clip(0.22 + 0.10 * noise(height, width, 14, rng, 4) + 0.5 * bare, 0.12, 1)
    s.metal[:] = 0
    s.slope = s.slope * 0.25 + gradient(-0.00025 * bare, working_pixel())
    s.ao[:] = 1
    return s


def bamboo(rng, height, width) -> Surface:
    s = blank(height, width, (0.66, 0.50, 0.27), 0.38)
    streak = value_noise(width, 260, rng, stretch=(40, 1), rows=height).astype(np.float32)
    s.color = np.clip(s.color * (0.80 + 0.4 * streak)[..., None] * (0.85 + 0.3 * noise(height, width, 9, rng))[..., None], 0, 1)
    x = np.arange(width, dtype=np.float32)[None, :] / width
    ring = np.exp(-((((x * 9) % 1.0) - 0.5) / 0.022) ** 2)  # a node every 22 cm
    s.color = s.color * (1 - 0.45 * ring[..., None])
    s.slope = gradient(0.0018 * np.broadcast_to(ring, (height, width)), working_pixel())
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
    "TrimVillage": (trim_village, 25),
    "TrimLift": (trim_lift, 23),
    "TrimSki": (trim_ski, 24),
}


def bake(name: str, stage: Path) -> list[str]:
    """Write one set's three maps and their import settings into `stage`; returns the file names."""
    build, seed = SETS[name]
    _loaded.clear()  # a scan takes half a gigabyte in memory
    s = build(np.random.default_rng(seed))
    n = np.stack([-s.slope[..., 0], -s.slope[..., 1], np.ones(s.shape, np.float32)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    small = s.resized(s.shape[0] // ORM_DIVISOR, s.shape[1] // ORM_DIVISOR)
    maps = {"Color": s.color, "Normal": n * 0.5 + 0.5, "ORM": np.stack([small.ao, small.rough, small.metal], -1)}
    names = []
    for kind, pixels in maps.items():
        file = f"{name}{kind}.png"
        write_png(stage / file, pixels, best_filter=True)
        (stage / (file + ".oloimport")).write_text(import_settings(kind), encoding="utf-8", newline="\n")
        names += [file, file + ".oloimport"]
    return names
