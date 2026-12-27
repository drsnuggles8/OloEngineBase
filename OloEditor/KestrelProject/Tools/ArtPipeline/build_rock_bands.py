"""Build KESTREL's long rock bands: whole faces of slate that join end to end (#2166).

    python build_rock_bands.py [--stage DIR] [--pin] [<Piece> ...]

Needs numpy, scipy, Pillow and meshoptimizer. No scan of a slate wall this long is free to use, so the wall is made of two
parts. Its big form is computed: layers that slant one way, ledges where a layer ends, a few joints across. The surface of every
plate comes from a scan of slate: every flat piece shows a part of it of its own, so the seams lie where the rock breaks.

Engine space: x along the wall, y up, the wall faces +Z. The origin is at the foot, at the left end. All pieces have the
same end, so any may follow any.
"""

from __future__ import annotations

import ctypes
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

import meshoptimizer
import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt, gaussian_filter, map_coordinates, median_filter

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import build_rocks as rocks  # noqa: E402
import kestrel_conifer as mesh_writer  # noqa: E402
from kestrel_publish import publish  # noqa: E402

OUT = rocks.OUT.parent / "Bands"
SCAN = "rock_face_01"
TURF = rocks.OUT.parent.parent.parent / "Terrain" / "Ground" / "Meadow_Color.jpg"
TURF_METRES = 2.0  # its size on the ground
LENGTH = 26.0
TURF_RISE = 3.6  # how much higher the turf ends than the edge: it runs back into a slope of 48 degrees
HIGH = 11.4 + TURF_RISE
DIP = np.radians(34.0)  # the slant of the layers
LEAN = np.tan(np.radians(16.0))
CELL = 13 / 624  # of the computed surface; divides half a band evenly
SHEET = (4096, 2048)
SCAN_STEP = 0.004
RISE = LENGTH * np.tan(DIP)
# Where one layer ends and the next begins, by height at the left end; then the set repeats, so that both ends join.
LAYERS = np.array([0.0, 4.3, 5.1, 7.3, 12.4, 13.4, 16.3, 16.95]) * RISE / 17.55
END = 3.0  # metres at each end that all pieces share


@dataclass(frozen=True)
class Band:
    seed: int
    ledge: float  # depth of a large ledge, metres
    joints: tuple[float, float]  # nearest and farthest distance of two joints across
    top: tuple[float, float]  # mean height of the edge, and how much it rises and falls
    broken: float  # how much of it lies in small pieces away from cracks, 0 to 1
    calm: tuple[float, float, float, float] | None = None  # one great plate: its middle (x, height), half its length and half its width
    runs_out: int = 0  # 1 or -1: it goes only half as far and runs out into the slope to the right or left; 2: to both sides, its origin in the middle
    under: float = 1.4  # how far it goes on below the ground
    triangles: int = 14000


BANDS = {
    "RockBandCalm": Band(11, 0.50, (11.0, 18.0), (9.0, 1.1), 0.35, (13.5, 4.9, 7.2, 2.7)),
    "RockBandSteps": Band(4, 1.25, (4.5, 11.0), (9.0, 1.45), 0.9),
    # Stands alone, so a foliage layer can plant it. That turns it up to 20 degrees off the slope, and an end may hang free.
    "RockOutcrop": Band(52, 0.9, (6.0, 12.0), (8.6, 0.8), 0.6, (12.0, 4.6, 5.0, 2.0), runs_out=2, under=5.0),
    "RockBandEndRight": Band(23, 0.7, (6.0, 12.0), (9.0, 0.9), 0.6, triangles=7500, runs_out=1),
    "RockBandEndLeft": Band(37, 0.7, (6.0, 12.0), (9.0, 0.9), 0.6, triangles=7500, runs_out=-1),
}


def waves(x, seed, parts=((1, 1.0), (2, 0.6), (3, 0.4), (5, 0.15))):
    """Irregular, about -1.5 to 1.5, the same at both ends."""
    r = np.random.default_rng(seed)
    return sum(a * np.sin(2 * np.pi * k * x / LENGTH + r.uniform(0, 2 * np.pi)) for k, a in parts)


def inside(x):
    """0 where all pieces are the same, 1 in the middle."""
    return rocks.smoothstep(0.5 * END, 1.6 * END, np.minimum(x, LENGTH - x))


# ---------------------------------------------------------------- the scan, seen straight on


