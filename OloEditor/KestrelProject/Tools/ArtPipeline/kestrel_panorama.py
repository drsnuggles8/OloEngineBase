"""The painted mountain on the panorama board (#2292): a picture of its own, `PisteMap`, so that the player's own runs can take its place.

    python kestrel_panorama.py picture.png        look at it without building anything

Painted as the panorama painters of the 1950s did: a real relief seen at a slant from high above the valley, light from the left, blue
shade, forest as soft dark areas with the runs cut out of it, runs and lifts as clean lines on top. Whoever swaps it writes a square colour map
in place of PisteMapColor.png; the material and the board stay (#2296). Needs numpy, scipy and Pillow.
"""

from __future__ import annotations

import math
import sys

import numpy as np

GRID = 1500  # samples of the relief along either side
PEAKS = (  # x across, z towards the viewer (0 far, 1 near), height, width
    (0.44, 0.34, 1.00, 0.150), (0.77, 0.42, 0.70, 0.120), (0.13, 0.36, 0.64, 0.130), (0.60, 0.16, 0.66, 0.110), (0.28, 0.12, 0.60, 0.110), (0.92, 0.14, 0.62, 0.120), (0.03, 0.10, 0.52, 0.120))
RUNS = {  # from the top down, on the ground: x, z
    "blue": ((0.44, 0.37), (0.39, 0.45), (0.33, 0.52), (0.35, 0.60), (0.30, 0.69), (0.35, 0.79), (0.43, 0.90)),
    "red": ((0.445, 0.37), (0.49, 0.46), (0.455, 0.54), (0.50, 0.63), (0.475, 0.72), (0.51, 0.81), (0.465, 0.90)),
    "black": ((0.432, 0.375), (0.418, 0.47), (0.392, 0.57), (0.408, 0.68), (0.392, 0.79), (0.435, 0.90)),
    "blue2": ((0.77, 0.45), (0.72, 0.53), (0.755, 0.61), (0.69, 0.70), (0.63, 0.80), (0.50, 0.905)),
}
LIFTS = (((0.452, 0.905), (0.442, 0.365)), ((0.53, 0.90), (0.77, 0.44)), ((0.36, 0.90), (0.29, 0.74)))
INKS = {"blue": (31, 78, 158), "red": (190, 38, 32), "black": (32, 32, 34), "blue2": (31, 78, 158)}


def _fractal(n: int, cells: float, seed: int, octaves: int = 5, ridged: bool = False) -> np.ndarray:
    from scipy.ndimage import map_coordinates

    rng = np.random.default_rng(seed)
    out, size, total = np.zeros((n, n), np.float32), 1.0, 0.0
    y, x = np.mgrid[0:n, 0:n].astype(np.float32) / n
    for _ in range(octaves):
        k = int(cells) + 3
        grid = rng.random((k, k)).astype(np.float32)
        v = map_coordinates(grid, [y * cells + 1, x * cells + 1], order=3, mode="nearest")
        out += size * ((1 - np.abs(2 * v - 1)) if ridged else v)
        total += size
        cells, size = cells * 2, size * 0.5
    return out / total


def relief() -> np.ndarray:
    """Heights over the ground, 0 at the valley's floor: pointed peaks with ribs running down from them."""
    z, x = np.mgrid[0:GRID, 0:GRID].astype(np.float32) / GRID
    bend = 0.030 * (_fractal(GRID, 5, 1, 3) - 0.5)
    h = np.zeros_like(x)
    for k, (px_, pz, tall, wide) in enumerate(PEAKS):
        dx, dz = (x - px_ + bend) / wide, (z - pz + bend * 0.7) / (wide * 1.25)
        r = np.hypot(dx, dz)
        ribs = 1 + 0.17 * np.cos(np.arctan2(dz, dx) * (5 + k % 3) + 1.3 * k + 2.2 * r) * np.clip(r * 1.6, 0, 1)
        h = np.maximum(h, tall * np.exp(-((np.maximum(r, 0) * ribs) ** 1.12) * 0.86))
    rough = _fractal(GRID, 9, 2, 6, ridged=True) - 0.62
    h = h + 0.16 * rough * np.clip(h * 1.7, 0, 1)
    floor = np.clip((0.97 - z) / 0.16, 0, 1)  # the valley in front is flat
    return np.maximum(h * floor * floor * (3 - 2 * floor), 0) + 0.004 * _fractal(GRID, 12, 3, 3)


