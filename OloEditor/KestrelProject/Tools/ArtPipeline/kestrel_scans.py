"""KESTREL's scan-based surfaces: CC0 photogrammetry turned into tiling sets and trim sheets (#2147).

The sets in kestrel_materials.py are synthesised from noise, which reads as painted plastic close
up. These are built from Poly Haven scans (https://polyhaven.com, CC0-1.0): real boards, enamel,
stone and render, cut, regraded and composed into the few sets the 1950s resort needs.
`build_scans.py` runs it (any Python 3.10+ with numpy, scipy and Pillow; no Blender).

Two kinds of set come out, both <Name>Color/Normal/ORM.png with the conventions of
kestrel_materials.py:

- A tile (RubbleStone, GravelYard, SnowSettled) repeats in both directions; LimeRender and BoardWall only along a wall, their height being
  one storey; ShingleRoof is twelve independent courses.
- A trim sheet (TrimTimber, TrimJoinery, TrimVillage, TrimLift, TrimSki) is a stack of horizontal bands, each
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
    """Rows [y0, y1) of the sheet, in layout units from the top. `cell` = (x0, x1): used once, not tiled.

    `whole`: one painted member. A face takes the band's full height whatever its own width, so the wear painted along the
    band's edges lands on the member's edges, and it starts at the band's left end, where the paint is worn as at a board's foot.
    """

    y0: int
    y1: int
    cell: tuple[int, int] | None = None
    whole: bool = False

    @property
    def metres(self) -> float:
        return (self.y1 - self.y0) / PIXELS_PER_METRE


def _stack(*bands: tuple[str, int], whole: tuple[str, ...] = ()) -> dict[str, Band]:
    out, y = {}, 0
    for name, height in bands:
        out[name] = Band(y, y + height, whole=name in whole)
        y += height
    if y > SHEET:
        raise ValueError(f"bands take {y} rows, the sheet has {SHEET}")
    return out


TRIMS: dict[str, dict[str, Band]] = {
    # Weathered larch and spruce, for every board, beam and rafter of a building or a platform.
    "TrimTimber": _stack(
        ("dark0", 128), ("dark1", 128), ("dark2", 128), ("grey0", 128), ("grey1", 128), ("brown0", 128), ("hewn", 160), ("end", 96)
    ),
    # Painted joinery, ironwork, the broken rock of single stones, and the few pictures a facade carries.
    "TrimJoinery": {
        **_stack(("green0", 64), ("green1", 64), ("rock", 128), ("cream", 32), ("creamWorn", 32), ("stain", 64), ("iron", 64), ("zinc", 64), ("red", 32), ("brass", 32), ("white", 64),
                 whole=("green0", "green1", "cream", "creamWorn", "stain")),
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
        **_stack(("red0", 96), ("red1", 96), ("oxblood", 64), ("copper", 64), ("awning", 48), ("rust", 48), ("fresco", 64), whole=("red0", "red1", "oxblood")),
        "clock": Band(480, 672, (0, 192)),
        "linen": Band(480, 672, (192, 256)),
        "check": Band(672, 736, (0, 256)),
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
    # What one sees through a window: six rooms with their curtains, and what is painted on an inn's wall.
    "TrimWindow": {
        "room0": Band(0, 400, (0, 341)),
        "room1": Band(0, 400, (341, 682)),
        "room2": Band(0, 400, (682, 1023)),
        "room3": Band(400, 800, (0, 341)),
        "room4": Band(400, 800, (341, 682)),
        "room5": Band(400, 800, (682, 1023)),
        "innName": Band(800, 928, (0, 1024)),
        "garland": Band(928, 1024),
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
        # A surface that repeats cannot lean on average, yet some scans' maps do (gravel_ground_01 by 28 degrees), and then half of
        # all sun directions leave it dark.
        slope -= slope.mean((0, 1))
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


def open_to_the_sky(ao: np.ndarray) -> np.ndarray:
    """A strip's occlusion with its open surface at 1; joints, grain and hollows stay darker than it by the same share.

    A scan's occlusion and a painter's shading say how deep a place lies against the strip's own surface, not how much of the
    sky that surface sees: flat painted boards came out at 0.78. An engine takes it off all light from the sky, Blender ignores it,
    so every door, sign and lamp was 10 to 25 % too dark in the game's shade and in no render (#2215).
    """
    open_level = float(np.percentile(ao, 80))
    return ao if open_level >= 0.995 else np.clip(ao / max(open_level, 0.05), 0, 1)


def sky_seen(slope: np.ndarray, width: float, height: float, at: int = 1024) -> np.ndarray:
    """Occlusion of a tiling relief of `width` by `height` metres: the share of the sky each point sees, from its own slopes.

    For a surface that is nearly flat. A scan's occlusion map is stretched to be visible: that of a plaster with 6 mm of relief
    says 0.65 where the wall sees 0.99 of the sky, and an engine takes that share off all light from the sky.
    """
    from PIL import Image

    rows, columns = slope.shape[:2]
    sx, sy = (np.asarray(Image.fromarray(slope[..., k].astype(np.float32)).resize((at, at), Image.BOX), np.float64) for k in (0, 1))
    # The height field with these slopes, as a sum of waves; image rows run downward.
    u = 2j * np.pi * np.fft.fftfreq(at, width / at)[None]
    v = -2j * np.pi * np.fft.fftfreq(at, height / at)[:, None]
    power = np.abs(u) ** 2 + np.abs(v) ** 2
    power[0, 0] = 1
    waves = (np.conj(u) * np.fft.fft2(sx) + np.conj(v) * np.fft.fft2(sy)) / power
    waves[0, 0] = 0
    z = np.fft.ifft2(waves).real
    seen, directions = np.zeros_like(z), 12
    for k in range(directions):
        angle = 2 * np.pi * k / directions
        horizon = np.zeros_like(z)
        for reach in (1, 1.5, 2, 3, 4, 6, 8, 12, 17, 24, 34, 48, 68, 96):
            dx, dy = round(reach * np.cos(angle)), round(reach * np.sin(angle) * width / height)
            if dx or dy:
                horizon = np.maximum(horizon, (np.roll(z, (-dy, -dx), (0, 1)) - z) / np.hypot(dx * width / at, dy * height / at))
        seen += 1 / (1 + horizon**2)
    seen = (seen / directions).astype(np.float32)
    return np.clip(np.asarray(Image.fromarray(seen).resize((columns, rows), Image.BILINEAR)), 0, 1)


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


def lettering(text: str, height: int, width: int, cap: float, weight: float, y: float = 0.5, spacing=1.9, left: float | None = None, hand=None) -> np.ndarray:
    """An anti-aliased mask of `text`, centred across `width`, cap height px(`cap`), stroke px(`weight`), at `y` of the height.

    `left` starts it at that part of the width instead. `hand` (a generator) writes it freely: no two letters stand alike."""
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
    slant, drift = (0.0, 0.0) if hand is None else (hand.uniform(0.11, 0.15), hand.uniform(-0.018, 0.018))
    for glyph, advance in zip(text, widths):
        if glyph == " ":
            x += (4.0 - 1.2 + spacing) * unit
            continue
        tall, lean, hop = (1.0, 0.0, 0.0) if hand is None else (hand.uniform(0.95, 1.05), slant + hand.uniform(-0.02, 0.02), drift * (x / unit) + hand.uniform(-0.14, 0.14))
        for stroke in GLYPHS[glyph]:
            shake = [(0.0, 0.0) if hand is None else hand.uniform(-0.045, 0.045, 2) for _ in range(len(_rounded(stroke)))]
            points = [((x + (gx + lean * gy + jx) * unit) * k, (base - (gy * tall + hop + jy) * unit) * k) for (gx, gy), (jx, jy) in zip(_rounded(stroke), shake)]
            draw.line(points, fill=255, width=round(weight * k * (1.0 if hand is None else hand.uniform(0.88, 1.12))), joint="curve")
            for gx, gy in points:
                draw.ellipse((gx - r * k, gy - r * k, gx + r * k, gy + r * k), fill=255)
        x += (advance + spacing) * unit
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


# --- tiles --------------------------------------------------------------------------------------


def unscratched(s: Surface) -> Surface:
    """The grey boards were a floor: pale scuffs run across their grain. Grain is even along a board, so whatever is brighter than
    its own fibre a hand's breadth on is a scuff."""
    from scipy.ndimage import gaussian_filter1d

    tone = luma(s.color)
    fibre = gaussian_filter1d(tone, 40, axis=1, mode="wrap")
    excess = np.clip(tone - fibre * 1.10, 0, None)
    s.color = np.clip(s.color * ((tone - 0.88 * excess) / np.maximum(tone, 1e-3))[..., None], 0, 1).astype(np.float32)
    return s


def _boards(asset: str, edges: list[tuple[int, int]]) -> list[Surface]:
    """The boards of a planked scan between their joints, each turned so its length runs along U."""
    s = scan(asset)
    boards = [s.columns(a, b).turned() for a, b in edges]
    if asset == "wood_planks_grey":  # its cross-head screws are fifty years too young: grain from further along covers them
        x = np.arange(boards[0].shape[1], dtype=np.float32)[None, :]
        cover = np.clip((140 - np.abs(x - 614)) / 50, 0, 1)
        boards = [unscratched(mix(b, b.rolled(-840), np.broadcast_to(cover, b.shape))) for b in boards]
    return boards