def flatten_scan(pin: bool):
    """Height, slopes, colour and occlusion of the scan over its mean plane, one value every SCAN_STEP metres."""
    files = rocks.scan_files(SCAN, pin)
    position, normal, uv, face = rocks.surface(SCAN, files)
    face = face.astype(np.int64)
    a, b, c = (position[face[:, k]] for k in range(3))
    area = np.cross(b - a, c - a)
    out = area.sum(0) / np.linalg.norm(area.sum(0))
    along = np.cross([0, 1, 0], out)
    along /= np.linalg.norm(along)
    frame = np.stack([along, np.cross(out, along), out], 1)
    q, qn = position @ frame, normal @ frame
    low = q.min(0)
    nx, ny = (np.ceil((q.max(0) - low)[:2] / SCAN_STEP).astype(int) + 1)
    height = np.full((ny, nx), -np.inf)
    sheet_at, bent = np.zeros((ny, nx, 2)), np.zeros((ny, nx, 3))
    tangent, other = np.zeros((ny, nx, 3)), np.zeros((ny, nx, 3))
    for t in face[(area @ out) > 0]:
        p = (q[t] - low) / SCAN_STEP
        x0, y0 = np.floor(p[:, :2].min(0)).astype(int)
        x1, y1 = np.ceil(p[:, :2].max(0)).astype(int)
        gx, gy = np.meshgrid(np.arange(max(x0, 0), min(x1, nx - 1) + 1), np.arange(max(y0, 0), min(y1, ny - 1) + 1))
        e1, e2 = p[1, :2] - p[0, :2], p[2, :2] - p[0, :2]
        d = e1[0] * e2[1] - e1[1] * e2[0]
        if d < 1e-9:
            continue
        w1 = ((gx - p[0, 0]) * e2[1] - (gy - p[0, 1]) * e2[0]) / d
        w2 = ((gy - p[0, 1]) * e1[0] - (gx - p[0, 0]) * e1[1]) / d
        hit = (w1 >= -1e-6) & (w2 >= -1e-6) & (w1 + w2 <= 1 + 1e-6)
        if not hit.any():
            continue
        y, x = gy[hit], gx[hit]
        w = np.stack([1 - w1[hit] - w2[hit], w1[hit], w2[hit]], 1)
        z = w @ q[t, 2]
        front = z > height[y, x]
        y, x, w = y[front], x[front], w[front]
        height[y, x] = z[front]
        sheet_at[y, x] = w @ uv[t]
        bent[y, x] = w @ qn[t]
        du, dv = uv[t[1]] - uv[t[0]], uv[t[2]] - uv[t[0]]
        det = du[0] * dv[1] - du[1] * dv[0]
        if abs(det) > 1e-14:
            q1, q2 = q[t[1]] - q[t[0]], q[t[2]] - q[t[0]]
            tangent[y, x] = (q1 * dv[1] - q2 * du[1]) / det
            other[y, x] = (q2 * du[0] - q1 * dv[0]) / det
    known = np.isfinite(height)
    nearest = distance_transform_edt(~known, return_distances=False, return_indices=True)
    height, sheet_at, bent, tangent, other = (v[tuple(nearest)] for v in (height, sheet_at, bent, tangent, other))

    def sampled(kind):
        image = np.asarray(rocks.sheet(next(v for k, v in files.items() if f"_{kind}_" in k), 4096), np.float32)
        at = [(sheet_at[..., 1] % 1) * 4096 - 0.5, (sheet_at[..., 0] % 1) * 4096 - 0.5]
        return np.stack([map_coordinates(image[..., k], at, order=1, mode="wrap") for k in range(3)], -1)

    def unit(v):
        return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)

    colour, occlusion, relief = sampled("diff"), sampled("arm")[..., 0] / 255, sampled("nor_gl") / 127.5 - 1
    # glTF: V grows downward, green points against it
    fine = unit(unit(tangent) * relief[..., :1] - unit(other) * relief[..., 1:2] + unit(bent) * relief[..., 2:3])
    level = np.maximum(fine[..., 2], 0.25)
    slope = np.stack([-fine[..., 0] / level, -fine[..., 1] / level], -1)
    # The wall's own surface holds what is wider than this; the sheet holds the rest.
    slope -= np.stack([gaussian_filter(slope[..., k], 0.02 / SCAN_STEP) for k in range(2)], -1)
    smooth = median_filter(height[::4, ::4], 13)
    smooth = np.where(np.abs(height[::4, ::4] - smooth) > 0.035, smooth, height[::4, ::4])
    form = smooth - gaussian_filter(smooth, 0.10 / (4 * SCAN_STEP))  # larger forms are the wall's own: the scan's would swell like cushions
    return {"form": form, "slope": slope, "colour": colour, "occlusion": occlusion, "size": (nx * SCAN_STEP, ny * SCAN_STEP)}