def _along(points, count: int = 260) -> np.ndarray:
    """A smooth line through points (Catmull-Rom)."""
    p = np.array([points[0], *points, points[-1]], float)
    out = []
    for i in range(1, len(p) - 2):
        t = np.linspace(0, 1, count // (len(p) - 3), endpoint=False)[:, None]
        a, b, c, d = p[i - 1], p[i], p[i + 1], p[i + 2]
        out.append(0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t**2 + (3 * b - a - 3 * c + d) * t**3))
    return np.concatenate([*out, p[-1:]])


def paint(size: int) -> np.ndarray:
    """The picture, `size` pixels square, sRGB 0..1, row 0 at the top."""
    from PIL import Image, ImageDraw
    from scipy.ndimage import gaussian_filter, map_coordinates

    h = relief()
    soft = gaussian_filter(h, 2.2)
    gz, gx = np.gradient(soft, 1 / GRID)
    normal = np.stack([-gx, np.full_like(gx, 2.4), -gz], -1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    lamp = np.array([-0.74, 0.52, 0.34])
    light = np.clip((normal @ (lamp / np.linalg.norm(lamp)) - 0.30) / 0.62, 0, 1)
    snow = np.array([0.60, 0.70, 0.84]) * (1 - light[..., None]) + np.array([1.0, 0.985, 0.945]) * light[..., None]
    steep = np.hypot(gx, gz)
    rock = np.clip((steep - 4.3) / 1.8, 0, 1) * np.clip((h - 0.42) / 0.16, 0, 1) * np.clip((_fractal(GRID, 26, 5, 4) - 0.44) * 6, 0, 1)
    stone = np.array([0.50, 0.46, 0.45]) * (0.62 + 0.50 * light[..., None])
    ground = snow * (1 - 0.80 * rock[..., None]) + stone * (0.80 * rock[..., None])
    # Forest: up to a treeline that wanders, in soft masses, with room for the runs.
    z, x = np.mgrid[0:GRID, 0:GRID].astype(np.float32) / GRID
    line = 0.40 + 0.16 * (_fractal(GRID, 7, 6, 3) - 0.5)
    mass = np.clip((line - h) / 0.05, 0, 1) * np.clip((_fractal(GRID, 11, 7, 4) - 0.395) * 9, 0, 1) * np.clip((h - 0.035) / 0.03, 0, 1)
    room = Image.new("L", (GRID, GRID), 0)
    draw = ImageDraw.Draw(room)
    for points in RUNS.values():
        draw.line([tuple(q * GRID) for q in _along(points)], fill=255, width=round(0.034 * GRID), joint="curve")
    for a, b in LIFTS:
        draw.line([(a[0] * GRID, a[1] * GRID), (b[0] * GRID, b[1] * GRID)], fill=255, width=round(0.014 * GRID))
    mass = np.clip(gaussian_filter(mass, 2.0) - gaussian_filter(np.asarray(room, np.float32) / 255, 1.5), 0, 1)
    stroke = 0.86 + 0.28 * _fractal(GRID, 150, 8, 2)
    wood = np.array([0.20, 0.34, 0.27]) * (0.55 + 0.75 * light[..., None]) * stroke[..., None]
    ground = ground * (1 - 0.90 * mass[..., None]) + wood * (0.90 * mass[..., None])
    meadow = np.clip((0.035 - h) / 0.03, 0, 1)[..., None]
    ground = ground * (1 - 0.35 * meadow) + np.array([0.97, 0.965, 0.93]) * 0.35 * meadow
    # The air between: what is far is pale and blue.
    far = np.clip(1 - z / 0.42, 0, 1)[..., None] ** 1.3
    ground = ground * (1 - 0.62 * far) + np.array([0.80, 0.865, 0.92]) * 0.62 * far

    # Seen at a slant: every column of the picture is walked from near to far, and what stands lower than something nearer is hidden.
    k = 2 * size
    top, bottom, rise = 0.30, 1.02, 0.30
    down = lambda zz, hh: top + (bottom - top) * zz**0.92 - rise * hh  # noqa: E731
    sky = np.linspace(0, 1, k)[:, None, None]
    picture = np.broadcast_to(np.array([0.46, 0.66, 0.84]) * (1 - np.clip(sky * 3.0, 0, 1)) + np.array([0.93, 0.93, 0.88]) * np.clip(sky * 3.0, 0, 1), (k, k, 3)).copy()
    columns = np.linspace(0, GRID - 1, k)
    rows = np.linspace(0, GRID - 1, 4 * GRID)
    at = np.array(np.meshgrid(rows, columns, indexing="ij"))
    lift = map_coordinates(h, at, order=1)
    screen = down(rows[:, None] / GRID, lift) * k
    horizon = np.minimum.accumulate(screen[::-1], 0)[::-1]
    shown = np.clip(np.ceil(screen).astype(int), 0, k - 1)
    seen = screen <= np.vstack([horizon[1:], np.full((1, k), 1e9)]) + 1e-6
    tones = np.stack([map_coordinates(ground[..., c].astype(np.float32), at, order=1) for c in range(3)], -1)
    filled = np.zeros((k, k), bool)
    for i in range(len(rows)):  # far to near: the nearer one paints over
        on = np.nonzero(seen[i])[0]
        picture[shown[i, on], on] = tones[i, on]
        filled[shown[i, on], on] = True
    for c in range(k):  # gaps on steep faces take the colour above
        rows_ = np.nonzero(filled[:, c])[0]
        if len(rows_):
            source = np.searchsorted(rows_, np.arange(rows_[0], k), side="right") - 1
            picture[rows_[0]:, c] = picture[rows_[source], c]

    image = Image.fromarray((np.clip(picture, 0, 1) * 255).astype(np.uint8))
    draw = ImageDraw.Draw(image)

    def spot(q):
        height = float(map_coordinates(h, [[q[1] * GRID], [q[0] * GRID]], order=1)[0])
        return q[0] * k, float(down(q[1], height)) * k

    for name, points in RUNS.items():
        way = np.array([spot(q) for q in _along(points)])
        way = np.stack([gaussian_filter(way[:, c], 4, mode="nearest") for c in (0, 1)], 1)
        for ink, wide in (((250, 249, 243), 0.0125), (INKS[name], 0.0075)):
            w = wide * k
            draw.line([tuple(q) for q in way], fill=ink, width=round(w), joint="curve")
            for q in (way[0], way[-1]):
                draw.ellipse((q[0] - w / 2, q[1] - w / 2, q[0] + w / 2, q[1] + w / 2), fill=ink)
    for a, b in LIFTS:
        (ax, ay), (bx, by) = spot(a), spot(b)
        draw.line([(ax, ay), (bx, by)], fill=(38, 34, 32), width=round(0.0035 * k))
        count = max(3, round(math.hypot(bx - ax, by - ay) / (0.050 * k)))
        for i in range(count + 1):
            cx, cy = ax + (bx - ax) * i / count, ay + (by - ay) * i / count
            r = (0.0085 if i in (0, count) else 0.0038) * k
            if i in (0, count):
                draw.rectangle((cx - r, cy - r, cx + r, cy + r), fill=(38, 34, 32))
            else:
                draw.line([(cx - r * 1.6, cy), (cx + r * 1.6, cy)], fill=(38, 34, 32), width=round(0.0035 * k))
    # The village at the foot: a church and a handful of roofs.
    rng = np.random.default_rng(9)
    for i in range(26):
        q = (0.44 + rng.normal(0, 0.10), 0.925 + rng.uniform(-0.012, 0.030))
        cx, cy = spot(q)
        s = 0.0090 * k * rng.uniform(0.8, 1.2)
        draw.rectangle((cx - s * 0.8, cy - s * 0.5, cx + s * 0.8, cy + s * 0.5), fill=(238, 228, 206))
        draw.polygon([(cx - s, cy - s * 0.45), (cx + s, cy - s * 0.45), (cx + s * 0.55, cy - s * 1.15), (cx - s * 0.55, cy - s * 1.15)], fill=(150, 74, 52) if i % 3 else (104, 78, 62))
    cx, cy = spot((0.560, 0.935))
    s = 0.011 * k
    draw.rectangle((cx - s * 0.35, cy - s * 1.6, cx + s * 0.35, cy + s * 0.5), fill=(244, 238, 222))
    draw.polygon([(cx - s * 0.45, cy - s * 1.6), (cx + s * 0.45, cy - s * 1.6), (cx, cy - s * 3.6)], fill=(120, 60, 48))
    done = np.asarray(image.resize((size, size), Image.Resampling.LANCZOS), np.float32) / 255
    # Printed on paper: warm, never quite white or black.
    return np.clip(done * np.array([0.955, 0.935, 0.885]) + np.array([0.030, 0.027, 0.022]), 0, 1).astype(np.float32)


if __name__ == "__main__":
    from PIL import Image

    Image.fromarray((paint(1024) * 255 + 0.5).astype(np.uint8)).save(sys.argv[1])
