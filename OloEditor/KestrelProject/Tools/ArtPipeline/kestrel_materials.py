"""KESTREL's material library: 1950s Alpine surfaces as tiling PBR texture sets (#1930).

Every material is synthesised here from seeded noise, so the library is KESTREL's own work and
rebuilds byte for byte. No Blender: `build_materials.py` runs it with any Python 3.10+ and numpy,
and the asset generators only read `LIBRARY` to bind the maps.

A textured material has three maps in Assets/Materials/Library/: <Name>Color.png (sRGB),
<Name>Normal.png (OpenGL convention, +Y up) and <Name>ORM.png (R occlusion, G roughness,
B metalness: glTF's occlusion and metallicRoughness channels). `Repeat` is the size in metres one
tile of the texture covers: generators write UVs in metres divided by it, so every surface keeps
its physical scale. `Size` is the texture budget: the validator refuses a larger map.
A factor-only material has no maps and is drawn from its factors.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np


@dataclass(frozen=True)
class Material:
    name: str
    description: str
    color: tuple[float, float, float] = (1.0, 1.0, 1.0)  # baseColorFactor (tints the map)
    metallic: float = 1.0  # factor; textured materials keep 1 and carry metalness in ORM.B
    roughness: float = 1.0  # factor; textured materials keep 1 and carry roughness in ORM.G
    repeat: float = 0.0  # metres per texture tile; 0 = factor-only
    size: int = 0  # texture budget (pixels per side); 0 = factor-only
    maps: str = ""  # texture set name; a tint shares its parent's maps
    snow: bool = False  # a snow-dusted variant
    scanned: bool = False  # built by build_scans.py from CC0 scans (kestrel_scans.SETS), not here
    rain: str = ""  # what rain leaves on it (MeshImportSettings.h): "" a film, "Stony" a little gloss, "Soaking" none
    sheet: bool = False  # a trim sheet: faces name a band of it, "<Material>:<band>" (kestrel_scans.TRIMS)

    @property
    def textured(self) -> bool:
        return bool(self.maps)


def _m(name, description, **kw):
    return Material(name=name, description=description, **kw)


# Tints of one map set cost no extra memory. The paint colours follow the 1950s Austrian
# lift builders' practice: green or grey towers, red-brown primer showing at chips and welds.
LIBRARY: dict[str, Material] = {
    m.name: m
    for m in [
        _m("PaintedSteelGreen", "Lift green enamel on steel", color=(0.26, 0.42, 0.30), repeat=2.0, size=512, maps="PaintedSteel"),
        _m("PaintedSteelGrey", "Grey enamel on steel", color=(0.62, 0.64, 0.64), repeat=2.0, size=512, maps="PaintedSteel"),
        _m("PaintedSteelRed", "Signal red enamel on steel", color=(0.72, 0.16, 0.10), repeat=2.0, size=512, maps="PaintedSteel"),
        _m("PaintedSteelCream", "Cream enamel (carrier frames)", color=(0.88, 0.84, 0.72), repeat=2.0, size=512, maps="PaintedSteel"),
        _m("GalvanisedSteel", "Hot-dip galvanised steel", repeat=1.0, size=512, maps="GalvanisedSteel"),
        _m("LarchBoards", "Weathered vertical larch boarding", repeat=2.0, size=1024, maps="LarchBoards"),
        _m("LarchBoardsDark", "Oiled dark larch boarding", color=(0.62, 0.52, 0.44), repeat=2.0, size=1024, maps="LarchBoards"),
        _m("LarchShingles", "Split larch shingle roof", repeat=1.5, size=1024, maps="LarchShingles"),
        _m("Fieldstone", "Rubble fieldstone masonry", repeat=2.0, size=1024, maps="Fieldstone"),
        _m("LimePlaster", "Lime-washed render", repeat=2.0, size=512, maps="LimePlaster"),
        _m("Snow", "Settled snow", repeat=2.0, size=512, maps="Snow"),
        _m("LarchShinglesSnow", "Snow-dusted larch shingles", repeat=1.5, size=1024, maps="LarchShinglesSnow", snow=True),
        _m("FieldstoneSnow", "Snow-dusted fieldstone", repeat=2.0, size=1024, maps="FieldstoneSnow", snow=True),
        _m("PaintedSteelGreenSnow", "Snow-dusted lift green enamel", color=(0.26, 0.42, 0.30), repeat=2.0, size=512, maps="PaintedSteelSnow", snow=True),
        _m("WindowGlass", "Old float glass", color=(0.05, 0.07, 0.08), metallic=0.0, roughness=0.08),
        _m("WireRope", "Greased steel wire rope", color=(0.20, 0.20, 0.19), metallic=0.9, roughness=0.42),
        _m("BlackRubber", "Sheave liner rubber", color=(0.025, 0.025, 0.025), metallic=0.0, roughness=0.75),
        _m("Canvas", "Weathered canvas", color=(0.55, 0.50, 0.40), metallic=0.0, roughness=0.9),
        _m("Signboard", "Painted signboard", color=(0.80, 0.76, 0.62), metallic=0.0, roughness=0.7),
        _m("Ice", "Icicles", color=(0.72, 0.82, 0.88), metallic=0.0, roughness=0.06),
        # The quality bar's set (#2147), built from CC0 scans.
        _m("RubbleStone", "Gneiss rubble in lime mortar", repeat=2.0, size=2048, maps="RubbleStone", scanned=True),
        _m("LimeRender", "Limewashed render, 2 m along U; V spans one 3 m storey", repeat=2.0, size=2048, maps="LimeRender", scanned=True),
        # Tints of the render: no texture memory of their own.
        _m("LimeRenderOchre", "Ochre limewash", color=(1.0, 0.84, 0.58), repeat=2.0, size=2048, maps="LimeRender", scanned=True),
        _m("LimeRenderGrey", "Grey cement render", color=(0.72, 0.72, 0.70), repeat=2.0, size=2048, maps="LimeRender", scanned=True),
        _m("Granite", "Fine-grained granite: slabs, steps, thresholds", color=(0.90, 0.92, 0.96), repeat=0.8, size=2048, maps="GravelYard", scanned=True),
        _m("Concrete", "Bare concrete", color=(0.55, 0.545, 0.52), repeat=2.0, size=2048, maps="LimeRender", scanned=True),
        _m("ShingleRoof", "Split larch shingles in 20 cm courses", repeat=2.4, size=2048, maps="ShingleRoof", scanned=True),
        _m("BoardWall", "Upright larch boards, eight in 2 m; V spans one 3 m storey, foot to eaves", repeat=2.0, size=2048, maps="BoardWall", scanned=True),
        _m("GravelYard", "Rolled gravel with earth in it", repeat=3.0, size=2048, maps="GravelYard", scanned=True, rain="Stony"),
        _m("SnowSettled", "Settled snow", repeat=2.0, size=2048, maps="SnowSettled", scanned=True, rain="Soaking"),
        _m("SnowPacked", "Snow pressed by wheels and boots", color=(0.80, 0.80, 0.80), repeat=3.0, size=2048, maps="SnowSettled", scanned=True, rain="Soaking"),
        _m("TrimTimber", "Weathered boards, beams and end grain", repeat=2.0, size=2048, maps="TrimTimber", scanned=True, sheet=True),
        _m("TrimJoinery", "Painted joinery, ironwork, panes and signs", repeat=2.0, size=2048, maps="TrimJoinery", scanned=True, sheet=True),
        _m("TrimWindow", "Rooms and curtains behind windows, an inn's painted name and garland", repeat=2.0, size=2048, maps="TrimWindow", scanned=True, sheet=True),
        _m("TrimVillage", "Red shutters, copper, awning, painted surrounds, signs, church clock and glass", repeat=2.0, size=2048, maps="TrimVillage", scanned=True, sheet=True),
        _m("TrimLift", "Lift enamel, machinery, rope, slats and concrete", repeat=2.0, size=2048, maps="TrimLift", scanned=True, sheet=True),
        _m("TrimSki", "Skis, bindings, poles and rack timber", repeat=2.0, size=2048, maps="TrimSki", scanned=True, sheet=True),
    ]
}


# --- noise ------------------------------------------------------------------------------------


def _smooth(t):
    return t * t * (3 - 2 * t)


def value_noise(size: int, cells: int, rng: np.random.Generator, stretch: tuple[int, int] = (1, 1), rows: int | None = None) -> np.ndarray:
    """Seamlessly tiling value noise in [0, 1]; stretch=(sx, sy) makes cells longer along an axis.

    `rows` computes only the first rows of the square: a strip of a large sheet."""
    cx, cy = max(1, cells // stretch[0]), max(1, cells // stretch[1])
    grid = rng.random((cy, cx))
    y = np.arange(size if rows is None else rows) * cy / size
    x = np.arange(size) * cx / size
    y0, x0 = np.floor(y).astype(int), np.floor(x).astype(int)
    fy, fx = _smooth(y - y0)[:, None], _smooth(x - x0)[None, :]
    y1, x1 = (y0 + 1) % cy, (x0 + 1) % cx
    a = grid[y0][:, x0]
    b = grid[y0][:, x1]
    c = grid[y1][:, x0]
    d = grid[y1][:, x1]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def fbm(size, cells, rng, octaves=5, gain=0.5, stretch=(1, 1), rows=None) -> np.ndarray:
    total, amp, norm = np.zeros((size if rows is None else rows, size)), 1.0, 0.0
    for octave in range(octaves):
        total += amp * value_noise(size, cells * (2**octave), rng, stretch, rows)
        norm += amp
        amp *= gain
    return total / norm


def voronoi(size: int, cells: int, rng: np.random.Generator, jitter=0.85, rows: int | None = None):
    """Tiling Worley cells: (distance to nearest, distance to second nearest, cell id) per pixel."""
    points = (np.arange(cells)[None, :, None] + 0.5 + (rng.random((cells, cells, 2)) - 0.5) * jitter)
    px = (np.arange(cells)[None, :] + 0.5 + (rng.random((cells, cells)) - 0.5) * jitter)
    py = (np.arange(cells)[:, None] + 0.5 + (rng.random((cells, cells)) - 0.5) * jitter)
    del points
    coords = np.arange(size) * cells / size
    yy, xx = np.meshgrid(coords[:rows], coords, indexing="ij")
    cy, cx = np.floor(yy).astype(int), np.floor(xx).astype(int)
    best = np.full(yy.shape, np.inf)
    second = np.full(yy.shape, np.inf)
    ident = np.zeros(yy.shape, dtype=np.int64)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            ny, nx = cy + dy, cx + dx
            wy, wx = ny % cells, nx % cells
            fy = py[wy, wx] + (ny - wy)
            fx = px[wy, wx] + (nx - wx)
            d = np.hypot(yy - fy, xx - fx)
            closer = d < best
            second = np.where(closer, best, np.minimum(second, d))
            ident = np.where(closer, wy * cells + wx, ident)
            best = np.where(closer, d, best)
    return best, second, ident


def normal_from_height(height: np.ndarray, strength: float) -> np.ndarray:
    """OpenGL-convention tangent-space normal (green = +V) from a tiling height field."""
    dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5
    dy = (np.roll(height, 1, axis=0) - np.roll(height, -1, axis=0)) * 0.5
    nx, ny, nz = -dx * strength, -dy * strength, np.ones_like(height)
    length = np.sqrt(nx * nx + ny * ny + nz * nz)
    return np.stack([nx / length, ny / length, nz / length], axis=-1) * 0.5 + 0.5


def _filtered_rows(data: np.ndarray) -> bytes:
    """Each row with the PNG filter that leaves the smallest differences: up to a fifth less than one filter for all."""
    here = data.astype(np.int16)
    left, up, corner = np.zeros_like(here), np.zeros_like(here), np.zeros_like(here)
    left[:, 1:], up[1:], corner[1:, 1:] = here[:, :-1], here[:-1], here[:-1, :-1]
    guess = left + up - corner
    a, b, c = np.abs(guess - left), np.abs(guess - up), np.abs(guess - corner)
    paeth = np.where((a <= b) & (a <= c), left, np.where(b <= c, up, corner))
    tried = np.stack([(here - p).astype(np.uint8) for p in (np.zeros_like(here), left, up, (left + up) // 2, paeth)])
    best = np.abs(tried.astype(np.int8).astype(np.int32)).sum((2, 3)).argmin(0)
    return b"".join(bytes([best[y]]) + tried[best[y], y].tobytes() for y in range(len(data)))


def write_png(path: Path, rgb: np.ndarray, best_filter: bool = False) -> None:
    """A deterministic 8-bit RGB PNG; row 0 is the top of the image (glTF UV v = 0).

    `best_filter` picks a filter per row; the synthesised sets keep Sub, or their committed files would change."""
    data = (np.clip(rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
    height, width, _ = data.shape
    filtered = data.copy()
    filtered[:, 1:] = data[:, 1:] - data[:, :-1]  # Sub filter: compresses grain well

    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    rows = _filtered_rows(data) if best_filter else b"".join(b"\x01" + row.tobytes() for row in filtered)
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def _rgb(*channels):
    return np.stack(channels, axis=-1)


def _lerp(a, b, t):
    t = t[..., None] if np.ndim(t) == 2 else t
    return np.asarray(a) * (1 - t) + np.asarray(b) * t


# --- surfaces ---------------------------------------------------------------------------------
# Each returns (color, height, roughness, metalness, occlusion) at `size`, all tiling.


def painted_steel(size, rng):
    wear = fbm(size, 10, rng, octaves=6)
    speck = fbm(size, 64, rng, octaves=3)
    chips = np.clip((wear + 0.45 * speck - 0.93) * 14, 0, 1)  # paint lost to primer
    rust = np.clip((wear + 0.40 * speck - 0.99) * 16, 0, 1)  # primer lost to rust
    streak = value_noise(size, 40, rng, stretch=(1, 20))  # weathering runs downward
    paint = 0.80 + 0.06 * (fbm(size, 12, rng) - 0.5) - 0.07 * streak * (1 - chips)
    color = _lerp(_rgb(paint, paint, paint * 0.985), [0.36, 0.13, 0.08], chips)
    color = _lerp(color, [0.26, 0.12, 0.06], rust)
    height = 0.6 * (1 - chips) + 0.05 * speck
    rough = 0.42 + 0.10 * speck + 0.30 * chips + 0.12 * rust
    metal = 0.15 * chips * (1 - rust)
    occ = 1 - 0.25 * chips * (1 - rust)
    return color, height, rough, metal, occ


def galvanised_steel(size, rng):
    d1, d2, ident = voronoi(size, 22, rng)
    spangle = (ident * 0.6180339887 % 1.0)
    tone = 0.56 + 0.10 * spangle + 0.05 * (fbm(size, 16, rng) - 0.5)
    whiteRust = 0.45 * np.clip((fbm(size, 5, rng) - 0.72) * 5, 0, 1)
    color = _lerp(_rgb(tone, tone * 1.01, tone * 1.02), [0.78, 0.78, 0.74], whiteRust)
    height = 0.2 * spangle + 0.4 * np.clip((d2 - d1) * 6, 0, 1)
    rough = 0.30 + 0.18 * spangle + 0.35 * whiteRust
    metal = 1.0 - 0.6 * whiteRust
    return color, height, rough, metal, np.ones_like(tone)


def larch_boards(size, rng, boards=10):
    u = np.arange(size)[None, :] / size * boards
    board = np.floor(u).astype(int) % boards
    across = u - np.floor(u)
    gap = np.clip((np.minimum(across, 1 - across) - 0.012) * 70, 0, 1)
    tone = (np.arange(boards) * 0.381966 % 1.0)[board]
    grain = value_noise(size, 140, rng, stretch=(1, 30)) * 0.6 + value_noise(size, 60, rng, stretch=(1, 12)) * 0.4
    knots = np.clip(1 - voronoi(size, 9, rng)[0] * 7.5, 0, 1) ** 3
    silver = np.clip(fbm(size, 4, rng, stretch=(1, 3)) * 1.6 - 0.45 + 0.25 * (tone - 0.5), 0, 1)
    brown = _lerp([0.36, 0.22, 0.13], [0.47, 0.31, 0.19], tone[..., None] * np.ones((size, 1, 1)))
    grey = np.array([0.42, 0.40, 0.37])
    base = _lerp(brown, grey, silver * 0.85)
    base = base * (0.82 + 0.30 * grain[..., None]) * (1 - 0.45 * knots[..., None])
    color = base * (0.25 + 0.75 * gap[..., None])
    height = gap * (0.7 + 0.25 * grain) - 0.3 * knots
    rough = 0.78 + 0.12 * grain - 0.08 * knots
    occ = 0.35 + 0.65 * gap
    return color, height, rough, np.zeros_like(rough), occ


def larch_shingles(size, rng, rows=12):
    v = np.arange(size)[:, None] / size * rows
    row = np.floor(v).astype(int) % rows
    within = v - np.floor(v)  # 0 at the row's top (under the row above), 1 at its exposed butt
    offset = (np.arange(rows) * 0.618 % 1.0)[row]
    widths = 7 + (np.arange(rows) % 3)
    u = np.arange(size)[None, :] / size
    column = (u + offset) * widths[row]
    shingle = np.floor(column).astype(int)
    across = column - shingle
    seam = np.clip((np.minimum(across, 1 - across) - 0.02) * 60, 0, 1)
    ident = (row * 31 + shingle * 17) % 97
    tone = (ident * 0.6180339887) % 1.0
    grain = value_noise(size, 200, rng, stretch=(30, 1)) * 0.5 + value_noise(size, 120, rng, stretch=(1, 8)) * 0.5
    grain = value_noise(size, 220, rng, stretch=(1, 14)) * 0.7 + 0.3 * grain
    weather = np.clip(fbm(size, 5, rng) * 1.4 - 0.2, 0, 1)
    brown = _lerp([0.30, 0.20, 0.13], [0.42, 0.30, 0.20], tone)
    grey = np.array([0.38, 0.36, 0.33])
    base = _lerp(brown, grey, weather * 0.8) * (0.85 + 0.25 * grain[..., None])
    butt = np.clip((within - 0.88) * 14, 0, 1)  # shadow under the next row's butt edge
    shade = (0.35 + 0.65 * seam) * (1 - 0.55 * butt) * (0.75 + 0.25 * within)
    color = base * shade[..., None]
    height = within * 0.8 * seam + 0.1 * grain - 0.8 * butt
    rough = 0.80 + 0.12 * grain
    occ = (0.4 + 0.6 * seam) * (1 - 0.5 * butt)
    return color, height, rough, np.zeros_like(rough), occ


def fieldstone(size, rng):
    d1, d2, ident = voronoi(size, 9, rng, jitter=0.9)
    edge = d2 - d1
    mortar = np.clip((0.045 - edge) * 40, 0, 1)
    tone = (ident * 0.6180339887) % 1.0
    tint = (ident * 0.3819660113) % 1.0
    detail = fbm(size, 40, rng, octaves=4)
    stone = _lerp([0.44, 0.42, 0.39], [0.58, 0.54, 0.48], tone) * _lerp([1.0, 1.0, 1.0], [1.04, 0.98, 0.92], tint)
    stone = stone * (0.82 + 0.3 * detail[..., None])
    lichen = np.clip((fbm(size, 10, rng) - 0.68) * 6, 0, 1) * (1 - mortar)
    stone = _lerp(stone, [0.52, 0.50, 0.34], lichen * 0.5)
    color = _lerp(stone, [0.40, 0.38, 0.35], mortar)
    bulge = np.clip(edge * 4.0, 0, 1) ** 0.5
    height = bulge * (1 - mortar) + 0.15 * detail
    rough = 0.72 + 0.14 * detail + 0.08 * mortar
    occ = 0.45 + 0.55 * np.clip(edge * 9, 0, 1)
    return color, height, rough, np.zeros_like(rough), occ


def lime_plaster(size, rng):
    broad = fbm(size, 4, rng, octaves=4)
    fine = fbm(size, 64, rng, octaves=3)
    tone = 0.84 + 0.06 * (broad - 0.5) + 0.03 * (fine - 0.5)
    color = _rgb(tone, tone * 0.98, tone * 0.93)
    height = 0.5 * broad + 0.3 * fine
    return color, height, 0.88 + 0.08 * fine, np.zeros_like(tone), np.ones_like(tone)


def snow(size, rng):
    drift = fbm(size, 5, rng, octaves=5)
    crust = fbm(size, 90, rng, octaves=3)
    tone = 0.90 + 0.05 * (drift - 0.5) + 0.03 * (crust - 0.5)
    color = _rgb(tone * 0.97, tone * 0.985, tone)
    height = drift + 0.25 * crust
    rough = 0.55 + 0.20 * crust
    return color, height, rough, np.zeros_like(tone), np.ones_like(tone)


def snow_dusted(surface, size, rng, cover=0.55):
    """A surface with snow lying in its high, upward parts and blown into broad drifts."""
    color, height, rough, metal, occ = surface(size, rng)
    h = (height - height.min()) / max(1e-6, float(np.ptp(height)))
    drift = fbm(size, 5, rng, octaves=5)
    grain = fbm(size, 80, rng, octaves=2)
    mask = np.clip((0.55 * h + 0.75 * drift + 0.15 * grain - (1.25 - cover)) * 6, 0, 1)
    color = _lerp(color, [0.88, 0.90, 0.93], mask)
    height = height + 0.6 * mask * drift
    rough = rough * (1 - mask) + 0.62 * mask
    metal = metal * (1 - mask)
    occ = occ * (1 - mask) + mask
    return color, height, rough, metal, occ


SURFACES = {
    "PaintedSteel": (painted_steel, 2.0),
    "GalvanisedSteel": (galvanised_steel, 1.5),
    "LarchBoards": (larch_boards, 4.0),
    "LarchShingles": (larch_shingles, 5.0),
    "Fieldstone": (fieldstone, 5.0),
    "LimePlaster": (lime_plaster, 1.2),
    "Snow": (snow, 1.5),
    "LarchShinglesSnow": (lambda s, r: snow_dusted(larch_shingles, s, r, cover=0.62), 5.0),
    "FieldstoneSnow": (lambda s, r: snow_dusted(fieldstone, s, r, cover=0.30), 5.0),
    "PaintedSteelSnow": (lambda s, r: snow_dusted(painted_steel, s, r, cover=0.30), 2.0),
}


@dataclass
class TextureSet:
    name: str
    size: int
    files: list[str] = field(default_factory=list)


def map_sets() -> dict[str, int]:
    """Each synthesised set and its size (the largest budget among the materials sharing it)."""
    sets: dict[str, int] = {}
    for material in LIBRARY.values():
        if material.textured and not material.scanned:
            sets[material.maps] = max(sets.get(material.maps, 0), material.size)
    return sets


def import_settings(kind: str) -> str:
    """The .oloimport text of a Color, Normal or ORM map."""
    fmt, space = {"Color": ("BC7", "sRGB"), "Normal": ("BC5", "Linear"), "ORM": ("BC7", "Linear")}[kind]
    return f"TextureImportSettings:\n  Version: 2\n  Format: {fmt}\n  ColorSpace: {space}\n  GenerateMips: true\n"


def bake_set(name: str, size: int, out: Path) -> list[str]:
    """Write <name>Color/Normal/ORM.png and their import settings into `out`; return the names."""
    surface, strength = SURFACES[name]
    seed = zlib.crc32(name.encode()) & 0xFFFFFFFF
    color, height, rough, metal, occ = surface(size, np.random.default_rng(seed))
    color = np.broadcast_to(color, (size, size, 3))
    height, rough, metal, occ = (np.broadcast_to(c, (size, size)) for c in (height, rough, metal, occ))
    files = {
        "Color": color,
        "Normal": normal_from_height(height, strength * size / 512),
        "ORM": _rgb(occ, rough, metal),
    }
    names = [f"{name}{kind}.png" for kind in files]
    for file, (kind, pixels) in zip(names, files.items()):
        write_png(out / file, pixels)
        (out / (file + ".oloimport")).write_text(import_settings(kind), encoding="utf-8", newline="\n")
    return names + [f + ".oloimport" for f in names]