# ---------------------------------------------------------------- the wall


def layer_height(x, s):
    """Height over the layer through the foot of the left end: the same value along a layer."""
    return s - x * np.tan(DIP) + 0.13 * waves(x, 1) + 0.025 * waves(3 * x, 7)


BORDERS = np.concatenate([LAYERS + RISE * m for m in range(-2, 3)])


def plates(band: Band, q, x):
    """How far the plate a point lies on stands out, the open joints between plates, and how broken the rock is beside them."""
    at = np.clip(np.searchsorted(BORDERS, q.ravel()).reshape(q.shape) - 1, 0, len(BORDERS) - 2)
    count = len(LAYERS)
    layer, above = at % count, q - BORDERS[at]
    out, crack, broken = (np.zeros_like(q) for _ in range(3))
    for k in range(count):
        m = layer == k
        if not m.any():
            continue
        common, own = np.random.default_rng(100 + k), np.random.default_rng(1000 * band.seed + k)
        wander = 0.09 * np.sin(2.3 * above[m] + k) + 0.05 * np.sin(6.1 * above[m] + 2 * k) + 0.025 * np.sin(17 * above[m])
        slant = (x[m] + above[m] * np.tan(np.radians(common.uniform(-12, 38))) + wander) % LENGTH
        first, last = common.uniform(4.6, 7.0), LENGTH - common.uniform(4.6, 7.0)
        cuts = [first]
        while (following := cuts[-1] + own.uniform(*band.joints)) < last - 0.6 * band.joints[0]:
            cuts.append(following)
        cuts = np.array([*cuts, last])
        size = len(cuts)
        cell = np.searchsorted(cuts, slant) % size
        # The plate across the ends (cell 0) and the joints beside it are the same in all pieces.
        stand, tip = (np.concatenate([[draw(common)], own_draw]) for draw, own_draw in (
            (lambda g: g.uniform(-0.15, 0.15), own.uniform(-0.15, 0.15, size - 1)), (lambda g: g.normal(0, 0.022), own.normal(0, 0.022, size - 1))))  # fmt: skip
        deep = np.concatenate([[common.uniform()], own.uniform(size=size - 2), [common.uniform()]])  # of the joint after each plate
        beyond = (slant - np.concatenate([[cuts[-1] - LENGTH], cuts[:-1]])[cell]) % LENGTH
        before = (cuts[cell] - slant) % LENGTH
        near, deep = np.minimum(beyond, before), np.where(before < beyond, deep[cell], deep[cell - 1])
        out[m] = stand[cell] + tip[cell] * (near - 2)
        gape = 0.55 + 0.45 * np.sin(1.7 * above[m] + 5 * k)  # it opens and closes again
        crack[m] = np.exp(-((near / (0.02 + 0.04 * gape)) ** 2)) * (0.03 + 0.38 * deep * gape)
        broken[m] = np.exp(-near / 0.35) * (0.4 + 0.6 * deep)
    return out, crack, broken


