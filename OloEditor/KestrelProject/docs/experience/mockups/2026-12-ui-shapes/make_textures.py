"""Draw the textures of the three UI designs: wood, brass, paper and the contour map.

    python make_textures.py

Everything is seeded noise written for these pages (KESTREL's own work), except the lines of
map.jpg and strip.jpg: they are contour lines of the slice valley's height map
(Assets/Terrain/SliceValley, Copernicus DEM GLO-30, see its NOTICE.txt). Needs numpy, scipy,
Pillow and matplotlib. The game pictures (bg-*.jpg) are captures of KESTREL and are not made here.
"""

from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, map_coordinates

HERE = Path(__file__).resolve().parent
OUT = HERE / "img"
HEIGHTS = HERE.parents[3] / "Assets/Terrain/SliceValley/SliceValley_Height.png"
rng = np.random.default_rng(1950)


def noise(shape, sigma):
    """Tiling noise with zero mean and unit spread."""
    n = gaussian_filter(rng.standard_normal(shape), sigma, mode="wrap")
    return (n - n.mean()) / n.std()


def save(name, rgb, quality=90):
    image = Image.fromarray((np.clip(rgb, 0, 1) * 255).astype(np.uint8))
    image.save(OUT / name, quality=quality)
    print(name, image.size)


def ramp(t, stops):
    t = np.clip(t, 0, 1)[..., None]
    out = np.zeros(t.shape[:-1] + (3,))
    for (a, ca), (b, cb) in zip(stops, stops[1:]):
        f = np.clip((t - a) / (b - a), 0, 1)
        inside = (t >= a) & (t <= b)
        out = np.where(inside, np.array(ca) * (1 - f) + np.array(cb) * f, out)
    return out


def hexed(value):
    return tuple(int(value[i : i + 2], 16) / 255 for i in (1, 3, 5))


def wood(name, size, plank, stops, contrast, joints=True):
    """Boards lying flat: the grain runs left to right."""
    height, width = size
    rgb = np.zeros((height, width, 3))
    y0 = 0
    while y0 < height:
        h = min(plank, height - y0)
        ys, xs = np.mgrid[0:h, 0:width].astype(float)
        bend = noise((h, width), (18, 160)) * 5 + noise((h, width), (40, 60)) * 3
        knots = np.zeros((h, width))
        for _ in range(rng.integers(1, 3)):
            kx, ky, r = rng.uniform(0, width), rng.uniform(0.25, 0.75) * h, rng.uniform(5, 10)
            dx = (xs - kx + width / 2) % width - width / 2
            d = np.sqrt((dx / 2.6) ** 2 + (ys - ky) ** 2)
            bend += np.sign(ys - ky) * 16 * np.exp(-((d / (3.2 * r)) ** 2))
            knots += np.exp(-((d / r) ** 2))
        across = ys + bend + rng.uniform(0, 500)
        rings = np.sin(across * 2 * np.pi / rng.uniform(13, 19)) * 0.5 + np.sin(across * 2 * np.pi / 6.3) * 0.22
        fibre = noise((h, width), (0.7, 34)) * 0.5 + noise((h, width), (0.6, 9)) * 0.26
        t = 0.5 + rng.uniform(-0.09, 0.09) + contrast * (rings * 0.13 + fibre * 0.13 + noise((h, width), (30, 200)) * 0.09)
        t -= 0.42 * knots
        board = ramp(t, stops)
        if joints:
            edge = np.minimum(ys, h - 1 - ys)
            board *= (1 - 0.72 * np.exp(-((edge / 1.5) ** 2)))[..., None]
            board += (0.05 * np.exp(-(((ys - 4) / 1.6) ** 2)))[..., None]
        rgb[y0 : y0 + h] = board
        y0 += h
    save(name, rgb)