# Joint positions measured in the 4096-pixel scans (dark columns of the mean), clear of the joint.
OLD = [(694, 1256), (1312, 1840), (1896, 2416), (3058, 3568)]
GREY = [(36, 788), (844, 1606), (1662, 2428), (2484, 3250)]
WORN = [(446, 808), (1690, 2070), (2274, 2572), (2624, 2976), (3150, 3540)]


def rubble_stone(rng) -> Surface:
    """Fieldstone in lime mortar: rounded stones that stand out of deep joints, some cool, some warm, moss where water stays."""
    s = scan("stone_wall")
    shade = np.clip(s.ao, 0, 1)
    # Alpine gneiss is cooler and darker than the scan's limestone; what differs from stone to stone stays.
    regrade(s, (0.44, 0.42, 0.385), contrast=1.05, saturation=0.85, flatten=900)
    deep = np.clip((0.80 - shade) * 2.2, 0, 1)  # the joints
    mortar = np.array([0.395, 0.370, 0.325], np.float32) * (0.75 + 0.5 * noise(4096, 4096, 120, rng, 4))[..., None]
    s.color = s.color * (1 - 0.55 * deep[..., None]) + mortar * (0.36 * deep)[..., None]
    fleck = np.clip((noise(4096, 4096, 46, rng, 5) - 0.63) * 8, 0, 1) * np.clip(noise(4096, 4096, 5, rng, 3) * 3 - 1.2, 0, 1) * (1 - deep)
    s.color = s.color * (1 - 0.5 * fleck[..., None]) + np.array([0.60, 0.60, 0.53], np.float32) * (0.5 * fleck[..., None])  # lichen
    s.slope = np.clip(s.slope * 1.25, -2.0, 2.0)
    s.ao = np.clip(shade**1.15, 0.15, 1)
    s.rough = np.clip(s.rough, 0.66, 1)
    s.metal[:] = 0
    return s.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


def gravel_yard(rng) -> Surface:
    """Rolled gravel with earth in it, 3 m a side: a yard that wheels have pressed flat."""
    s = scan("gravel_ground_01")
    regrade(s, (0.485, 0.462, 0.415), contrast=1.12, saturation=0.62, flatten=1100)
    s.slope = np.clip(s.slope * 1.15, -2.0, 2.0)
    s.ao = sky_seen(s.slope, 3.0, 3.0)
    s.rough = np.clip(s.rough, 0.72, 1)
    s.metal[:] = 0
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
    up = 1 - (np.arange(size, dtype=np.float32) / size)[:, None]  # 0 at the foot, 1 under the eaves
    broad = noise(size, size, 5, rng, 5)
    fine = noise(size, size, 40, rng, 4)
    splash = np.clip((0.20 + 0.22 * (broad - 0.5) - up) * 6, 0, 1) * (0.40 + 0.60 * fine)
    streaks = value_noise(size, 110, rng, stretch=(1, 26)).astype(np.float32) * value_noise(size, 28, rng, stretch=(1, 7)).astype(np.float32)
    # Run-off begins under the eave (V = 1), or under a sill that a wall maps there, and dries up within a metre. Below 0.70 there is none.
    drips = np.clip((streaks - 0.30) * 2.6, 0, 1) * np.clip((up - 0.70) / 0.30, 0, 1) ** 1.3
    k = (0.50 * splash)[..., None]
    s.color = s.color * (1 - k) + np.array([0.36, 0.335, 0.275], np.float32) * k
    k = (0.52 * blur(drips, px(2.0)))[..., None]
    s.color = s.color * (1 - k) + np.array([0.47, 0.435, 0.37], np.float32) * k
    s.color *= (0.925 + 0.15 * broad)[..., None]
    # Where the wall was mended, another mason's lime: a little greyer and trowelled smoother.
    mended = np.clip((noise(size, size, 3, rng, 4) - 0.615) * 26, 0, 1)
    s.color = s.color * (1 - 0.55 * mended[..., None]) + (s.color.reshape(-1, 3).mean(0) * np.array([0.93, 0.945, 0.965], np.float32)) * (0.55 * mended[..., None])
    # Hand-trowelled unevenness, broad enough to catch a low sun.
    hand = 0.010 * noise(size, size, 7, rng, 4)
    # The last coat was thrown with the trowel: grains of 3 to 8 mm that a low sun picks out one by one.
    grain = np.clip(noise(size, size, 300, rng, 3) - 0.40, 0, 1)
    hand = hand + 0.0050 * grain * grain + 0.0009 * noise(size, size, 760, rng, 2)
    s.color *= (0.985 + 0.05 * grain)[..., None]
    s.slope = s.slope * 0.8 + np.stack([gradient(hand, 2.0 / size)[..., 0], gradient(hand, 3.0 / size)[..., 1]], -1)
    s.ao = sky_seen(s.slope, 2.0, 3.0)
    s.rough = np.clip(0.86 + 0.08 * fine, 0, 1)
    s.metal[:] = 0
    return s.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


SHINGLE_ROWS = 12  # courses in the ShingleRoof tile, 20 cm each
SHINGLE_DAMP = 3  # the lowest of them: dark, with moss in the joints, for the eave and for shade