def splinters(q, x, seed, own_seed, thick, long):
    """Flat pieces in rows along the layers, as slate breaks. Rows and edges are straight; both ends of the wall fit.

    `thick`, `long`: the mean size of a piece. Gives how far each stands out (-1 to 1), the place on it (along and across the
    layer, metres) and three numbers of its own. Pieces near an end draw theirs from `seed`, all others from `own_seed`."""
    r, own = np.random.default_rng(seed), np.random.default_rng(own_seed)
    rows = [0.0]
    while rows[-1] < RISE - 0.5 * thick:
        rows.append(rows[-1] + thick * np.exp(r.normal(0, 0.55)))
    rows = np.array(rows) * RISE / rows[-1]
    over = q % RISE
    row = np.clip(np.searchsorted(rows, over, "right") - 1, 0, len(rows) - 2)
    value, along, lots = np.zeros_like(q), np.zeros_like(q), np.zeros((*q.shape, 3))
    for k in range(len(rows) - 1):
        cuts = np.cumsum(long * np.exp(r.normal(0, 0.6, int(4 * LENGTH / long) + 4)))
        cuts = cuts[: max(2, np.searchsorted(cuts, LENGTH - 0.3 * long))]
        lean, numbers, mine = np.tan(np.radians(r.uniform(-25, 45))), r.uniform(size=(6, len(cuts))), own.uniform(size=(6, len(cuts)))
        first = np.concatenate([[cuts[-1] - LENGTH], cuts[:-1]])
        numbers = np.where((first > END + 1.2) & (cuts < LENGTH - END - 1.2), mine, numbers)
        m = row == k
        if not m.any():
            continue
        slant = (x[m] + (over[m] - rows[k]) * lean) % LENGTH
        piece = np.searchsorted(cuts, slant) % len(cuts)
        beyond, wide = (slant - first[piece]) % LENGTH, (cuts - first)[piece]
        stand, tip, tilt, *rest = (v[piece] for v in numbers)
        # Each is a plane of its own, tipped a little.
        value[m] = 2 * stand - 1 + (tip - 0.5) * (beyond / wide - 0.5) + 1.4 * (tilt - 0.5) * ((over[m] - rows[k]) / (rows[k + 1] - rows[k]) - 0.5)
        along[m] = beyond / np.cos(DIP)
        lots[m] = np.stack(rest, 1)
    return value, along, (over - rows[row]) * np.cos(DIP), lots


def calmness(band: Band, x, s):
    """1 on the great plate, 0 off it; its edges run along the layers and across them."""
    if band.calm is None:
        return np.zeros_like(x)
    dx, ds = x - band.calm[0], s - band.calm[1]
    along, across = dx * np.cos(DIP) + ds * np.sin(DIP), ds * np.cos(DIP) - dx * np.sin(DIP)
    along = along + 0.5 * across + 0.25 * np.sin(1.9 * across)
    inner = np.minimum(band.calm[2] - np.abs(along), band.calm[3] - np.abs(across) - 0.08 * np.sin(0.8 * along))
    return rocks.smoothstep(0.0, 0.35, inner)


SIZES = ((1.10, 4.2, 0.10), (0.34, 1.3, 0.085), (0.12, 0.45, 0.04))  # of pieces: thick, long, how far they stand out


def on_scan(band: Band, q, x, tread):
    """Where on the scan a point looks: every large piece has a part of it of its own, its lines straight along the layer."""
    _, along, across, lots = splinters(q, x, 300, 300 + 10 * band.seed, *SIZES[0][:2])
    scale = 1.5 + 0.4 * lots[..., 2]
    back = np.where(lots[..., 0] > 0.5, -1.0, 1.0)

    def place(value, lot, low, high, extent):
        """From a start of the piece's own; what would run off the good part goes to and fro."""
        width = (high - low) * extent
        phase = (value / scale / width + lot) % 2
        return low * extent + width * np.where(phase > 1, 2 - phase, phase), np.where(phase > 1, -1.0, 1.0)

    u, su = place(along * back, lots[..., 0] * 5 % 1, 0.17, 0.83, WIDTHS[0])
    v, sv = place(across + tread, lots[..., 1] * 0.6, 0.15, 0.80, WIDTHS[1])
    return {"u": u, "v": v, "su": su * back, "sv": sv, "scale": scale}


WIDTHS = (1.0, 1.0)  # of the scan, set once it is read


def look(image, u, v, step):
    return map_coordinates(image, [v / step, u / step], order=1, mode="nearest")


def steps(band: Band, q, x):
    """The ledges: how far the wall has stepped back, the shadow line under each, how near one is, and the way over it for the scan."""
    thick = np.diff(np.append(LAYERS, RISE))
    back, notch, beside, tread = (np.zeros_like(q) for _ in range(4))
    middle = inside(x)
    for n, border in enumerate(BORDERS):
        if border > q.max() + 1:
            continue
        k = n % len(LAYERS)
        large = thick[k - 1] > 2.0

        def swell(seed):
            r = np.random.default_rng(seed)
            return np.clip(0.55 + 0.75 * np.sin(2 * np.pi * x / LENGTH * r.integers(1, 3) + r.uniform(0, 2 * np.pi)), -0.22, 1.2)

        depth = swell(500 + k) * (1 - middle) * (0.8 if large else 0.25) + swell(band.seed * 77 + k) * middle * (band.ledge if large else 0.25)
        way = q - border
        passed = np.clip(way / (0.05 + 0.24 * np.abs(depth)), 0, 1)  # its top falls outwards by about 14 degrees
        back += depth * passed
        tread += np.where(way > 0, (passed - 1) * depth, 0)  # nothing on the plates themselves
        notch += 0.10 * np.exp(-(((way + 0.03) / 0.04) ** 2)) * np.clip(depth / 0.5, 0.2, 1)
        beside = np.maximum(beside, np.exp(-np.abs(way) / 0.45) * np.clip(depth / 0.5, 0.25, 1))
    return back, notch, beside, tread