def brass():
    """A turned disc: brushed around its centre, with the light turning along it."""
    n = 512
    ys, xs = np.mgrid[0:n, 0:n] - (n - 1) / 2.0
    angle, radius = np.arctan2(ys, xs), np.hypot(xs, ys)
    line = gaussian_filter(rng.standard_normal(1024), 0.8)
    line = line / line.std()
    grooves = np.interp(radius, np.arange(1024) / 2.0, line)
    shine = 0.5 + 0.27 * np.cos(2 * (angle + 0.9)) + 0.12 * np.cos(4 * angle + 0.4) + 0.035 * grooves
    stops = [(0, hexed("#6E5120")), (0.45, hexed("#B8903F")), (0.75, hexed("#DDBB6C")), (1, hexed("#FBEBB4"))]
    save("brass-disc.jpg", ramp(shine, stops))
    ys, xs = np.mgrid[0:128, 0:512].astype(float)
    shine = 0.55 + 0.12 * np.cos(xs / 512 * 2 * np.pi) + 0.045 * noise((128, 512), (0.5, 26)) + 0.10 * np.cos(ys / 128 * np.pi)
    save("brass-bar.jpg", ramp(shine, stops))


def paper(base, spread, size=1024):
    fibres = noise((size, size), (0.7, 2.2)) * 0.45 + noise((size, size), (2.2, 0.7)) * 0.45
    cloud = noise((size, size), 60) * 0.7 + noise((size, size), 14) * 0.35
    t = (fibres * 0.6 + cloud) * spread
    return np.clip(np.array(hexed(base))[None, None] + t[..., None] * np.array([1.0, 1.05, 1.25]), 0, 1)


def contour_map():
    """The slice valley as a printed walking map: contours every 20 m, a stronger one every 100 m."""
    raw = np.asarray(Image.open(HEIGHTS)).astype(float) / 65535 * 1500 + 800
    grid = np.linspace(0, 1024, 2048)
    yy, xx = np.meshgrid(grid, grid, indexing="ij")
    z = gaussian_filter(map_coordinates(raw, [yy, xx], order=3), 2.0)
    gy, gx = np.gradient(z)
    shade = np.clip(0.5 + (gx * 0.7 + gy * 0.7) * 0.11, 0, 1)
    size = 2048
    base = paper("#F1E7CF", 0.008, size)
    wooded = np.clip((1750 - z) / 220, 0, 1) * np.clip((noise((size, size), 26) + 0.55) * 1.4, 0, 1)
    base *= 1 - 0.13 * wooded[..., None] * np.array([1.2, 0.35, 1.5])
    base *= (0.93 + 0.10 * shade)[..., None]
    figure = plt.figure(figsize=(size / 100, size / 100), dpi=100)
    axes = figure.add_axes([0, 0, 1, 1])
    axes.imshow(np.clip(base, 0, 1), interpolation="nearest", aspect="auto")
    axes.contour(z, levels=np.arange(800, 2400, 20), colors="#B07A45", linewidths=0.7, alpha=0.55)
    axes.contour(z, levels=np.arange(800, 2400, 100), colors="#9A6231", linewidths=1.5, alpha=0.7)
    axes.axis("off")
    figure.canvas.draw()
    rgb = np.asarray(figure.canvas.buffer_rgba())[..., :3] / 255.0
    plt.close(figure)
    save("map.jpg", rgb[300:1500, 420:1620], 86)


wood("wood-dark.jpg", (1056, 1024), 132, [(0, hexed("#120B07")), (0.4, hexed("#33210F")), (0.7, hexed("#4A3018")), (1, hexed("#6B4725"))], 0.9)
wood("wood-mid.jpg", (512, 1024), 512, [(0, hexed("#2A1A0D")), (0.4, hexed("#5C3C1E")), (0.7, hexed("#7A5430")), (1, hexed("#9C7143"))], 0.9, joints=False)
brass()
save("paper.jpg", paper("#F3EAD6", 0.011))
save("parchment.jpg", paper("#E9DCBD", 0.016))
contour_map()
