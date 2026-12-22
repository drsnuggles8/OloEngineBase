#!/usr/bin/env python3
"""Pictures of KESTREL's mountain without the engine (#2173), from the files the game ships.

    python tools/kestrel-terrain/preview_form.py --out D:/somewhere [--view 2500m ...] [--hour morning ...]

It repeats what the terrain shaders do with these files (TerrainPixelNormal.glsl, TerrainRelief.glsl, the haze) and
builds the horizon's real triangles (TerrainHorizonMesh). Everything else is a stand-in and the same in every picture:
the forest is a colour with noise, snow lies by height and slope, the sky is a gradient, and there are no objects.
Judge the shape of the mountain and its depth by it, not the snow or the trees.

`--before <folder>` takes the horizon from an older checkout's SliceValley folder and draws without the form: what the
game showed before. Needs what build_form.py needs.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import numba as nb
import numpy as np
from PIL import Image, ImageDraw
from scipy.ndimage import map_coordinates

import build_form as bf

# Eye and target in game metres (x east, z south, y up from 800 m above the sea).
VIEWS = {
    "500m": ((-2350.0, 1420.0, 2050.0), (-2920.0, 1130.0, 2560.0)),
    "2500m": ((-1300.0, 1500.0, 900.0), (-3000.0, 1050.0, 3100.0)),
    "10km": ((3600.0, 2350.0, -3900.0), (-2600.0, 700.0, 3600.0)),
    "horizon": ((-1200.0, 1550.0, 2300.0), (-1000.0, 1330.0, 9000.0)),
}
# Azimuth from north, clockwise, and elevation of a mid-February sun at 47.4 N.
HOURS = {"morning": (128.0, 13.0), "noon": (182.0, 30.0), "evening": (236.0, 11.0)}


@nb.njit(cache=True)
def split_errors(h, border):
    """TerrainHorizonMesh.cpp, SplitErrors."""
    side = h.shape[0]
    n = side - 1
    err = np.zeros((side, side), np.float32)
    count = n * n * 2 - 2
    for i in range(count - 1, -1, -1):
        path = i + 2
        ax = ay = bx = by = cx = cy = 0
        if path & 1:
            bx = by = cx = n
        else:
            ax = ay = cy = n
        path >>= 1
        while path > 1:
            mx, my = (ax + bx) >> 1, (ay + by) >> 1
            if path & 1:
                bx, by, ax, ay = ax, ay, cx, cy
            else:
                ax, ay, bx, by = bx, by, cx, cy
            cx, cy = mx, my
            path >>= 1
        mx, my = (ax + bx) >> 1, (ay + by) >> 1
        cx, cy = mx + my - ay, my + ax - mx
        above = h[my, mx] - (h[ay, ax] + h[by, bx]) / 2
        d = above if above > 0 else -0.35 * above
        if (mx == 0 or my == 0 or mx == n or my == n) and (mx + my) % border == 0:
            d = 1e9
        v = max(err[my, mx], d)
        if i < count - n * n:
            v = max(v, err[(ay + cy) >> 1, (ax + cx) >> 1], err[(by + cy) >> 1, (bx + cx) >> 1])
        err[my, mx] = v
    return err


@nb.njit(cache=True)
def mesh_heights(h, err, allowed):
    """What the split triangles make of a tile: the drawn height at every post."""
    n = h.shape[0] - 1
    out = np.zeros_like(h)
    stack = [(0, 0, n, n, n, 0), (n, n, 0, 0, 0, n)]
    triangles = 0
    while stack:
        ax, ay, bx, by, cx, cy = stack.pop()
        mx, my = (ax + bx) >> 1, (ay + by) >> 1
        if abs(ax - cx) + abs(ay - cy) > 1 and err[my, mx] > allowed:
            stack.append((cx, cy, ax, ay, mx, my))
            stack.append((bx, by, cx, cy, mx, my))
            continue
        triangles += 1
        area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax)
        for y in range(min(ay, by, cy), max(ay, by, cy) + 1):
            for x in range(min(ax, bx, cx), max(ax, bx, cx) + 1):
                u = ((bx - x) * (cy - y) - (by - y) * (cx - x)) / area
                v = ((cx - x) * (ay - y) - (cy - y) * (ax - x)) / area
                w = 1.0 - u - v
                if u >= -1e-6 and v >= -1e-6 and w >= -1e-6:
                    out[y, x] = u * h[ay, ax] + v * h[by, bx] + w * h[cy, cx]
    return out, triangles


def pyramid(field):
    """Averages over 1, 2, 4 ... cells, each brought back to one array the sampler can index by level."""
    levels = [field.astype(np.float32)]
    while min(levels[-1].shape[:2]) > 8:
        f = levels[-1]
        f = f[: f.shape[0] // 2 * 2, : f.shape[1] // 2 * 2]
        levels.append((f[::2, ::2] + f[1::2, ::2] + f[::2, 1::2] + f[1::2, 1::2]) / 4)
    offsets = np.cumsum([0] + [level.shape[0] * level.shape[1] for level in levels])
    return np.concatenate([level.reshape(-1, level.shape[2]) for level in levels]), offsets, np.array(
        [level.shape[:2] for level in levels])


@nb.njit
def fetch_level(data, offsets, shapes, level, u, v, out):
    rows, cols = shapes[level]
    x = min(max(u * cols - 0.5, 0.0), cols - 1.001)
    y = min(max(v * rows - 0.5, 0.0), rows - 1.001)
    i, j = int(y), int(x)
    fy, fx = y - i, x - j
    at = offsets[level] + i * cols + j
    for c in range(data.shape[1]):
        out[c] = (data[at, c] * (1 - fx) + data[at + 1, c] * fx) * (1 - fy) + (
            data[at + cols, c] * (1 - fx) + data[at + cols + 1, c] * fx) * fy


@nb.njit
def fetch(data, offsets, shapes, u, v, footprint, out, spare):
    """Trilinear, `footprint` in shares of the map."""
    level = min(max(math.log2(max(footprint * shapes[0][0], 1.0)), 0.0), len(shapes) - 1.001)
    low = int(level)
    fetch_level(data, offsets, shapes, low, u, v, out)
    fetch_level(data, offsets, shapes, low + 1, u, v, spare)
    for c in range(data.shape[1]):
        out[c] = out[c] * (1 - level + low) + spare[c] * (level - low)


@nb.njit
def height_at(field, extent, x, z):
    n = field.shape[0] - 1
    px = (x / extent + 0.5) * n
    pz = (z / extent + 0.5) * n
    if px < 0 or pz < 0 or px >= n or pz >= n:
        return -1e9
    i, j = int(pz), int(px)
    u, v = pz - i, px - j
    return (field[i, j] * (1 - v) + field[i, j + 1] * v) * (1 - u) + (field[i + 1, j] * (1 - v) + field[i + 1, j + 1] * v) * u


@nb.njit
def ground_at(near, far, x, z):
    if abs(x) < 5000.0 and abs(z) < 5000.0:
        return height_at(near, 10000.0, x, z)
    return height_at(far, 70000.0, x, z)


@nb.njit(parallel=True)
def trace(near, far, eye, right, up, forward, tangent, width, height, distance):
    aspect = width / height
    for row in nb.prange(height):
        for col in range(width):
            a = (2 * (col + 0.5) / width - 1) * tangent * aspect
            b = (1 - 2 * (row + 0.5) / height) * tangent
            dx = forward[0] + right[0] * a + up[0] * b
            dy = forward[1] + right[1] * a + up[1] * b
            dz = forward[2] + right[2] * a + up[2] * b
            length = math.sqrt(dx * dx + dy * dy + dz * dz)
            dx, dy, dz = dx / length, dy / length, dz / length
            t, before = 1.0, 0.0
            distance[row, col] = -1.0
            while t < 60000.0:
                y = eye[1] + dy * t
                if y > 3300.0 and dy >= 0:
                    break
                gap = y - ground_at(near, far, eye[0] + dx * t, eye[2] + dz * t)
                if gap < 0:
                    low, high = before, t
                    for _ in range(14):
                        middle = 0.5 * (low + high)
                        if eye[1] + dy * middle < ground_at(near, far, eye[0] + dx * middle, eye[2] + dz * middle):
                            high = middle
                        else:
                            low = middle
                    distance[row, col] = high
                    break
                if gap > 9e8:
                    break
                before = t
                t += max(1.5, min(0.25 * gap, 400.0), 0.0009 * t)


@nb.njit
def hash2(i, j):
    v = math.sin(i * 127.1 + j * 311.7) * 43758.5453
    return v - math.floor(v)


@nb.njit
def noise(x, z):
    i, j = math.floor(x), math.floor(z)
    u, v = x - i, z - j
    u, v = u * u * (3 - 2 * u), v * v * (3 - 2 * v)
    return (hash2(i, j) * (1 - u) + hash2(i + 1, j) * u) * (1 - v) + (hash2(i, j + 1) * (1 - u) + hash2(i + 1, j + 1) * u) * v


@nb.njit
def step(low, high, value):
    t = min(max((value - low) / (high - low), 0.0), 1.0)
    return t * t * (3 - 2 * t)


@nb.njit(parallel=True)
def shade(distance, near, far, eye, right, up, forward, tangent, sun, light, sky, haze, snow, use_form, shadows,
          n_data, n_off, n_shape, f_data, f_off, f_shape, image):
    height, width = distance.shape
    aspect = width / height
    pixel = 2 * tangent / height
    for row in nb.prange(height):
        s, spare = np.zeros(7, np.float32), np.zeros(7, np.float32)
        for col in range(width):
            a = (2 * (col + 0.5) / width - 1) * tangent * aspect
            b = (1 - 2 * (row + 0.5) / height) * tangent
            d = forward + right * a + up * b
            d = d / math.sqrt((d * d).sum())
            t = distance[row, col]
            air = sky[1] + (sky[0] - sky[1]) * min(max(d[1], 0.0) * 2.2, 1.0) ** 0.6
            toward = max((d * sun).sum(), 0.0)
            air = air + light * (0.16 * toward**8 + 0.05 * toward**2)
            if t < 0:
                image[row, col] = air
                continue
            p = eye + d * t
            inside = abs(p[0]) < 5000.0 and abs(p[2]) < 5000.0
            # columns: height map slope x, z; surveyed extra x, z; rock; scree; open sky
            if inside:
                fetch(n_data, n_off, n_shape, p[0] / 10000 + 0.5, p[2] / 10000 + 0.5, 1.4 * pixel * t / 10000, s, spare)
            else:
                fetch(f_data, f_off, f_shape, p[0] / 70000 + 0.5, p[2] / 70000 + 0.5, 1.4 * pixel * t / 70000, s, spare)
            share = step(60.0, 320.0, t) if use_form else 0.0
            sx, sz = s[0] + s[2] * share, s[1] + s[3] * share
            open_sky = s[6] if use_form else 1.0
            altitude = p[1] + 800.0
            steep = math.degrees(math.atan(math.hypot(sx, sz)))
            if use_form:
                rock, scree = s[4], s[5]
            else:
                rock, scree = step(29.5, 38.5, math.degrees(math.atan(math.hypot(s[0], s[1])))), 0.0
            # The forest: the same stand-in for every picture. The game plants by the height map's slope, form or not.
            patch = noise(p[0] / 340, p[2] / 340) * 0.6 + noise(p[0] / 110 + 7, p[2] / 110) * 0.4
            planted = math.degrees(math.atan(math.hypot(s[0], s[1])))
            trees = (1 - step(1720.0, 1930.0, altitude + 160 * (patch - 0.5))) * (1 - step(37.0, 43.0, planted)) * step(0.24, 0.36, patch)
            trees *= step(900.0, 990.0, altitude)
            crown = noise(p[0] / 7, p[2] / 7) * 0.65 + noise(p[0] / 23, p[2] / 23) * 0.35
            grain = noise(p[0] / 60, p[2] / 60) * 0.5 + noise(p[0] / 230, p[2] / 230) * 0.5
            turf = np.array([0.185, 0.17, 0.08]) * (0.8 + 0.4 * grain)
            stone = np.array([0.27, 0.255, 0.235]) * (0.85 + 0.3 * noise(p[0] / 18, p[1] / 6))
            debris = np.array([0.34, 0.32, 0.29])
            colour = turf * (1 - rock - scree) + stone * rock + debris * scree
            if snow > 0:
                up_facing = 1 / math.sqrt(1 + sx * sx + sz * sz)
                depth = snow * step(700.0, 2300.0, altitude + 220 * (grain - 0.5) + 500 * (1 - open_sky)) + 0.35 * snow
                cover = step(0.50, 0.66, up_facing + 0.05 * (grain - 0.5)) * min(depth * 2.0, 1.0)
                colour = colour * (1 - cover) + np.array([0.88, 0.90, 0.93]) * cover
            colour = colour * (1 - trees) + np.array([0.030, 0.040, 0.022]) * (0.55 + 0.9 * crown) * trees
            nx, ny, nz = -sx + trees * (crown - 0.5) * 0.9, 1.0, -sz
            size = math.sqrt(nx * nx + ny * ny + nz * nz)
            direct = max((nx * sun[0] + ny * sun[1] + nz * sun[2]) / size, 0.0)
            if shadows and direct > 0:
                reach = 25.0 + 0.003 * t
                while reach < 16000.0:
                    y = p[1] + sun[1] * reach + 3.0 + 0.002 * t
                    if y > 3100.0:
                        break
                    if y < ground_at(near, far, p[0] + sun[0] * reach, p[2] + sun[2] * reach):
                        direct = 0.0
                        break
                    reach *= 1.045
            dome = (0.5 + 0.5 * ny / size) * open_sky
            lit = colour * (light * direct + (sky[0] * 0.75 + sky[1] * 0.35) * dome)
            clear = math.exp(-haze * t)
            # KestrelStart.olo, PresetClear.FogColor, as bright as the sky at its foot.
            veil = np.array([0.56, 0.68, 0.84]) * ((sky[1] * np.array([0.21, 0.72, 0.07])).sum() / 0.666)
            image[row, col] = lit * clear + veil * (1 - clear)


class World:
    def __init__(self, folder: Path, use_form: bool):
        recipe = json.loads((folder / "SliceValley.terrain.json").read_text(encoding="utf-8"))
        near = bf.read_png(folder / "SliceValley_Height.png")[..., 0].astype(np.float32) / 65535 * 1500
        cells = 2048
        gx, gz = bf.played_slopes(near, cells)
        layers = np.zeros((cells, cells, 7), np.float32)
        layers[..., 0], layers[..., 1], layers[..., 6] = gx, gz, 1.0
        if use_form:
            relief = bf.read_png(folder / "SliceValley_Relief.png").astype(np.float32) / 16
            layers[..., 2:4] = (relief - 2048) / 2047 * bf.SLOPE_RANGE
            layers[..., 4:7] = np.kron(bf.read_png(folder / "SliceValley_Form.png"), np.ones((2, 2, 1))) / 255
        posts = np.zeros((1793, 1793), np.float32)
        drawn = np.zeros_like(posts)
        shares = np.zeros((1792, 1792, 3), np.float32)
        shares[..., 2] = 1.0
        self.triangles = 0
        for z in range(-3, 4):
            for x in range(-3, 4):
                area = (slice((z + 3) * 256, (z + 3) * 256 + 257), slice((x + 3) * 256, (x + 3) * 256 + 257))
                if x == 0 and z == 0:
                    posts[area] = drawn[area] = near[::4, ::4]
                    continue
                tile = (bf.read_png(folder / f"Horizon/tile_{x}_{z}.png")[..., 0].astype(np.float32) / 65535 * 4 - 1) * 1500
                posts[area] = tile
                if use_form:
                    ring = max(abs(x), abs(z))
                    drawn[area], count = mesh_heights(tile, split_errors(tile, 4), max(6.0, 0.0024 * max(ring - 1, 0.5) * 10000))
                    self.triangles += count
                    shares[area[0].start:area[0].start + 256, area[1].start:area[1].start + 256] = (
                        bf.read_png(folder / f"Horizon/form_{x}_{z}.png").astype(np.float32) / 255)
                else:
                    at = np.arange(257) / 4
                    drawn[area] = map_coordinates(tile[::4, ::4], np.meshgrid(at, at, indexing="ij"), order=1)
                    self.triangles += 8192
        self.near, self.far = near, drawn
        dz, dx = np.gradient(posts, 70000 / 1792)
        centre = lambda f: (f[:-1, :-1] + f[1:, :-1] + f[:-1, 1:] + f[1:, 1:]) / 4  # noqa: E731
        outer = np.zeros((1792, 1792, 7), np.float32)
        outer[..., 0], outer[..., 1], outer[..., 4:7] = centre(dx), centre(dz), shares
        self.near_maps, self.far_maps = pyramid(layers), pyramid(outer)
        self.use_form = use_form
        self.recipe = recipe


def render(world: World, view: str, hour: str, snow: float, haze: float, size=(1600, 900), shadows=False):
    eye, target = (np.array(v) for v in VIEWS[view])
    floor = ground_at(world.near, world.far, eye[0], eye[2])
    eye[1] = max(eye[1], floor + 12.0)
    forward = (target - eye) / np.linalg.norm(target - eye)
    right = np.cross(forward, [0.0, 1.0, 0.0])
    right /= np.linalg.norm(right)
    up = np.cross(right, forward)
    azimuth, elevation = np.radians(HOURS[hour])
    sun = np.array([np.cos(elevation) * np.sin(azimuth), np.sin(elevation), -np.cos(elevation) * np.cos(azimuth)])
    low = 1 - min(np.degrees(elevation) / 30.0, 1.0)
    light = np.array([2.9, 2.75 - 0.75 * low, 2.5 - 1.45 * low]) * (1 - 0.35 * low)
    sky = np.array([[0.20, 0.36, 0.72], [0.60 + 0.05 * low, 0.72 - 0.08 * low, 0.88 - 0.16 * low]]) * (1 - 0.35 * low)
    tangent = math.tan(math.radians(45.0) / 2)
    scale = 2  # samples per pixel each way, so a skyline is not a staircase
    width, height = size[0] * scale, size[1] * scale
    distance = np.zeros((height, width))
    trace(world.near, world.far, eye, right, up, forward, tangent, width, height, distance)
    image = np.zeros((height, width, 3))
    shade(distance, world.near, world.far, eye, right, up, forward, tangent, sun, light, sky, haze, snow, world.use_form, shadows,
          *world.near_maps, *world.far_maps, image)
    image = image.reshape(size[1], scale, size[0], scale, 3).mean((1, 3)) * 0.62
    image = np.clip(image * (2.51 * image + 0.03) / (image * (2.43 * image + 0.59) + 0.14), 0, 1) ** (1 / 2.2)
    return Image.fromarray((image * 255 + 0.5).astype(np.uint8))


def label(image, text):
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 9 * len(text) + 16, 26), fill=(0, 0, 0))
    draw.text((8, 7), text, fill=(255, 255, 255))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--view", nargs="*", default=list(VIEWS), choices=list(VIEWS))
    parser.add_argument("--hour", nargs="*", default=list(HOURS), choices=list(HOURS))
    parser.add_argument("--ground", nargs="*", default=["winter", "bare"], choices=["winter", "bare"])
    parser.add_argument("--before", type=Path, help="an older SliceValley folder")
    parser.add_argument("--size", type=int, nargs=2, default=(1600, 900))
    parser.add_argument("--far-shadows", action="store_true", help="also show shadows between mountains, which the game has not")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    worlds = [("after", World(bf.RECIPE.parent, True), 0.000035)]
    if args.before:
        worlds.insert(0, ("before", World(args.before, False), 0.0))
    for name, world, _ in worlds:
        print(f"{name}: {world.triangles} horizon triangles")
    for view in args.view:
        for hour in args.hour:
            for ground in args.ground:
                for name, world, haze in worlds:
                    for shadows in ((False, True) if args.far_shadows and name == "after" else (False,)):
                        stem = f"{view}_{ground}_{hour}_{name}{'_far-shadows' if shadows else ''}"
                        picture = render(world, view, hour, 0.8 if ground == "winter" else 0.0, haze, tuple(args.size), shadows)
                        label(picture, stem.replace("_", "  ")).save(args.out / f"{stem}.png")
                        print(stem, flush=True)


if __name__ == "__main__":
    main()