def wall(band: Band, scan, end=None):
    """How far the wall lies behind its foot line, over x and height, with everything the sheet needs."""
    x = np.linspace(0, LENGTH, round(LENGTH / CELL) + 1)
    s = np.arange(-band.under, HIGH, CELL)
    gx, gs = np.meshgrid(x, s)
    q = layer_height(gx, gs)
    middle = inside(gx)
    ledges, notch, beside, tread = steps(band, q, gx)
    ledges += (ledges[:, :1] - ledges[:, -1:]).mean() * gx / LENGTH
    blur = (2.4 / CELL, 2.0 / CELL)
    rest = gaussian_filter(np.maximum(gs, 0) * LEAN - ledges, blur, mode=("nearest", "wrap"))
    form = ledges + rest - 0.16 * waves(gx + 0.4 * gs, 9)
    plate, crack, beside_joints = plates(band, q, gx)
    spot = on_scan(band, q, gx, tread)
    calm = calmness(band, gx, gs)
    relief = look(scan["form"], spot["u"], spot["v"], 4 * SCAN_STEP) * spot["scale"] * (1 - 0.65 * calm)
    top = band.top[0] + band.top[1] * (waves(x, 21) * (1 - inside(x)) + waves(x, band.seed + 40) * inside(x)) * 0.62
    if band.runs_out:
        left = {1: x, -1: LENGTH - x, 2: np.maximum(np.abs(x - LENGTH / 2) * 1.12 - 1.5, 0)}[band.runs_out]  # metres from the end that joins
        again = 1 - rocks.smoothstep(16, 24, left)  # the half that is cut off comes back to the common end
        top += (0.5 - band.under - top) * np.clip(rocks.smoothstep(1.0, 14.5, left) * 1.12 + 0.05 * waves(2 * x, band.seed) * rocks.smoothstep(2, 5, left), 0, 1.05) * again
        form += 1.6 * rocks.smoothstep(4, 13, left) * again
    # Where the rock is broken small: along ledges and joints, at the foot, and in some patches. Elsewhere it is one plane.
    patches = waves(gx + 0.7 * gs, 31) * (1 - middle) + waves(gx + 0.7 * gs, band.seed + 60) * middle
    broken = np.clip(0.9 * beside + 0.8 * beside_joints + 0.7 * rocks.smoothstep(1.7, 0.2, gs) + band.broken * rocks.smoothstep(0.5, 1.3, patches), 0, 1)
    broken *= 1 - calm
    pieces = -0.10 * calm  # it lies a little deeper: what lay on it has slid off
    for number, (*size, high) in enumerate(SIZES):
        share = np.maximum(0.25 * (1 - 0.7 * calm) if number == 0 else 0, rocks.smoothstep(0.20 + 0.15 * number, 0.45 + 0.15 * number, broken))
        pieces += high * share * splinters(q, gx, 300 + number, 300 + number + 10 * band.seed, *size)[0]
    depth = form + notch - plate - relief - pieces + crack
    depth = gaussian_filter(depth, 0.5, mode=("nearest", "wrap"))
    # Turf: a ragged lip that hangs a little over the edge and runs back from it into the hill.
    rag = top + 0.10 * waves(3 * x, 51) + 0.07 * waves(9 * x, 52) + 0.05 * waves(25 * x, 53)
    over = gs - rag
    even = gaussian_filter(rag, 0.6 / CELL, mode="wrap")
    brow = gaussian_filter(np.array([np.interp(a - 0.1, s, depth[:, k]) for k, a in enumerate(even)]), 0.6 / CELL, mode="wrap")
    lawn = brow - 0.22 + 1.7 * np.maximum(gs - even - 0.10, 0) + 0.12 * np.clip(1 - over / 0.12, 0, 1) + 0.05 * waves(2 * gx + 5 * gs, 55)
    turf = over > 0
    depth = np.where(turf, np.minimum(lawn, depth + 4 * np.maximum(over, 0)), depth)
    if end is None:
        end = depth[:, 0].copy()
    if band.runs_out != 2:
        fade = 1 - rocks.smoothstep(0, END, x)
        depth += (end - depth[:, 0])[:, None] * fade + (end - depth[:, -1])[:, None] * fade[::-1]
    # The sheet follows the surface, so that nothing stretches on a ledge or on the turf.
    broad = gaussian_filter(depth, 0.05 / CELL, mode=("nearest", "wrap"))
    weight = np.where((gs < -0.25) & (band.runs_out != 2), 0.3, np.where(over > 0.3, 0.13, 1.0))  # below the ground, and the turf behind the edge
    arc = np.cumsum(np.hypot(CELL, np.diff(broad, axis=0, prepend=broad[:1])) * weight, 0)
    arc = gaussian_filter(arc - arc[round(band.under / CELL)][None], (0, 0.08 / CELL), mode=("nearest", "wrap"))
    return {"x": x, "s": s, "depth": depth, "arc": arc, "top": top, "end": end, "over": over}