def shingle_roof(rng) -> Surface:
    """Split larch shingles in courses, each its own piece of board: no two as wide, as long or as flat.

    The rows of the tile are independent: a roof takes any row for any course (kestrel_alpine_kit.shingles), the last
    SHINGLE_DAMP of them only near the eave. In each row the lower ends are ragged, and what shows between and below them is
    the shadowed course underneath.
    """
    size, metres = 2048 * MAP_SCALE, 2.4
    pixel = metres / size
    grey, worn = _boards("wood_planks_grey", GREY), _boards("wood_planks_dirt", WORN[1:])
    silver = [regrade(b, tone, 1.25, 0.55, flatten=300) for b, tone in zip(grey, ((0.53, 0.510, 0.480), (0.485, 0.47, 0.445), (0.57, 0.55, 0.515), (0.44, 0.425, 0.40)))]
    brown = [regrade(b, tone, 1.2, 0.45, flatten=160) for b, tone in zip(worn, ((0.42, 0.365, 0.31), (0.38, 0.33, 0.28), (0.45, 0.395, 0.335), (0.33, 0.29, 0.25)))]
    fresh = regrade(worn[2].copy(), (0.46, 0.345, 0.235), 0.9, 0.7, flatten=160)
    out = blank(size, size)
    height = np.zeros((size, size), np.float32)
    course = size / SHINGLE_ROWS

    def patch(board: Surface, tall: int, width: int) -> Surface:
        """A piece of a board with its grain down the slope, at the board's real scale."""
        bh, bw = board.shape
        across = int(rng.integers(0, max(1, bh - width)))
        rows = np.arange(across, across + width) % bh
        columns = (np.arange(tall) + int(rng.integers(bw))) % bw
        cut = Surface(*(x[rows][:, columns] for x in (board.color, board.slope, board.ao, board.rough, board.metal)))
        return cut.turned()

    for r in range(SHINGLE_ROWS):
        y0, y1 = round(r * course), round((r + 1) * course)
        tall = y1 - y0
        damp = r >= SHINGLE_ROWS - SHINGLE_DAMP
        # What lies under this course: the next one's upper part, in shadow.
        under = patch(brown[r % 4], tall, size)
        out.color[y0:y1], out.slope[y0:y1], out.rough[y0:y1] = under.color * 0.46, under.slope * 0.6, 0.95
        out.ao[y0:y1] = 0.35
        down = np.arange(tall, dtype=np.float32)[:, None]
        x = int(rng.integers(0, size))
        end = x + size
        while x < end:
            width = int(np.clip(rng.lognormal(math.log(0.112), 0.38), 0.05, 0.23) / pixel)
            if end - (x + width) < 0.05 / pixel:
                width = end - x
            gap = int(rng.choice((0.001, 0.002, 0.003, 0.005, 0.009)) / pixel)
            x += width
            if rng.random() < 0.012 and width < 0.15 / pixel:
                continue  # lost to a storm: the course below shows
            w = max(8, width - gap)
            roll = rng.random()
            source = fresh if roll > 0.985 else brown[int(rng.integers(4))] if roll > (0.20 if damp else 0.70) else silver[int(rng.integers(4))]
            piece = patch(source, tall, w)
            u = np.linspace(-0.5, 0.5, w, dtype=np.float32)[None, :]
            # The lower end: a little short or long, off square, and broken along its fibres.
            short = abs(rng.normal(0, 0.008)) + (0.026 * rng.random() if rng.random() < 0.22 else 0)
            fibres = np.repeat(rng.random(w // 3 + 2), 3)[:w].astype(np.float32) * 0.0035 + np.interp(np.arange(w), np.linspace(0, w, 7), rng.random(7)).astype(np.float32) * 0.010
            edge = short + rng.normal(0, 0.05) * u[0] * w * pixel + fibres
            if rng.random() < 0.16:  # a corner has split off
                corner = u[0] * (1 if rng.random() < 0.5 else -1) + 0.5
                edge = edge + np.clip(1 - corner / rng.uniform(0.15, 0.4), 0, 1) ** 0.5 * rng.uniform(0.015, 0.05)
            edge = np.clip(edge, 0, 0.08)[None, :] / pixel
            solid = np.clip((tall - edge - down) / px(1.6), 0, 1)
            side = np.clip(np.minimum(np.arange(w), np.arange(w)[::-1]) / px(1.4), 0, 1).astype(np.float32)[None, :]
            solid = solid * side
            v = down / tall
            # Splitting follows the fibre: long ridges, some of them torn deep, on a plank that is never quite flat.
            ridge = value_noise(size, 900, rng, rows=1)[0, :w] * 0.6 + value_noise(size, 330, rng, rows=1)[0, :w] * 0.4
            drift = (np.interp(down[:, 0], np.linspace(0, tall, 5), rng.normal(0, px(5), 5))).astype(int)
            where = (np.arange(w)[None, :] + drift[:, None]) % w
            split = ridge.astype(np.float32)[where]
            tear = np.clip((split - 0.66) * 5, 0, 1)
            tilt, cup, bow = rng.normal(0, 0.030), rng.normal(0.0, 0.018), rng.uniform(0.0, 0.010)
            relief = (0.0022 * split - 0.0030 * tear + tilt * u * w * pixel + cup * (4 * u**2) * w * pixel + bow * v**2) * solid
            relief = relief + (0.004 + 0.011 * v) * solid
            tone = 1 + rng.normal(0, 0.13)
            sheltered = np.clip(1.25 - v * 2.6, 0, 1)  # under the course above the wood stays brown and dark
            shade = np.clip(0.40 + v * 4.2, 0, 1)
            c = piece.color * (1 - 0.35 * sheltered[..., None]) + np.array([0.21, 0.165, 0.13], np.float32) * (0.35 * sheltered[..., None])
            wet = np.clip(1 - (tall - edge - down) / px(16), 0, 1) ** 2  # water stands at the lower end
            c = c * (tone * shade * (1 - 0.45 * tear) * (1 - 0.42 * wet) * (0.90 + 0.22 * split))[..., None]
            if rng.random() < 0.12:  # a nail's rust, run down the grain
                run = np.exp(-(((np.arange(w) - w * rng.uniform(0.25, 0.75)) / px(rng.uniform(4, 9))) ** 2)).astype(np.float32)[None, :] * np.clip((v - 0.15) * 3, 0, 1)
                c = c * (1 - 0.5 * run[..., None]) + np.array([0.17, 0.095, 0.06], np.float32) * (0.5 * run[..., None])
            columns = np.arange(x - width, x - width + w) % size
            k = solid[..., None]
            out.color[y0:y1, columns] = out.color[y0:y1, columns] * (1 - k) + np.clip(c, 0.01, 1) * k
            out.slope[y0:y1, columns] = out.slope[y0:y1, columns] * (1 - k) + piece.slope * 0.8 * k
            out.ao[y0:y1, columns] = out.ao[y0:y1, columns] * (1 - solid) + piece.ao * np.clip(0.45 + v * 3.2, 0, 1) * (1 - 0.4 * tear) * solid
            out.rough[y0:y1, columns] = out.rough[y0:y1, columns] * (1 - solid) + np.clip(piece.rough + 0.1, 0.7, 1) * solid
            height[y0:y1, columns] = relief
        if damp:
            moss = np.clip((noise(tall, size, 26, rng, 5) - 0.46) * 6, 0, 1) * np.clip(1.15 - 1.4 * np.abs(v - 0.75), 0, 1)
            low = np.clip(1 - height[y0:y1] / 0.012, 0, 1) * 0.6 + 0.4
            t = (moss * low * (0.75, 0.55, 0.9)[r % 3])[..., None]
            tuft = noise(tall, size, 420, rng, 3)[..., None]
            out.color[y0:y1] = out.color[y0:y1] * 0.78 * (1 - t) + (np.array([0.205, 0.225, 0.095], np.float32) * (0.45 + 1.1 * tuft)) * t
            height[y0:y1] += 0.004 * t[..., 0] * tuft[..., 0]
        else:  # pale crusts of lichen on the sunny courses
            crust = np.clip((noise(tall, size, 90, rng, 4) - 0.66) * 9, 0, 1) * np.clip(noise(tall, size, 7, rng, 3) * 3 - 1.3, 0, 1) * np.clip((height[y0:y1] - 0.004) / 0.003, 0, 1)
            out.color[y0:y1] = out.color[y0:y1] * (1 - 0.45 * crust[..., None]) + np.array([0.50, 0.50, 0.44], np.float32) * (0.45 * crust[..., None])
    out.slope = out.slope + np.clip(gradient(blur(height, px(0.7)), pixel), -2.4, 2.4)
    out.metal[:] = 0
    # Broad weathering over whole areas of roof, so the tile does not read as confetti.
    broad = noise(size, size, 3, rng, 4)
    out.color = np.clip(out.color * (0.88 + 0.24 * broad)[..., None], 0, 1)
    return out.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


WALL_BOARDS = 8  # upright boards across the BoardWall tile, 25 cm each
WALL_STOREY = 3.0  # metres its V spans, foot to eaves


def board_wall(rng) -> Surface:
    """Eight upright larch boards, V running once from the foot of a wall to its eaves, so the weather lies where it reaches:
    burnt brown under the roof, silver lower down, dark and a little green where the ground splashes."""
    size = 2048 * MAP_SCALE
    grey = _boards("wood_planks_grey", GREY)
    column = size // WALL_BOARDS
    pieces = []
    up = 1 - (np.arange(size, dtype=np.float32) + 0.5)[:, None] / size  # 0 at the foot
    rows = np.arange(size)
    for k in range(WALL_BOARDS):
        # 3 m of board from two scans of 1.5 m, one running into the other over a hand's length.
        halves = []
        for source in (grey[k % 4], grey[(k + 2 + k // 4) % 4]):
            g = source
            if rng.random() < 0.5:
                g = Surface(g.color[::-1], g.slope[::-1] * np.array([1, -1], np.float32), g.ao[::-1], g.rough[::-1], g.metal[::-1])
            bh, bw = g.shape
            take = round(0.25 * bw / 1.5)
            g = g.rows((bh - take) // 2, (bh - take) // 2 + take).rolled(int(rng.integers(bw))).turned().resized(size // 2, column)
            regrade(g, (0.42, 0.40, 0.37), 1.2, 0.35, flatten=px(170))
            halves.append(Surface(*(x[rows % (size // 2)] for x in (g.color, g.slope, g.ao, g.rough, g.metal))))
        seam = np.clip((np.abs((up * 2 + 0.03 * rng.normal()) % 2 - 1) - 0.5) * 9 + 0.5, 0, 1)
        pieces.append(mix(halves[0], halves[1], np.broadcast_to(seam, (size, column))))
    out = Surface(*(np.concatenate([getattr(p, name) for p in pieces], 1) for name in ("color", "slope", "ao", "rough", "metal")))
    grain = luma(out.color) / 0.40
    board = np.repeat(rng.normal(0, 1, WALL_BOARDS), column)[None, :].astype(np.float32)
    streak = fbm(size, 150, rng, octaves=4, stretch=(1, 24)).astype(np.float32)
    broad = noise(size, size, 6, rng, 5)
    # How far each fibre has silvered: from the foot upwards, in tongues that follow the grain, further on some boards.
    silver = np.clip(1.30 - up * 1.75 + 0.95 * (streak - 0.5) + 0.35 * (broad - 0.5) + 0.07 * board, 0, 1)
    silver = silver * silver * (3 - 2 * silver) * 0.80
    warm = np.array([0.335, 0.232, 0.158], np.float32) * (1 + 0.045 * board)[..., None]
    ash = np.array([0.405, 0.372, 0.330], np.float32) * (1 + 0.03 * board)[..., None]
    out.color = (warm * (1 - silver[..., None]) + ash * silver[..., None]) * np.clip(1 + (grain - 1) * 1.15, 0.25, 1.7)[..., None]
    # Water that ran down from the eave, and what the ground throws up.
    runs = np.clip((value_noise(size, 210, rng, stretch=(1, 40)).astype(np.float32) - 0.70) * 5, 0, 1) * np.clip(1.2 - up * 1.1, 0, 1)
    splash = np.clip((0.115 + 0.10 * (streak - 0.5) + 0.05 * (broad - 0.5) - up) * 11, 0, 1)
    out.color = out.color * (1 - 0.30 * runs - 0.42 * splash)[..., None] + np.array([0.075, 0.085, 0.045], np.float32) * (0.30 * splash * noise(size, size, 30, rng, 4))[..., None]
    # A few small, sound knots, dark in the middle with the grain drawn round them.
    y, x = np.arange(size, dtype=np.float32)[:, None], np.arange(size, dtype=np.float32)[None, :]
    for k in range(WALL_BOARDS):
        for _ in range(int(rng.integers(1, 4))):
            cx, cy, r = (k + rng.uniform(0.25, 0.75)) * column, rng.uniform(0.04, 0.96) * size, px(rng.uniform(5, 10))
            x0, x1, y0, y1 = int(max(0, cx - 5 * r)), int(cx + 5 * r), int(max(0, cy - 9 * r)), int(cy + 9 * r)
            d = np.hypot((x[:, x0:x1] - cx) / r, (y[y0:y1] - cy) / (r * 1.5))
            knot, ring = np.clip(1.35 - d, 0, 1), np.exp(-(((d - 1.6) / 0.35) ** 2)) * 0.5 + np.exp(-(((d - 2.6) / 0.45) ** 2)) * 0.25
            here = out.color[y0:y1, x0:x1]
            here *= (1 - 0.55 * knot - 0.35 * ring)[..., None]
            out.slope[y0:y1, x0:x1] += np.clip(gradient(0.0012 * knot.astype(np.float32), 2.0 / size), -0.5, 0.5)
    # Nail heads where the rails run behind, with their rust below.
    for level in (0.10, 0.45, 0.80):
        for k in range(WALL_BOARDS):
            for side in (0.24, 0.76):
                cx, cy = (k + side + rng.uniform(-0.03, 0.03)) * column, (1 - level + rng.uniform(-0.004, 0.004)) * size
                r = px(2.6)
                x0, x1, y0, y1 = int(cx - 5 * r), int(cx + 5 * r), int(max(0, cy - 3 * r)), int(min(size, cy + 40 * r))
                across, below = (x[:, x0:x1] - cx) / r, (y[y0:y1] - cy) / r
                head = np.clip(2.2 - 2 * np.hypot(across, below * 0.67), 0, 1)
                rust = np.exp(-((across / 1.3) ** 2)) * np.clip(1 - below / 34, 0, 1) * (below > 0) * 0.5 * rng.uniform(0.3, 1.0)
                here = out.color[y0:y1, x0:x1]
                here *= (1 - 0.75 * head - 0.4 * rust)[..., None]
                here += np.array([0.10, 0.05, 0.03], np.float32) * (0.5 * rust)[..., None]
    out.color = np.clip(out.color, 0.01, 1).astype(np.float32)
    # Each board's arris: worn, and a shade darker in the joint.
    edge = np.minimum(np.arange(size) % column, column - 1 - np.arange(size) % column).astype(np.float32)[None, :]
    joint = np.clip(1 - edge / px(5), 0, 1)
    out.color *= (1 - 0.35 * joint)[..., None]
    out.ao = np.clip(out.ao, 0.6, 1) * (1 - 0.3 * joint)
    out.slope = np.clip(out.slope * 0.85, -1.6, 1.6)
    out.rough = np.clip(0.74 + 0.14 * silver + 0.06 * (1 - grain), 0.6, 1).astype(np.float32)
    out.metal = np.zeros_like(out.rough)
    return out.resized(1024 * MAP_SCALE, 1024 * MAP_SCALE)


def snow_settled(rng) -> Surface:
    """Snow that has lain for days, 2 m a side: soft hollows, a crust broken into crumbs, and grains one can see from a metre."""
    s = scan("snow_02").resized(2048, 2048)
    n = 2048
    # Grass stalks pierce the scanned snow; their dents would repeat across every roof. Fill them in.
    tone = luma(s.color)
    stalks = np.clip(blur((tone < blur(tone, 60) - 0.05).astype(np.float32), 26) * 14, 0, 1)
    hollows = 0.012 * noise(n, n, 14, rng, 5) + 0.030 * noise(n, n, 4, rng, 3)
    # Crumbs of 5 to 20 mm lie in patches; between them the crust is smooth.
    crumbs = np.clip(noise(n, n, 150, rng, 2) - 0.50, 0, 1) * np.clip((noise(n, n, 7, rng, 3) - 0.42) * 5, 0, 1)
    grain = rng.normal(0, 1, (n, n)).astype(np.float32)
    grain = grain - blur(grain, 2.2)
    grain = 0.6 * grain + 0.9 * blur(grain, 0.8)
    height = hollows + 0.0062 * crumbs + 0.00040 * grain
    s.slope = s.slope * (1 - stalks[..., None]) * 0.8 + gradient(height, 2.0 / n)
    fine = np.clip(tone / np.maximum(blur(tone, 60), 0.05), 0.9, 1.08) * (1 - stalks) + stalks
    lit = 1 + (fine - 1) * 0.40 + 0.020 * grain + 0.03 * (crumbs - crumbs.mean())
    s.color = np.clip(np.array([0.915, 0.930, 0.950], np.float32) * lit[..., None], 0, 0.975).astype(np.float32)
    s.slope = np.clip(s.slope, -0.9, 0.9) * 0.8
    s.ao = sky_seen(s.slope, 2.0, 2.0)
    # Most of it is dull; here and there a crystal lies flat and flashes.
    s.rough = np.clip(0.70 + 0.10 * noise(n, n, 60, rng, 3) - 0.42 * (grain > 2.6), 0.2, 1).astype(np.float32)
    s.metal[:] = 0
    return s


# --- trim sheets --------------------------------------------------------------------------------


class Sheet:
    def __init__(self, name: str, rng):
        self.name, self.layout, self.rng = name, TRIMS[name], rng
        self.surface = blank(SHEET * MAP_SCALE, SHEET * MAP_SCALE)

    def put(self, band: str, s: Surface) -> None:
        s = Surface(s.color, s.slope, open_to_the_sky(s.ao), s.rough, s.metal)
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
    # Years outside: the shine is gone and a white bloom lies on it.
    s.rough = np.clip(s.rough + 0.14 + 0.12 * (spangle - 0.5), 0.2, 1)
    s.metal = np.clip(s.metal * 0.72, 0.3, 1)
    return s


def steel_paint(rng, height, width, color, offset, wear: float, rust=(0.150, 0.072, 0.040)) -> Surface:
    """Brush paint on lift steelwork after some winters: chalky where the sun stood on it, a film of grease and soot, and few small chips
    that go down to dark rust with a stain round them. `enamel` scatters large orange chips evenly, which reads as stickers up close."""
    s = fit(scan("green_metal_rust"), height, width, offset)
    c = s.color
    paint = 1 - np.clip((c[..., 0] - c[..., 1] + 0.015) / 0.05, 0, 1)
    detail = luma(c) / np.maximum(blur(luma(c), px(60)), 0.05)
    detail = detail * paint + (1 - paint)  # the scan's own rust is not wanted
    tone = np.asarray(color, np.float32)
    chalk, film = noise(height, width, 5, rng, 5), noise(height, width, 13, rng, 5)
    painted = tone * np.clip(1 + (detail - 1) * 0.7, 0.80, 1.16)[..., None] * (0.90 + 0.20 * chalk)[..., None]
    dull = np.clip((film - 0.50) * 3.0, 0, 1)
    painted = painted * (1 - 0.30 * dull[..., None]) + np.array([0.155, 0.140, 0.120], np.float32) * (0.30 * dull[..., None])
    ragged = noise(height, width, 150, rng, 5) + 0.60 * noise(height, width, 9, rng, 3)
    chip = np.clip((ragged - np.quantile(ragged, 1 - 0.045 * wear)) * 26, 0, 1)
    stain = np.clip(blur(chip, px(9)) * 2.2, 0, 1) * (1 - chip)
    rusty = np.asarray(rust, np.float32) * (0.55 + 0.9 * noise(height, width, 170, rng, 3))[..., None]
    s.color = painted * (1 - 0.42 * stain[..., None]) + np.asarray(rust, np.float32) * 1.25 * (0.42 * stain[..., None])
    s.color = s.color * (1 - chip[..., None]) + rusty * chip[..., None]
    s.slope = s.slope * 0.45 + gradient(-0.00035 * blur(chip, px(0.8)), working_pixel())
    s.rough = np.clip(0.40 + 0.14 * chalk + 0.18 * dull + 0.35 * chip, 0.2, 1)
    s.metal = np.zeros_like(s.rough)
    s.ao = np.clip(s.ao, 0.85, 1)
    return s


def old_zinc(rng, height, width) -> Surface:
    """Hot-dip galvanising that has stood outside for years: an even dull grey, fine crystals one sees only up close, faint white runs."""
    s = blank(height, width, (0.465, 0.475, 0.480), 0.52, 0.80)
    ident = voronoi(width, 230, rng, rows=height)[2]
    spangle = (ident * 0.6180339887 % 1.0).astype(np.float32)
    cloud, fine = noise(height, width, 8, rng, 5), noise(height, width, 220, rng, 3)
    s.color = np.clip(s.color * (0.955 + 0.050 * spangle + 0.10 * (cloud - 0.5) + 0.05 * (fine - 0.5))[..., None], 0, 1)
    bloom = np.clip((noise(height, width, 17, rng, 5) - 0.62) * 3, 0, 1)
    s.color = s.color * (1 - 0.16 * bloom[..., None]) + np.array([0.70, 0.71, 0.70], np.float32) * (0.16 * bloom[..., None])
    s.rough = np.clip(0.50 + 0.06 * (spangle - 0.5) + 0.12 * cloud + 0.10 * bloom, 0.2, 1)
    s.metal = np.clip(0.80 - 0.25 * bloom, 0.3, 1)
    s.slope = gradient(0.00005 * spangle + 0.00025 * cloud, working_pixel())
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
    """Sawn ends, one every band height, no two alike: rings about a heart off the middle, split by drying, greyed by weather."""
    s = blank(height, width, (0.37, 0.305, 0.235), 0.88)
    y = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / height
    cell = np.floor(x).astype(int)
    facts = rng.random((int(cell.max()) + 1, 8)).astype(np.float32)[cell[0]][None, :, :]
    wobble = noise(height, width, 34, rng, 4) - 0.5
    dx, dy = (x % 1.0) - 0.5 - 0.09 * (facts[..., 0] - 0.5), y - 0.62 - 0.09 * (facts[..., 1] - 0.5)
    a = np.arctan2(dy, dx)
    r = np.hypot(dx * (1 + 0.12 * (facts[..., 2] - 0.5)), dy) * (1 + 0.06 * np.sin(2 * a + facts[..., 3] * 6) + 0.10 * wobble)
    # Rings close up towards the bark: slow years.
    rings = 0.5 + 0.5 * np.sin((r + 0.9 * r**2) * (62 + 26 * facts[..., 4]) + 1.6 * wobble)
    checks = np.zeros_like(r)
    for k in range(5):
        turn = facts[..., 5] * 6 + k * 1.256 + 0.5 * np.sin(k * 4.7 + facts[..., 6] * 9)
        away = np.abs(np.angle(np.exp(1j * (a - turn - 0.35 * wobble))))
        long = (0.44, 0.26, 0.36, 0.20, 0.30)[k]
        wide = (0.013, 0.006, 0.009, 0.004, 0.006)[k] * np.clip(r / long * 2, 0.2, 1)
        checks = np.maximum(checks, np.clip(1.4 - away * r / wide, 0, 1) * (r < long) * (r > 0.01))
    grey = np.clip(noise(height, width, 20, rng, 5) * 1.5 - 0.25, 0, 1)
    s.color = s.color * (1 - 0.55 * grey[..., None]) + np.array([0.36, 0.34, 0.315], np.float32) * (0.55 * grey[..., None])
    s.color = np.clip(s.color * (0.90 + 0.14 * rings - 0.72 * checks + 0.30 * wobble)[..., None], 0.01, 1).astype(np.float32)
    s.slope = np.clip(gradient(0.0007 * rings - 0.005 * blur(checks.astype(np.float32), px(0.7)), working_pixel()), -1.5, 1.5)
    s.ao = (1 - 0.6 * checks).astype(np.float32)
    return s


def trim_timber(rng) -> Surface:
    sheet = Sheet("TrimTimber", rng)
    grey = _boards("wood_planks_grey", GREY)
    # Straight-grained softwood only: the oak of wood_planks_dirt swirls like veneer on a board as wide as a hand is long.
    flipped = [Surface(g.color[::-1], g.slope[::-1] * np.array([1, -1], np.float32), g.ao[::-1], g.rough[::-1], g.metal[::-1]).rolled(shift) for g, shift in zip(grey, (900, 1700, 2500, 3300))]
    # South walls burn nearly black-brown, north and weather sides go silver. The dark boards need raw, weathered grain:
    # a scan of varnished planks stayed soft at any resolution. Saturation and `flatten` take the scan's patches out.
    for band, piece, tone, contrast, saturation, flatten in (
        ("dark0", grey[0], (0.345, 0.242, 0.167), 1.2, 0.5, 500), ("dark1", grey[3], (0.318, 0.222, 0.154), 1.2, 0.5, 500), ("dark2", flipped[1], (0.368, 0.262, 0.181), 1.2, 0.5, 500),
        ("grey0", grey[1], (0.445, 0.415, 0.375), 1.15, 0.9, 0), ("grey1", grey[2], (0.40, 0.37, 0.335), 1.15, 0.9, 0), ("brown0", flipped[2], (0.43, 0.320, 0.225), 1.15, 0.6, 500)):
        sheet.put(band, dried(timber(piece, rng, *sheet.size(band), tone, contrast, saturation, flatten=flatten), rng, 7 if band.startswith("grey") else 4))
    rough = scan("rough_wood").turned()  # a hewn beam's checks, at twice the scan's 0.5 m
    h, w = sheet.size("hewn")
    wide = Surface(*(np.concatenate([a, a], 1) for a in (rough.color, rough.slope, rough.ao, rough.rough, rough.metal)))
    sheet.put("hewn", dried(timber(wide.rows(200, 200 + 1000), rng, h, w, (0.345, 0.268, 0.200), 1.0, 0.85), rng, 6, 1.1))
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


def painted(rng, height, width, color, board: Surface, across: float, wear: float, gloss: float = 0.46, veil: float = 0.24) -> Surface:
    """One painted member, `across` metres wide, as a `whole` band: the wood's grain stands through the paint, which cracks along
    it and has gone from the edges and from the foot (the band's left end). `veil` is how strongly
    the grain shows: a thin stain lets through more of it than paint."""
    bh, bw = board.shape
    take = min(bh, round(across * bw / 1.5))  # the grey boards' scan is 1.5 m
    wood = board.rows(o := int(rng.integers(0, bh - take + 1)), o + take).resized(height, width)
    regrade(wood, (0.43, 0.395, 0.345), 1.15, 0.8, flatten=px(200))
    tone = luma(wood.color)
    grain = np.clip(tone / np.maximum(blur(tone, px(9)), 0.02), 0.5, 1.4)
    y = (np.arange(height, dtype=np.float32)[:, None] + 0.5) / height
    x = np.arange(width, dtype=np.float32)[None, :] / width
    edge = np.minimum(y, 1 - y)
    foot = x * 2  # metres from the worn end
    along = fbm(width, 36, rng, octaves=6, stretch=(5, 1), rows=height).astype(np.float32)
    fine = fbm(width, 260, rng, octaves=3, stretch=(6, 1), rows=height).astype(np.float32)
    gone = 0.62 * along + 0.38 * fine + 0.55 * (1 - grain) + wear + 0.36 * np.exp(-edge / 0.045) + 0.27 * np.exp(-foot / 0.055)
    bare = np.clip((gone - 0.80) * 14, 0, 1)
    crack = np.clip((0.90 - grain) * 5, 0, 1) * (1 - bare)
    brushed = value_noise(width, 700, rng, stretch=(90, 1), rows=height).astype(np.float32)
    weather = fbm(width, 9, rng, octaves=5, rows=height).astype(np.float32)
    paint = np.asarray(color, np.float32) * ((0.86 + 0.20 * weather) * (0.95 + 0.10 * brushed) * (1 - veil + veil * np.clip(1 + (grain - 1) * 1.6, 0.2, 1.7)))[..., None]
    paint = paint * (1 - 0.42 * crack[..., None])
    grime = np.clip(np.exp(-foot / 0.09) * 0.55 + 0.35 * np.exp(-edge / 0.05), 0, 1) * (0.3 + 0.7 * along)
    paint = paint * (1 - 0.30 * grime[..., None]) + np.array([0.16, 0.14, 0.11], np.float32) * (0.16 * grime[..., None])
    s = wood
    s.color = np.clip(paint * (1 - bare[..., None]) + wood.color * bare[..., None], 0.01, 1).astype(np.float32)
    skin = 1 - blur(bare, px(0.7))
    s.slope = np.clip(wood.slope * (0.45 + 0.55 * bare)[..., None] + gradient(0.00045 * skin + 0.0006 * grain + 0.00012 * brushed, working_pixel()), -1.6, 1.6)
    s.rough = np.clip(gloss + 0.14 * weather + 0.36 * bare + 0.15 * grime, 0, 1).astype(np.float32)
    s.ao = np.clip(wood.ao * (1 - 0.35 * crack), 0, 1)
    s.metal = np.zeros_like(s.rough)
    return s


def dried(s: Surface, rng, count: int, longest: float = 0.75) -> Surface:
    """Cracks along the grain, as every board and beam gets when it dries: thin, a hand to an arm long, never quite straight."""
    h, w = s.shape
    depth = np.zeros((h, w), np.float32)
    for _ in range(count):
        length = int(rng.uniform(0.12, longest) / working_pixel())
        x0, y0 = int(rng.integers(w)), rng.uniform(0.08, 0.92) * h
        t = np.linspace(0, 1, length, dtype=np.float32)
        path = y0 + np.interp(t, np.linspace(0, 1, 6), np.cumsum(rng.normal(0, px(1.6), 6)))
        half = px(rng.uniform(0.5, 1.5)) * np.sin(math.pi * np.clip(t, 0.02, 0.98)) ** 0.6 + 0.3
        rows = np.arange(h, dtype=np.float32)[:, None]
        columns = (np.arange(length) + x0) % w
        depth[:, columns] = np.maximum(depth[:, columns], np.clip(1.3 - np.abs(rows - path[None, :]) / half[None, :], 0, 1))
    s.color = s.color * (1 - 0.72 * depth[..., None])
    s.ao = s.ao * (1 - 0.6 * depth)
    s.slope = np.clip(s.slope + gradient(-0.0022 * blur(depth, px(0.5)), working_pixel()), -2.0, 2.0)
    return s


def broken_rock(rng, height, width) -> Surface:
    """The broken face of single stones: blocks, treads, corner stones. Its tone drifts along the strip, so stones cut from
    different places differ as gneiss does, from cool to warm."""
    s = scan("rock_05")
    s = s.rows(900, 900 + round(0.25 / 1.5 * 4096)).resized(height, width)
    regrade(s, (0.44, 0.42, 0.385), 1.15, 0.55, flatten=px(170))
    drift = value_noise(width, 9, rng, rows=1).astype(np.float32)[..., None] - 0.5
    tone = value_noise(width, 7, rng, rows=1).astype(np.float32)[..., None] - 0.5
    s.color = np.clip(s.color * (1 + 0.42 * tone) * (1 + drift * np.array([0.16, 0.02, -0.18], np.float32)), 0.01, 1).astype(np.float32)
    fleck = np.clip((noise(height, width, 90, rng, 4) - 0.64) * 9, 0, 1)
    s.color = s.color * (1 - 0.35 * fleck[..., None]) + np.array([0.58, 0.58, 0.50], np.float32) * (0.35 * fleck[..., None])
    s.slope = np.clip(s.slope * 1.35, -2.0, 2.0)
    s.ao = np.clip(s.ao, 0.35, 1)
    s.rough = np.clip(s.rough, 0.7, 1)
    s.metal = np.zeros_like(s.rough)
    return s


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
        mask = np.maximum(mask, lettering(word, height, width, cap, weight, y=y + rng.uniform(-0.006, 0.006), left=0.10 + rng.uniform(-0.012, 0.012), hand=rng))
        written = np.flatnonzero(mask[round(y * height)]).max(initial=0) if mask[round(y * height)].any() else 0
        row = round(y * height + px(cap) * 0.42)
        dots = (np.sin(x * math.tau / px(9.0)) > 0.35) & (x > written + px(12)) & (x < width * 0.80)
        mask[row : row + round(px(2.6)), dots] = 0.8
        dash = (x > width * (0.835 + rng.uniform(-0.01, 0.01))) & (x < width * (0.90 + rng.uniform(-0.02, 0.01)))
        rise = rng.uniform(-0.12, 0.12)
        for q in np.flatnonzero(dash):
            at = round(y * height + rise * (q - width * 0.86))
            mask[at : at + round(px(3)), q] = 0.9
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
    grey = _boards("wood_planks_grey", GREY)
    sheet.put("green0", painted(rng, *sheet.size("green0"), (0.150, 0.285, 0.205), grey[0], 0.15, 0.080))
    sheet.put("green1", painted(rng, *sheet.size("green1"), (0.135, 0.262, 0.188), grey[3], 0.15, 0.115))
    sheet.put("rock", broken_rock(rng, *sheet.size("rock")))
    sheet.put("cream", painted(rng, *sheet.size("cream"), (0.80, 0.765, 0.67), grey[1], 0.065, -0.09))
    sheet.put("creamWorn", painted(rng, *sheet.size("creamWorn"), (0.77, 0.735, 0.64), grey[2], 0.065, 0.04))
    sheet.put("white", painted_wood(rng, *sheet.size("white"), 720, (0.84, 0.83, 0.79), 0.74))
    sheet.put("stain", painted(rng, *sheet.size("stain"), (0.265, 0.160, 0.095), grey[3], 0.12, 0.0, gloss=0.62, veil=0.62))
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


def rusted(rng, height, width) -> Surface:
    """Old roofing iron: what is left of the zinc, eaten by rust that runs down from the laps."""
    s = galvanised(rng, height, width)
    broad = noise(height, width, 6, rng, 6)
    run = value_noise(width, 120, rng, stretch=(10, 1), rows=height).astype(np.float32)
    t = np.clip((0.7 * broad + 0.35 * run - 0.40) * 5, 0, 1)
    brown = np.array([0.30, 0.155, 0.085], np.float32) * (0.65 + 0.7 * noise(height, width, 70, rng, 4))[..., None]
    s.color = np.clip(s.color * 0.86 * (1 - t[..., None]) + brown * t[..., None], 0, 1)
    s.rough = np.clip(s.rough * (1 - t) + 0.88 * t, 0, 1)
    s.metal = s.metal * (1 - 0.95 * t)
    s.slope = s.slope + gradient(0.0004 * t * noise(height, width, 140, rng, 3), working_pixel())
    return s


def cloth(rng, height, width, check: bool) -> Surface:
    """Table linen, plain or in red checks; one check is an eighth of the band's height."""
    s = blank(height, width, (0.86, 0.835, 0.77), 0.9)
    y = np.arange(height, dtype=np.float32)[:, None] / height
    x = np.arange(width, dtype=np.float32)[None, :] / height
    if check:
        both = ((np.sin(x * math.tau * 8) > 0).astype(np.float32) + (np.sin(y * math.tau * 8) > 0).astype(np.float32)) * 0.5
        s.color = s.color * (1 - both[..., None]) + np.array([0.60, 0.085, 0.075], np.float32) * both[..., None]
    folds = noise(height, width, 5 if check else 14, rng, 4)
    s.color = np.clip(s.color * (0.88 + 0.20 * folds)[..., None], 0, 1).astype(np.float32)
    s.slope = gradient(0.004 * folds, working_pixel() * 3)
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
    s = blank(height, width, (1, 1, 1), 0.86)  # matt, or a low sun turns the dial into a mirror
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
    grey = _boards("wood_planks_grey", GREY)
    sheet.put("red0", painted(rng, *sheet.size("red0"), (0.44, 0.100, 0.075), grey[0], 0.15, 0.080))
    sheet.put("red1", painted(rng, *sheet.size("red1"), (0.40, 0.090, 0.068), grey[3], 0.15, 0.115))
    sheet.put("oxblood", painted(rng, *sheet.size("oxblood"), (0.265, 0.100, 0.066), grey[2], 0.19, 0.06, gloss=0.62, veil=0.55))
    sheet.put("copper", copper(rng, *sheet.size("copper")))
    sheet.put("awning", awning(rng, *sheet.size("awning")))
    sheet.put("rust", rusted(rng, *sheet.size("rust")))
    sheet.put("fresco", fresco(rng, *sheet.size("fresco")))
    for band in ("linen", "check"):
        sheet.put(band, cloth(rng, *sheet.size(band), band == "check"))
    sheet.put("clock", clock_face(rng, *sheet.size("clock")))
    sheet.put("leaded", leaded(rng, *sheet.size("leaded")))
    cream, dark, green, gold = (0.82, 0.77, 0.63), (0.11, 0.14, 0.12), (0.145, 0.27, 0.195), (0.80, 0.64, 0.33)
    for band, title, words in (("menu", "TAGESKARTE", ("SUPPE", "WÜRSTEL", "GULASCH", "KNÖDEL", "STRUDEL", "TEE", "GLÜHWEIN")), ("courses", "KURSE", ("ANFÄNGER", "BOGEN", "SCHWUNG", "PARALLEL", "KINDER", "TOUREN"))):
        h, w = sheet.size(band)
        slate = aged(blank(h, w, (0.13, 0.145, 0.14), 0.75), rng, 0.6)
        chalk = chalk_list(rng, h, w, words, 0.27, 0.098, 15, 3.2)
        picture(slate, [(np.clip(blur(noise(h, w, 6, rng, 4), px(4)) - 0.46, 0, 1) * 0.55, (0.62, 0.62, 0.58)), (lettering(title, h, w, 30 if len(title) > 6 else 42, 6, y=0.13, hand=rng), (0.82, 0.80, 0.74)), (chalk, (0.80, 0.79, 0.74)), (frame_mask(h, w, 0, 13), (0.24, 0.16, 0.11))])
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


def roman(text: str, height: int, width: int, cap: float, thick: float, y: float = 0.5, spacing: float = 1.5, middle: float = 0.5) -> np.ndarray:
    """A mask of `text` in painted Roman capitals: broad down strokes, fine cross strokes, serifs. The strokes are GLYPHS' own."""
    from PIL import Image, ImageDraw

    cap, thick = px(cap), px(thick)
    k, unit, thin = 3, cap / 6, thick * 0.44
    widths = [NARROW.get(g, 4.0) for g in text]
    x = width * middle - (sum(widths) + spacing * (len(text) - 1)) * unit / 2
    base = height * y + cap / 2
    image = Image.new("L", (width * k, height * k), 0)
    draw = ImageDraw.Draw(image)

    def brush(a, c):  # a flat brush held level: the width depends on where the stroke is going
        dx, dy = c[0] - a[0], c[1] - a[1]
        down = abs(dy) / (math.hypot(dx, dy) + 1e-9)
        w = thin + (thick - thin) * down ** 1.5 * (0.42 if down < 0.985 and dx * dy < 0 and abs(dx) > 1.5 * unit * k else 1.0)
        n = max(2, int(math.hypot(dx, dy) / k))
        for i in range(n + 1):
            px_, py_ = a[0] + dx * i / n, a[1] + dy * i / n
            draw.ellipse((px_ - w * k / 2, py_ - max(w * 0.5, thin) * k / 2, px_ + w * k / 2, py_ + max(w * 0.5, thin) * k / 2), fill=255)

    for glyph, advance in zip(text, widths):
        for stroke in GLYPHS[glyph]:
            points = [((x + gx * unit) * k, (base - gy * unit) * k) for gx, gy in _rounded(stroke)]
            for a, c in zip(points, points[1:]):
                brush(a, c)
            closed = math.dist(points[0], points[-1]) < unit * k  # an O has no ends
            for (ex, ey), (nx, ny) in () if closed else ((points[0], points[1]), (points[-1], points[-2])):
                if abs(ey - ny) > 0.8 * abs(ex - nx):  # a serif where a down stroke ends
                    s = thick * 0.95 * k
                    draw.polygon([(ex - s, ey - thin * k / 2), (ex + s, ey - thin * k / 2), (ex + s, ey + thin * k / 2), (ex - s, ey + thin * k / 2)], fill=255)
                elif abs(ex - nx) > abs(ey - ny):  # and a beak where a cross stroke ends
                    draw.polygon([(ex - thin * k / 2, ey - thin * k), (ex + thin * k / 2, ey - thin * k), (ex + thin * k / 2, ey + thick * 0.7 * k), (ex - thin * k / 2, ey + thick * 0.7 * k)], fill=255)
        x += (advance + spacing) * unit
    return np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255.0


def folds(x: np.ndarray, y: np.ndarray, count: float, rng, gather: float = 0.0) -> np.ndarray:
    """How bright cloth hangs across x: uneven folds that wander a little as they fall, tighter towards the rod by `gather`."""
    a, c, e = rng.uniform(0, 6.28, 3)
    bend = x + 0.010 * np.sin(y * 5 + a) + 0.006 * np.sin(y * 11 + c)
    wave = np.sin(bend * count * 6.283 + 1.1 * np.sin(bend * count * 1.9 + e)) + 0.45 * np.sin(bend * count * 14.9 + c)
    return np.clip(0.76 + 0.20 * wave - gather * np.exp(-y * 9) * (0.12 + 0.10 * np.sin(bend * count * 25)), 0.25, 1.05)


def net(x: np.ndarray, y: np.ndarray, hem: np.ndarray) -> np.ndarray:
    """How dense a lace curtain is at (x, y), both in curtain widths; `hem` is the distance above its lower edge."""
    mesh = 0.50 + 0.10 * np.sin(x * 760) * np.sin(y * 760)
    cx, cy = x * 13, y * 13
    row = np.floor(cy)
    fx, fy = (cx + 0.5 * (row % 2)) % 1 - 0.5, cy % 1 - 0.5
    r, a = np.hypot(fx, fy), np.arctan2(fy, fx)
    bloom = np.clip((0.20 + 0.075 * np.cos(5 * a) - r) * 22, 0, 1) * np.clip((r - 0.045) * 40, 0, 1)
    leaf = np.clip((0.055 - np.abs(np.abs(fx) + np.abs(fy) - 0.48)) * 26, 0, 1) * (np.sin(a * 9) > -0.2)
    dense = np.maximum(mesh, np.maximum(0.92 * bloom, 0.78 * leaf))
    scallop = 0.020 * np.abs(np.sin(x * 56))
    border = np.clip((0.085 - hem) * 60, 0, 1)
    eyelets = np.clip((np.hypot((x * 36) % 1 - 0.5, (hem - 0.050) * 36) - 0.26) * 9, 0, 1)
    dense = dense * (1 - border) + border * (0.55 + 0.40 * eyelets)
    return dense * np.clip((hem - scallop) * 190, 0, 1)


def room(rng, height: int, width: int, kind: int) -> Surface:
    """What a window shows by day: the dim room, whatever stands in it, and its curtains, behind one sheet of old glass."""
    x, y = np.meshgrid(np.linspace(0, 1, width, dtype=np.float32), np.linspace(0, 1, height, dtype=np.float32))
    ratio = height / width
    broad = noise(height, width, 5, rng, 4)
    # Snow light comes in from below and lights the ceiling; the middle of the room stays dark.
    tone = np.array([0.150, 0.125, 0.100], np.float32) * (0.42 + 0.75 * np.exp(-((y - 0.02) / 0.22) ** 2) + 0.30 * broad)[..., None]
    fx, fy = (0.66, 0.40) if kind in (0, 2, 5) else (0.30, 0.42)  # a window in the far wall
    far = blur(((np.abs(x - fx) < 0.085) & (np.abs(y - fy) < 0.105) & (np.abs(x - fx) > 0.008) & (np.abs(y - fy + 0.02) > 0.006)).astype(np.float32), px(4.5))
    tone = tone + np.array([0.20, 0.215, 0.225], np.float32) * far[..., None]
    if kind in (2, 5):  # a lamp over the table
        lx = 0.36
        t = np.clip((y - 0.235) / 0.085, 0, 1)  # an enamelled dome, lit from inside
        shade = np.clip((0.018 + 0.098 * np.sqrt(np.clip(1 - (1 - t) ** 2, 0, 1)) - np.abs(x - lx)) * 120, 0, 1) * (y > 0.235) * (y < 0.320)
        shade = blur(shade.astype(np.float32), px(1.2))
        cord = blur(((np.abs(x - lx) < 0.004) & (y < 0.24)).astype(np.float32), px(0.6))
        glow = np.exp(-(((x - lx) / 0.22) ** 2 + ((y - 0.36) * ratio / 0.24) ** 2))
        tone = tone * (1 - 0.8 * cord[..., None]) + np.array([0.24, 0.145, 0.06], np.float32) * (0.55 * glow)[..., None]
        tone = tone * (1 - shade[..., None]) + np.array([0.62, 0.40, 0.17], np.float32) * ((0.35 + 0.75 * t**2) * shade)[..., None]

    def hang(tone, color, bright, dense):
        return tone * (1 - dense[..., None]) + np.array(color, np.float32) * bright[..., None] * dense[..., None]

    drawn = {0: (0.205, 0.105, (0.70, 0.655, 0.56)), 2: (0.27, 0.115, None), 4: (0.60, 0.50, (0.66, 0.61, 0.50))}.get(kind)
    if kind == 1:  # thin gathered curtains, a hand's breadth apart in the middle
        gap = 0.018 + 0.055 * y**1.6
        cover = np.clip((np.abs(x - 0.5) - gap) * 90, 0, 1) * 0.86
        tone = hang(tone, (0.86, 0.835, 0.77), folds(x, y, 17, rng, 0.9), cover)
    if drawn:  # heavier curtains at both sides, tied back, or one of them half drawn
        top, tied, color = drawn
        for side in (0, 1):
            q = x if side == 0 else 1 - x
            if kind == 4 and side == 1:
                top, tied = 0.16, 0.115
            pull = np.clip((y - 0.10) / 0.52, 0, 1)
            edge = top + (tied - top) * pull * pull * (3 - 2 * pull) + 0.05 * np.clip((y - 0.64) / 0.36, 0, 1)
            cover = np.clip((edge - q) * 95, 0, 1)
            light = folds(q / np.maximum(edge, 0.05) * 0.30, y, 14 if kind != 4 else 20, rng) * (1 - 0.30 * np.exp(-(((y - 0.63) / 0.035) ** 2)))
            if color is None:  # red and white checks, printed on the cloth and therefore bent by its folds
                u, v = q / np.maximum(edge, 0.05) * 9, y * ratio * 26
                red = 0.5 * ((u % 1) < 0.5) + 0.5 * ((v % 1) < 0.5)
                cloth_ = np.array([0.80, 0.76, 0.69], np.float32) * (1 - red[..., None]) + np.array([0.55, 0.075, 0.06], np.float32) * red[..., None]
                tone = tone * (1 - cover[..., None]) + cloth_ * light[..., None] * cover[..., None]
            else:
                tone = hang(tone, color, light, cover)
    if kind in (0, 3):  # lace on a rod across the lower half
        rod = 0.50 if kind == 0 else 0.56
        inside = np.clip((y - rod) * 200, 0, 1)
        dense = net(x * 1.0 + 0.004 * np.sin(y * 40), (y - rod) * ratio, (0.985 - y) * ratio) * inside
        tone = hang(tone, (0.88, 0.86, 0.80), folds(x, y - rod, 11, rng, 0.7), dense)
        bar = np.exp(-(((y - rod) / 0.0045) ** 2))
        tone = tone * (1 - bar[..., None]) + np.array([0.42, 0.31, 0.15], np.float32) * bar[..., None]
    if kind == 5:  # only a short valance
        dense = net(x, y * ratio, (0.17 - y) * ratio) * (y < 0.17)
        tone = hang(tone, (0.84, 0.81, 0.74), folds(x, y, 13, rng, 0.8), dense)
    if kind == 3:  # a plant on the inner sill, in front of the lace
        leaves = np.zeros_like(x)
        shine = np.zeros_like(x)
        for _ in range(120):
            a, r = rng.uniform(0, math.tau), 0.115 * math.sqrt(rng.uniform(0, 1))
            px_, py_ = 0.60 + 1.15 * r * math.cos(a), 0.785 + r * math.sin(a) / ratio * 0.95
            size, lean, slim = rng.uniform(0.013, 0.024), rng.uniform(0, math.pi), rng.uniform(1.2, 1.9)
            du, dv = x - px_, (y - py_) * ratio
            blob = np.clip((size - np.hypot(du * math.cos(lean) + dv * math.sin(lean), (dv * math.cos(lean) - du * math.sin(lean)) * slim)) * 160, 0, 1)
            leaves = np.maximum(leaves, blob)
            shine = np.where(blob > 0.5, rng.uniform(0.45, 1.45), shine)
        tone = tone * (1 - leaves[..., None]) + np.array([0.115, 0.190, 0.075], np.float32) * (shine * leaves)[..., None]
        pot = np.clip((0.070 - 0.20 * (y - 0.885) - np.abs(x - 0.60)) * 130, 0, 1) * np.clip((y - 0.885) * 160, 0, 1) * np.clip((0.985 - y) * 160, 0, 1)
        tone = tone * (1 - pot[..., None]) + np.array([0.40, 0.185, 0.105], np.float32) * ((0.70 + 0.5 * (x - 0.55) / 0.12) * pot)[..., None]
    # Two sheets of glass swallow light on its way in and again on its way out.
    tone = tone * 0.52
    # And they mirror the street, bent by the waves of drawn glass: pale sky, a wood across the way, snow in front of it.
    bend = 0.035 * (noise(height, width, 4, rng, 2) - 0.5) + 0.012 * (noise(height, width, 12, rng, 2) - 0.5)
    level = y + bend
    treetops = 0.36 + 0.055 * noise(height, width, 26, rng, 3)[:1] + 0.10 * (noise(height, width, 5, rng, 2)[:1] - 0.5)
    sky = np.array([0.50, 0.57, 0.65], np.float32) * (1.05 - 0.55 * level)[..., None]
    wood = np.array([0.055, 0.065, 0.055], np.float32) * (0.7 + 0.8 * noise(height, width, 40, rng, 3))[..., None]
    snow = np.array([0.62, 0.64, 0.67], np.float32) * (0.75 + 0.3 * level)[..., None]
    is_sky = np.clip((treetops - level) * 60, 0, 1)[..., None]
    is_snow = np.clip((level - 0.66) * 26, 0, 1)[..., None]
    mirrored = (wood * (1 - is_sky) + sky * is_sky) * (1 - is_snow) + snow * is_snow
    tone = tone + 0.27 * mirrored * (0.75 + 0.5 * broad)[..., None]
    # The frame throws its shadow a finger deep into the room; the glass itself has dust in its corners.
    rim = np.minimum(np.minimum(x, 1 - x), np.minimum(y, 1 - y) * ratio)
    tone = tone * (0.62 + 0.38 * np.clip(rim / 0.045, 0, 1))[..., None]
    dust = 0.030 * np.clip(1 - rim / 0.10, 0, 1) * broad
    s = blank(height, width)
    s.color = np.clip(tone + np.array([0.9, 0.86, 0.78], np.float32) * dust[..., None], 0.004, 1).astype(np.float32)
    # Drawn glass is never flat: long, lazy waves that pull every reflection out of line.
    s.slope = gradient(0.0016 * noise(height, width, 3, rng, 2) + 0.00022 * noise(height, width, 14, rng, 2), working_pixel())
    s.rough = np.clip(0.045 + 2.2 * dust, 0.03, 0.4).astype(np.float32)
    s.metal[:] = 0
    s.ao[:] = 1
    return s


def garland(rng, height: int, width: int) -> Surface:
    """Leaves and berries on a wavy stem between two lines, painted straight onto the lime wall, faded by the sun."""
    from PIL import Image, ImageDraw

    s = scan("white_plaster_02").resized(width, width).rows(0, height)
    regrade(s, (0.775, 0.750, 0.692), contrast=0.62, saturation=0.6, flatten=160)  # LimeRender's own mean: only the paint shows
    k = 3
    image = Image.new("RGB", (width * k, height * k), (0, 0, 0))
    mask = Image.new("L", (width * k, height * k), 0)
    d, m = ImageDraw.Draw(image), ImageDraw.Draw(mask)

    def shape(points, color):
        points = [(a * k, c * k) for a, c in points]
        d.polygon(points, fill=tuple(int(255 * v) for v in color))
        m.polygon(points, fill=235)

    for at, thick in ((0.09, 0.034), (0.15, 0.012), (0.91, 0.034), (0.85, 0.012)):
        shape([(0, (at - thick / 2) * height), (width, (at - thick / 2) * height), (width, (at + thick / 2) * height), (0, (at + thick / 2) * height)], (0.45, 0.13, 0.09))
    waves = 5
    line = lambda t: (t * width, height * (0.5 + 0.19 * math.sin(t * waves * math.tau) + 0.035 * math.sin(t * 2 * math.tau + 1.0)))  # noqa: E731
    for i in range(waves * 60):
        (ax, ay), (cx, cy) = line(i / (waves * 60)), line((i + 1) / (waves * 60))
        shape([(ax, ay - height * 0.022), (cx, cy - height * 0.022), (cx, cy + height * 0.022), (ax, ay + height * 0.022)], (0.17, 0.22, 0.10))
    for i in range(waves * 9):
        t = (i + 0.5 + rng.uniform(-0.25, 0.25)) / (waves * 9)
        (ax, ay), (cx, cy) = line(t), line(t + 0.002)
        a = math.atan2(cy - ay, cx - ax) + (1 if i % 2 else -1) * rng.uniform(0.7, 1.05)
        long = height * rng.uniform(0.24, 0.36)
        tone = rng.choice(((0.17, 0.27, 0.10), (0.26, 0.33, 0.12), (0.12, 0.21, 0.10)))
        side = [(0.0, 0.0), (0.25, 0.17), (0.55, 0.20), (0.82, 0.11), (1.0, 0.0), (0.82, -0.11), (0.55, -0.20), (0.25, -0.17)]
        shape([(ax + long * (u * math.cos(a) - v * math.sin(a)), ay + long * (u * math.sin(a) + v * math.cos(a))) for u, v in side], tone)
        if i % 4 == 1:
            for j in range(3):
                bx, by, r = ax + height * 0.10 * math.cos(a + j), ay - height * 0.10 * math.sin(a + j * 2.1), height * 0.052
                shape([(bx + r * math.cos(q * 0.785), by + r * math.sin(q * 0.785)) for q in range(8)], (0.55, 0.13, 0.09))
    color = np.asarray(image.resize((width, height), Image.Resampling.BOX), np.float32) / 255
    cover = np.asarray(mask.resize((width, height), Image.Resampling.BOX), np.float32) / 255
    color = color / np.maximum(cover, 0.05)[..., None] * 0.92
    wear = np.clip(1.05 - 1.1 * np.clip(noise(height, width, 60, rng, 4) - 0.52, 0, 1) * 4, 0.35, 0.92)
    s.color = np.clip(s.color * (1 - (cover * wear)[..., None]) + color * (cover * wear)[..., None], 0, 1).astype(np.float32)
    return s


def trim_window(rng) -> Surface:
    sheet = Sheet("TrimWindow", rng)
    for k in range(6):
        sheet.put(f"room{k}", room(rng, *sheet.size(f"room{k}"), k))
    # The inn's name in a painted field: ochre, a double line, two small stars; no owner's name, only what the house is.
    h, w = sheet.size("innName")
    field = scan("white_plaster_02").resized(w, w).rows(0, h)
    regrade(field, (0.80, 0.66, 0.40), contrast=0.7, saturation=0.9, flatten=160)
    x, y = np.meshgrid(np.linspace(0, w / h, w, dtype=np.float32), np.linspace(0, 1, h, dtype=np.float32))
    stars = np.zeros((h, w), np.float32)
    for cx in (0.555 * w / h,):
        a, r = np.arctan2(y - 0.5, x - cx), np.hypot(x - cx, y - 0.5)
        stars = np.maximum(stars, np.clip((0.150 + 0.110 * np.cos(8 * a) - r) * 60, 0, 1))
    ink = (0.36, 0.085, 0.06)
    words = np.maximum(roman("GASTHOF", h, w, 118, 27, spacing=2.2, middle=0.285), roman("STERN", h, w, 118, 27, spacing=2.2, middle=0.755))
    # A brush leaves neither a clean edge nor an even coat.
    words = np.clip((blur(words, px(1.6)) + 0.55 * (noise(h, w, 300, rng, 3) - 0.5) - 0.34) * 5, 0, 1) * (0.72 + 0.28 * noise(h, w, 60, rng, 3))
    picture(field, [(frame_mask(h, w, 9, 8), ink), (frame_mask(h, w, 25, 3), ink), (words, ink), (stars, ink)])
    worn = np.clip((noise(h, w, 170, rng, 5) - 0.58) * 5, 0, 0.50)
    field.color = np.clip(field.color * (1 - worn[..., None]) + np.array([0.86, 0.80, 0.68], np.float32) * worn[..., None], 0, 1).astype(np.float32)
    sheet.put("innName", field)
    sheet.put("garland", garland(rng, *sheet.size("garland")))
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
    sheet.put("green", steel_paint(rng, *sheet.size("green"), green, 700, 0.10))
    sheet.put("greenWorn", steel_paint(rng, *sheet.size("greenWorn"), (0.245, 0.375, 0.280), 80, 0.24))
    sheet.put("cream", steel_paint(rng, *sheet.size("cream"), (0.76, 0.71, 0.58), 1150, 0.17))
    sheet.put("grey", steel_paint(rng, *sheet.size("grey"), (0.40, 0.415, 0.42), 1500, 0.20))
    sheet.put("red", steel_paint(rng, *sheet.size("red"), (0.58, 0.075, 0.05), 1300, 0.14))
    sheet.put("zinc", old_zinc(rng, *sheet.size("zinc")))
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
    "BoardWall": (board_wall, 15),
    "SnowSettled": (snow_settled, 14),
    "GravelYard": (gravel_yard, 16),
    "TrimTimber": (trim_timber, 21),
    "TrimJoinery": (trim_joinery, 22),
    "TrimVillage": (trim_village, 25),
    "TrimWindow": (trim_window, 26),
    "TrimLift": (trim_lift, 23),
    "TrimSki": (trim_ski, 24),
}


def bake(name: str, stage: Path) -> list[str]:
    """Write one set's three maps and their import settings into `stage`; returns the file names."""
    build, seed = SETS[name]
    _loaded.clear()  # a scan takes half a gigabyte in memory
    s = build(np.random.default_rng(seed))
    from kestrel_materials import LIBRARY

    if name in LIBRARY and LIBRARY[name].sheet and LIBRARY[name].size < s.shape[0]:  # a sheet for things nobody looks at from near
        s = s.resized(LIBRARY[name].size, LIBRARY[name].size)
    n = np.stack([-s.slope[..., 0], -s.slope[..., 1], np.ones(s.shape, np.float32)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    small = s.resized(s.shape[0] // ORM_DIVISOR, s.shape[1] // ORM_DIVISOR)
    # Blender ignores occlusion and an engine does not, so no render shows this mistake: a wall that is dull and dirty only in the game.
    if (open_surface := float(np.percentile(small.ao, 95))) < 0.95:
        raise ValueError(f"{name}: its open surface sees {open_surface:.0%} of the sky; occlusion is for joints and hollows, use sky_seen()")
    maps = {"Color": s.color, "Normal": n * 0.5 + 0.5, "ORM": np.stack([small.ao, small.rough, small.metal], -1)}
    names = []
    for kind, pixels in maps.items():
        file = f"{name}{kind}.png"
        write_png(stage / file, pixels, best_filter=True)
        (stage / (file + ".oloimport")).write_text(import_settings(kind), encoding="utf-8", newline="\n")
        names += [file, file + ".oloimport"]
    return names