def extent(band: Band) -> tuple[float, float]:
    half = LENGTH / 2
    return {0: (0.0, LENGTH), 1: (0.0, half), -1: (half, LENGTH), 2: (0.0, LENGTH)}[band.runs_out]


def geometry(band: Band, field):
    x, s, depth, arc = (field[k] for k in ("x", "s", "depth", "arc"))
    gx, gs = np.meshgrid(x, s)
    dx, ds = np.gradient(gaussian_filter(field["depth"], 1.5, mode=("nearest", "wrap")), CELL)[::-1]
    normal = np.stack([dx, ds, np.ones_like(dx)], -1)  # position is (x, s, -depth)
    normal[:, -1] = normal[:, 0] = (normal[:, 0] + normal[:, -1]) / 2
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    low, high = extent(band)
    uv = np.stack([(gx - low) / (high - low), 1 - (arc - held(band)[0]) / (held(band)[1] - held(band)[0])], -1)
    position = np.stack([gx, gs, -depth], -1)
    number = np.arange(gx.size).reshape(gx.shape)
    a, b, c, d = number[:-1, :-1], number[:-1, 1:], number[1:, 1:], number[1:, :-1]
    keep = gs[:-1, :-1] < field["top"][None, :-1] + TURF_RISE
    keep &= (gx[:-1, :-1] > low - 1e-6) & (gx[:-1, 1:] < high + 1e-6)
    face = np.concatenate([np.stack([a, b, c], -1)[keep], np.stack([a, c, d], -1)[keep]]).astype(np.uint32)
    position, normal, uv = position.reshape(-1, 3), normal.reshape(-1, 3), uv.reshape(-1, 2)
    used, face = np.unique(face, return_inverse=True)
    position, normal, uv, face = position[used], normal[used], uv[used], face.reshape(-1, 3).astype(np.uint32)
    lock = ((position[:, 0] < 1e-6) | (position[:, 0] > LENGTH - 1e-6)).astype(np.uint8)
    size = ctypes.c_size_t
    into = np.zeros(face.size, np.uint32)
    count = meshoptimizer.simplify_with_attributes(
        into, face.reshape(-1), position.astype(np.float32), np.ascontiguousarray(np.concatenate([normal, uv], 1).astype(np.float32)),
        np.array([0.25, 0.25, 0.25, 0.5, 0.5], np.float32), vertex_lock=lock, index_count=size(face.size),
        vertex_count=size(len(position)), vertex_positions_stride=size(12), vertex_attributes_stride=size(20),
        attribute_count=size(5), target_index_count=size(band.triangles * 3), target_error=ctypes.c_float(0.2))  # fmt: skip
    used, index = np.unique(into[:count], return_inverse=True)
    return position[used] - [LENGTH / 2 if band.runs_out == 2 else low, 0, 0], normal[used], uv[used], index.reshape(-1)


ARC = (-0.75, 12.65)  # and for a piece that hangs free (-5.4, 11.6); metres of surface the sheet holds, from below the ground up over the brow; what is hardly seen counts for less


def held(band: Band) -> tuple[float, float]:
    return (-5.4, 11.6) if band.runs_out == 2 else ARC


def smooth_frame(position, normal, uv, index, size):
    """The reduced mesh's normal at every texel: the sheet's slopes are measured from it."""
    into = np.zeros((size[1], size[0], 3), np.float32)
    known = np.zeros((size[1], size[0]), bool)
    for t in index.reshape(-1, 3).astype(np.int64):
        p = uv[t] * size - 0.5
        x0, y0 = np.floor(p.min(0)).astype(int)
        x1, y1 = np.ceil(p.max(0)).astype(int)
        gx, gy = np.meshgrid(np.arange(max(x0, 0), min(x1, size[0] - 1) + 1), np.arange(max(y0, 0), min(y1, size[1] - 1) + 1))
        e1, e2 = p[1] - p[0], p[2] - p[0]
        d = e1[0] * e2[1] - e1[1] * e2[0]
        if abs(d) < 1e-9:
            continue
        w1 = ((gx - p[0, 0]) * e2[1] - (gy - p[0, 1]) * e2[0]) / d
        w2 = ((gy - p[0, 1]) * e1[0] - (gx - p[0, 0]) * e1[1]) / d
        hit = (w1 >= -1e-4) & (w2 >= -1e-4) & (w1 + w2 <= 1 + 1e-4)
        into[gy[hit], gx[hit]] = np.stack([1 - w1[hit] - w2[hit], w1[hit], w2[hit]], 1) @ normal[t]
        known[gy[hit], gx[hit]] = True
    near = distance_transform_edt(~known, return_distances=False, return_indices=True)
    into = into[tuple(near)]
    return into / np.maximum(np.linalg.norm(into, axis=-1, keepdims=True), 1e-9)


def sheets(band: Band, field, scan, low_poly):
    """Colour and normal of the wall over (x, length of surface)."""
    low, high = extent(band)
    wide, tall = round(SHEET[0] * (high - low) / LENGTH), SHEET[1]
    x = low + (np.arange(wide) + 0.5) / wide * (high - low)
    bottom, upper = held(band)
    arc = upper - (np.arange(tall) + 0.5) / tall * (upper - bottom)
    heights = np.stack([np.interp(arc, column, field["s"]) for column in field["arc"].T], 1).astype(np.float32)
    s = map_coordinates(heights, np.broadcast_arrays(np.arange(tall)[:, None], x / CELL), order=1, mode="nearest").astype(np.float64)
    gx, ga = np.broadcast_to(x, s.shape), np.broadcast_to(arc[:, None], s.shape)
    at = [(s - field["s"][0]) / CELL, gx / CELL]

    def wall_value(image):
        return map_coordinates(image, at, order=1, mode="nearest")

    spot = on_scan(band, layer_height(gx, s), gx, steps(band, layer_height(gx, s), gx)[3])
    depth = field["depth"]
    dx, ds = np.gradient(depth, CELL)[::-1]
    dx, ds = wall_value(dx), wall_value(ds)
    one = np.ones_like(dx)

    def unit(v):
        return v / np.linalg.norm(v, axis=-1, keepdims=True)

    up, side = unit(np.stack([0 * one, one, -ds], -1)), unit(np.stack([one, 0 * one, -dx], -1))
    normal = unit(np.stack([dx, ds, one], -1))
    calm = calmness(band, gx, s)
    fine = np.stack([look(scan["slope"][..., k], spot["u"], spot["v"], SCAN_STEP) for k in range(2)], -1) * (1 - 0.45 * calm)[..., None]
    along, across = fine[..., 0] * spot["su"], fine[..., 1] * spot["sv"]
    to_side, to_up = along * np.cos(DIP) - across * np.sin(DIP), along * np.sin(DIP) + across * np.cos(DIP)
    normal = unit(normal - side * to_side[..., None] - up * to_up[..., None])
    base = smooth_frame(*low_poly, (wide, tall))
    tangent = unit(np.stack([base[..., 2], 0 * one, -base[..., 0]], -1))  # along x on the reduced surface
    other = np.cross(base, tangent)
    relief = np.stack([(normal * v).sum(-1) for v in (tangent, other, base)], -1)
    relief[..., 2] = np.maximum(relief[..., 2], 0.15)
    relief = np.clip(np.round((unit(relief) * 0.5 + 0.5) * 255), 0, 255).astype(np.uint8)

    colour = np.stack([look(scan["colour"][..., k], spot["u"], spot["v"], SCAN_STEP) for k in range(3)], -1)
    # Every plate comes from a brighter or darker part of the scan: keep half of that.
    grey = colour @ rocks.GREY
    local = gaussian_filter(grey, 0.25 * SHEET[0] / LENGTH, mode="nearest")
    quiet = np.maximum(grey, 0.80 * local) * (1 - 0.35) + 0.35 * local
    colour *= (1 + calm * (quiet / np.maximum(grey, 1) - 1))[..., None]
    grey = colour @ rocks.GREY
    hollow = sum(np.clip((depth - gaussian_filter(depth, r / CELL, mode=("nearest", "wrap"))) / r, 0, None) for r in (0.06, 0.2, 0.6))
    shade = (0.60 + 0.40 * np.maximum(look(scan["occlusion"], spot["u"], spot["v"], SCAN_STEP), 0.8 * calm)) * np.exp(-0.7 * wall_value(hollow))
    colour = grey[..., None] + (colour - grey[..., None]) * rocks.SATURATION
    broad = gaussian_filter(grey, 0.9 * SHEET[0] / LENGTH, mode="nearest")
    colour = colour * (0.35 + 0.65 * broad.mean() / broad)[..., None] * shade[..., None]
    colour = colour * rocks.MEAN / colour.mean((0, 1))
    grass = np.asarray(Image.open(TURF).convert("RGB"), np.float32)
    back = np.where(wall_value(field["over"]) > 0, wall_value(depth), 0) + s
    across = [back % TURF_METRES / TURF_METRES * grass.shape[0], gx * (round(LENGTH / TURF_METRES) / LENGTH) % 1 * grass.shape[1]]
    grass = np.stack([map_coordinates(grass[..., k], across, order=1, mode="wrap") for k in range(3)], -1)
    over = wall_value(field["over"]) + 0.05 * (grass @ rocks.GREY / 90 - 1)
    colour = colour + (grass * np.clip(0.55 + over / 0.3, 0.55, 1)[..., None] - colour) * np.clip(over / 0.03 + 0.5, 0, 1)[..., None]
    return Image.fromarray(np.clip(colour, 0, 255).astype(np.uint8)), Image.fromarray(relief)


def build(name: str, band: Band, scan, end, stage: Path) -> list[str]:
    field = wall(band, scan, end)
    low_poly = geometry(band, field)
    position, normal, uv, index = low_poly
    images = [f"{name}_Color.jpg", f"{name}_Normal.jpg"]
    material = {"pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0, "roughnessFactor": 0.95},
                "normalTexture": {"index": 1}}  # fmt: skip
    mesh_writer.write_gltf(mesh_writer.Mesh(list(position), list(normal), list(uv), {name: index}), stage / f"{name}.gltf", 1.0, {name: material}, images)
    for image, path, settings in zip(sheets(band, field, scan, low_poly), images, (rocks.IMPORT_COLOUR, rocks.IMPORT_NORMAL), strict=True):
        image.save(stage / path, quality=90, subsampling=0, optimize=True)
        (stage / f"{path}.oloimport").write_text(settings, encoding="utf-8", newline="\n")
    (stage / f"{name}.gltf.oloimport").write_text(rocks.IMPORT_MESH, encoding="utf-8", newline="\n")
    used = position[np.unique(index)]
    low, high = used.min(0), used.max(0)
    print(f"{name}: {len(index) // 3} triangles, x[{low[0]:.2f}, {high[0]:.2f}] y[{low[1]:.2f}, {high[1]:.2f}] z[{low[2]:.2f}, {high[2]:.2f}], "
          f"sheet from {uv[index, 1].min():.3f} to {uv[index, 1].max():.3f}", flush=True)  # fmt: skip
    return [f"{name}.gltf", f"{name}.bin", f"{name}.gltf.oloimport", *images, *(f"{image}.oloimport" for image in images)]


def main() -> int:
    global WIDTHS
    args = sys.argv[1:]
    staged = Path(args.pop(args.index("--stage") + 1)).resolve() if "--stage" in args else None
    wanted = [a for a in args if not a.startswith("--")] or list(BANDS)
    scan = flatten_scan("--pin" in args)
    WIDTHS = scan["size"]
    end = wall(next(iter(BANDS.values())), scan)["end"]
    with tempfile.TemporaryDirectory(prefix="kestrel-bands-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        names = [n for name in wanted for n in build(name, BANDS[name], scan, end, stage)]
        if not staged:
            OUT.mkdir(parents=True, exist_ok=True)
            print(f"published {len(publish(stage, OUT, names))} changed file(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
