#!/usr/bin/env python3
"""Pictures of KESTREL's mountain without the engine (#2173), from the files the game ships.

    python tools/kestrel-terrain/preview_form.py --out D:/somewhere [--view 2500m ...] [--hour morning ...]

It repeats what the terrain shaders do with these files (TerrainPixelNormal.glsl, TerrainRelief.glsl,
TerrainOpenGround.glsl, the shade of the mountains and the haze) and builds the horizon's real triangles
(TerrainHorizonMesh). Everything else is a stand-in and the same in every picture:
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


def sun_at(hour):
    """An hour by name, or `day of the year:solar time` such as 355:9.5."""
    if hour in HOURS:
        return HOURS[hour]
    day, time = (float(v) for v in hour.split(":"))
    latitude, tilt = math.radians(47.36), math.radians(23.44) * math.sin(2 * math.pi * (day - 81) / 365)
    turn = math.radians(15 * (time - 12))
    up = math.sin(latitude) * math.sin(tilt) + math.cos(latitude) * math.cos(tilt) * math.cos(turn)
    east = -math.cos(tilt) * math.sin(turn)
    north = math.cos(latitude) * math.sin(tilt) - math.sin(latitude) * math.cos(tilt) * math.cos(turn)
    return math.degrees(math.atan2(east, north)) % 360, math.degrees(math.asin(up))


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


@nb.njit
def fetch_tile(data, offsets, shapes, u, v, footprint, out, spare):
    """Trilinear with wrapping, `footprint` in shares of the tile: a repeating texture."""
    level = min(max(math.log2(max(footprint * shapes[0][0], 1.0)), 0.0), len(shapes) - 1.001)
    low = int(level)
    for k in range(2):
        rows, cols = shapes[low + k]
        x, y = u * cols - 0.5, v * rows - 0.5
        i, j = int(math.floor(y)), int(math.floor(x))
        fy, fx = y - i, x - j
        at = offsets[low + k]
        i0, i1, j0, j1 = (i % rows) * cols, ((i + 1) % rows) * cols, j % cols, (j + 1) % cols
        into = out if k == 0 else spare
        for c in range(data.shape[1]):
            into[c] = (data[at + i0 + j0, c] * (1 - fx) + data[at + i0 + j1, c] * fx) * (1 - fy) + (
                data[at + i1 + j0, c] * (1 - fx) + data[at + i1 + j1, c] * fx) * fy
    for c in range(data.shape[1]):
        out[c] = out[c] * (1 - level + low) + spare[c] * (level - low)


# ---- include/TerrainOpenGround.glsl ---------------------------------------------------------------

TILE = 204.8
STRAW, GREEN, DAMP = np.array([0.172, 0.143, 0.068]), np.array([0.086, 0.090, 0.036]), np.array([0.052, 0.055, 0.025])
HEATH_BROWN, HEATH_RED, LEAF = np.array([0.066, 0.054, 0.026]), np.array([0.104, 0.054, 0.025]), np.array([0.036, 0.041, 0.019])
STONE, ROCK, BARE = np.array([0.150, 0.140, 0.120]), np.array([0.128, 0.117, 0.098]), np.array([0.150, 0.115, 0.070])


@nb.njit
def cut(share, field, soft, crisp):
    """The part of a field a share asks for, with an edge; the share itself where a pixel covers many edges."""
    width = max(min(soft, share, 1.0 - share), 0.0001)
    edge = min(max((0.001 + 0.998 * field - 1.0 + share) / (2 * width) + 0.5, 0.0), 1.0)
    return share + (edge - share) * crisp


@nb.njit
def turf_colour(dry):
    low = min(max(dry / 0.35, 0.0), 1.0)
    return DAMP + (GREEN - DAMP) * low + (STRAW - GREEN) * step(0.25, 1.0, dry)


@nb.njit
def open_ground(x, y, z, sx, sz, foot, grown, rock, scree, fields, slopes, spare, colour):
    """Colour of open ground, and the slope its own small shapes add. `grown` is dry, heath, stone, track."""
    wide, fine, bumps, tufts, extra, other = spare[0], spare[2], spare[3], spare[4], spare[5], spare[1]
    fx, fz = (0.8 * x - 0.6 * z) / TILE * 4.3, (0.6 * x + 0.8 * z) / TILE * 4.3
    fetch_tile(*fields, x / TILE, z / TILE, foot / TILE, wide, other)
    fetch_tile(*slopes, x / TILE, z / TILE, foot / TILE, bumps, other)
    # The same tile again, turned and 4.3 times finer: grain down to 5 cm, and the two together never repeat.
    fetch_tile(*fields, fx, fz, foot * 4.3 / TILE, fine, other)
    fetch_tile(*slopes, fx, fz, foot * 4.3 / TILE, tufts, other)
    crisp = 1.0 - step(0.5, 4.0, foot)
    dry = grown[0] + 0.34 * (wide[3] - 0.5) + 0.22 * (fine[3] - 0.5)
    grain = 0.72 * (2 * wide[0] - 1) + 0.48 * (2 * fine[0] - 1)
    ground = turf_colour(dry) * math.exp(grain)
    # Tussocks: the shrub cushions, a quarter the size. Turned back from the finer tile's own axes.
    tx, tz = 0.8 * tufts[0] + 0.6 * tufts[1], -0.6 * tufts[0] + 0.8 * tufts[1]
    ax, az = 0.50 * tx + 0.30 * bumps[0], 0.50 * tz + 0.30 * bumps[1]
    # Cattle tracks: treads along the contour lines, about two metres of height apart.
    run = math.sqrt(sx * sx + sz * sz)
    if grown[3] > 0.02 and run > 0.1:
        spacing = 1.7
        seen = 1.0 - step(0.12, 0.45, foot * run / spacing)
        level = y / spacing + 2.2 * (wide[3] - 0.5) + 0.5 * (fine[3] - 0.5)
        along = level - math.floor(level)
        tread = step(0.0, 0.10, along) * (1.0 - step(0.20, 0.38, along))
        edge = step(0.80, 0.98, along)
        worn = grown[3] * seen * step(0.30, 0.75, wide[3] * 0.6 + fine[3] * 0.4)
        ground = ground * (1.0 - 0.45 * edge * worn) + (BARE - ground) * (0.45 * tread * worn)
        ax += sx * worn * (0.17 - 0.7 * tread)
        az += sz * worn * (0.17 - 0.7 * tread)
    # Heath: mats with ragged edges, in them the darker cushions of alpenrose and juniper.
    ragged = step(0.36, 0.64, grown[1] + 0.55 * (wide[3] - 0.5) + 0.45 * (fine[3] - 0.5))
    mat = grown[1] + (ragged - grown[1]) * crisp
    leaf = HEATH_BROWN + (HEATH_RED - HEATH_BROWN) * step(0.35, 0.75, 0.45 * wide[2] + 0.55 * fine[2])
    ground = ground + (leaf * math.exp(1.2 * grain) - ground) * (0.82 * mat)
    bush = cut(0.20 * grown[1], wide[1], 0.06, crisp)
    ground = ground + (LEAF * math.exp(0.7 * grain) - ground) * bush
    ax, az = ax * (1 + 0.5 * mat) + bumps[0] * bush, az * (1 + 0.5 * mat) + bumps[1] * bush
    stone = cut(grown[2], wide[2], 0.03, crisp)
    ground = ground + (STONE * (0.70 + 0.60 * fine[3]) - ground) * stone
    ax, az = ax + (bumps[2] - ax) * stone, az + (bumps[3] - az) * stone
    if rock + scree > 0.01:
        # Faces and debris: the stones once more, three times larger, so a face is made of blocks.
        fetch_tile(*fields, x / TILE * 0.31, z / TILE * 0.31, foot * 0.31 / TILE, extra, other)
        fetch_tile(*slopes, x / TILE * 0.31, z / TILE * 0.31, foot * 0.31 / TILE, tufts, other)
        face = cut(rock, 0.55 * extra[2] + 0.45 * wide[3], 0.10, 1.0 - step(2.0, 12.0, foot))
        heap = cut(min(scree / max(1.0 - rock, 0.05), 1.0), 0.5 * wide[2] + 0.5 * fine[3], 0.12, crisp)
        # The rock's own layers dip through the face: broad ones a dozen metres thick, thin ones two.
        dip = y + 0.23 * x - 0.11 * z
        layer = 0.5 * math.sin(dip * 2.9 + 6.0 * fine[3]) * (1.0 - step(0.6, 2.2, foot)) + 0.7 * math.sin(dip * 0.47 + 4.0 * wide[3]) * (1.0 - step(4.0, 14.0, foot))
        stony = ROCK * (0.80 + 0.36 * (extra[2] - 0.5) + 0.26 * layer) * math.exp(1.1 * grain)
        loose = STONE * (0.70 + 0.6 * wide[2])
        ground = ground + (loose - ground) * heap
        ground = ground + (stony - ground) * face
        ax, az = ax + (bumps[2] - ax) * heap, az + (bumps[3] - az) * heap
        ax, az = ax + (0.8 * tufts[2] + 0.4 * bumps[2] - ax) * face, az + (0.8 * tufts[3] + 0.4 * bumps[3] - az) * face
    colour[:] = ground
    return ax, az


# ---- TerrainSunVisibility.cpp -------------------------------------------------------------------------


@nb.njit
def bilinear(field, row, col):
    rows, cols = field.shape
    i, j = min(max(int(row), 0), rows - 2), min(max(int(col), 0), cols - 2)
    u, v = min(max(row - i, 0.0), 1.0), min(max(col - j, 0.0), 1.0)
    return (field[i, j] * (1 - v) + field[i, j + 1] * v) * (1 - u) + (field[i + 1, j] * (1 - v) + field[i + 1, j + 1] * v) * u


@nb.njit
def shadow_ceiling(ground, extent, toward_x, toward_z, fall_per_metre, around, around_extent):
    """How high the shadow of all the ground toward the light reaches over each post.

    Lines run exactly along the light, from the side it comes from, and carry the ceiling with them: one addition
    and one maximum for each post, however long the shadow. Only reading the lines back onto the grid interpolates,
    so an edge ten kilometres away is as sharp as one nearby. A line that enters the grid starts with what `around`,
    the same field of a wider and coarser ground, has there."""
    n = ground.shape[0]
    cell = extent / (n - 1)
    turned = abs(toward_x) < abs(toward_z)
    main, side = (toward_z, toward_x) if turned else (toward_x, toward_z)
    drift = -side / abs(main)
    first = int(math.floor(min(0.0, -drift * (n - 1))))
    lines = int(math.ceil(n - 1 + max(0.0, -drift * (n - 1)))) - first + 2
    fall = fall_per_metre * cell * math.sqrt(1 + drift * drift)
    ceiling, shown = np.full(lines, -1e9), np.full(lines, -1e9)
    out = np.zeros((n, n), np.float32)
    for i in range(n):
        column = n - 1 - i if main > 0 else i
        for k in range(lines):
            at = k + first + drift * i
            if at < 0 or at > n - 1:
                ceiling[k] = shown[k] = -1e9
                continue
            row = min(int(at), n - 2)
            f = at - row
            g = ground[column, row] * (1 - f) + ground[column, row + 1] * f if turned else ground[row, column] * (1 - f) + ground[row + 1, column] * f
            carried = ceiling[k] - fall
            if ceiling[k] < -1e8 and around.shape[0] > 2:
                a, b = (at / (n - 1) - 0.5) * extent, (column / (n - 1) - 0.5) * extent
                x, z = (a, b) if turned else (b, a)
                m = around.shape[0] - 1
                carried = bilinear(around, (z / around_extent + 0.5) * m, (x / around_extent + 0.5) * m)
            shown[k] = carried
            ceiling[k] = max(carried, g)
        for j in range(n):
            at = j - first - drift * i
            k = int(at)
            f = at - k
            a, b = shown[k], shown[k + 1]
            value = max(a, b) if min(a, b) < -1e8 else a * (1 - f) + b * f
            if turned:
                out[column, j] = max(value, -1e4)
            else:
                out[j, column] = max(value, -1e4)
    return out


SUN_RADIUS = math.radians(0.27)
SHADE_BIAS = 8.0  # the ground model's own bumps cast nothing: nearby shadows are the shadow maps' work


def sun_visibility(near, far, sun):
    """Two ceilings for each of the two grounds: below the first the whole sun is hidden, above the second none of it."""
    elevation = math.asin(sun[1])
    flat = math.hypot(sun[0], sun[2])
    none = np.zeros((2, 2), np.float32)
    out = []
    for edge in (elevation + SUN_RADIUS, elevation - SUN_RADIUS):
        fall = math.tan(max(edge, 0.002))
        wide = shadow_ceiling(far, 70000.0, sun[0] / flat, sun[2] / flat, fall, none, 1.0)
        out.append((shadow_ceiling(near, 10000.0, sun[0] / flat, sun[2] / flat, fall, wide, 70000.0), wide))
    return np.stack([out[0][0], out[1][0]], -1), np.stack([out[0][1], out[1][1]], -1)


@nb.njit
def mountain_light(near_shade, far_shade, x, y, z):
    """include/AtmosphereShading.glsl, atmosphereMountainShade."""
    inside = abs(x) < 5000.0 and abs(z) < 5000.0
    shade_map, extent = (near_shade, 10000.0) if inside else (far_shade, 70000.0)
    m = shade_map.shape[0] - 1
    row, col = (z / extent + 0.5) * m, (x / extent + 0.5) * m
    if row < 0 or col < 0 or row > m or col > m:
        return 1.0
    low, high = bilinear(shade_map[..., 0], row, col), bilinear(shade_map[..., 1], row, col)
    return step(low, max(high, low + 6.0), y + SHADE_BIAS)


# ---- include/FogCommon.glsl ---------------------------------------------------------------------------


@nb.njit
def haze_depth(eye_y, y, distance, density, falloff, offset):
    """The thicker of the even haze and the one that lies in the valleys."""
    if falloff <= 0:
        return density * distance
    a, b = math.exp(-falloff * (eye_y - offset)), math.exp(-falloff * (y - offset))
    drop = eye_y - y
    lying = (b - a) / (falloff * drop) if abs(drop) > 0.001 else a
    return density * distance * max(lying, 1.0)


@nb.njit(parallel=True)
def shade(distance, near, far, eye, right, up, forward, tangent, sun, light, sky, air, snow, look, near_shade, far_shade,
          n_maps, f_maps, fields, slopes, meadow, image):
    height, width = distance.shape
    aspect = width / height
    pixel = 2 * tangent / height
    density, falloff, offset, clean = air
    fade_r, fade_g, fade_b = 1 + clean * (0.51 - 1), 1.0, 1 + clean * (2.23 - 1)
    for row in nb.prange(height):
        s, spare, spare2 = np.zeros(11, np.float32), np.zeros(11, np.float32), np.zeros(11, np.float32)
        work = np.zeros((6, 4), np.float32)
        colour, turf_near = np.zeros(3), np.zeros(3, np.float32)
        turf_spare = np.zeros(3, np.float32)
        for col in range(width):
            a = (2 * (col + 0.5) / width - 1) * tangent * aspect
            b = (1 - 2 * (row + 0.5) / height) * tangent
            d = forward + right * a + up * b
            d = d / math.sqrt((d * d).sum())
            t = distance[row, col]
            toward = max((d * sun).sum(), 0.0)
            if t < 0:
                back = sky[1] + (sky[0] - sky[1]) * min(max(d[1], 0.0) * 2.2, 1.0) ** 0.6
                image[row, col] = back + light * (0.16 * toward**8 + 0.05 * toward**2)
                continue
            p = eye + d * t
            inside = abs(p[0]) < 5000.0 and abs(p[2]) < 5000.0
            # height map slope x, z; surveyed extra x, z; rock; scree; open sky; dry, heath, stone, track
            if inside:
                fetch(*n_maps, p[0] / 10000 + 0.5, p[2] / 10000 + 0.5, 1.4 * pixel * t / 10000, s, spare)
            else:
                fetch(*f_maps, p[0] / 70000 + 0.5, p[2] / 70000 + 0.5, 1.4 * pixel * t / 70000, s, spare)
            share = step(60.0, 320.0, t) if look else 0.0
            if look and inside and t < 2500.0:
                # Close by only the broad shape of the slope is lit (TerrainRelief.glsl): bumps ten metres wide that the
                # drawn ground has not would look like stains on it.
                calm = 90.0 * (1.0 - step(math.log(300.0), math.log(2500.0), math.log(max(t, 1.0))))
                fetch(*n_maps, p[0] / 10000 + 0.5, p[2] / 10000 + 0.5, max(1.4 * pixel * t, calm) / 10000, spare2, spare)
                s[0], s[1], s[2], s[3] = spare2[0], spare2[1], spare2[2], spare2[3]
            sx, sz = s[0] + s[2] * share, s[1] + s[3] * share
            open_sky = s[6] if look else 1.0
            altitude = p[1] + 800.0
            planted = math.degrees(math.atan(math.hypot(s[0], s[1])))
            rock, scree = (s[4], s[5]) if look else (step(29.5, 38.5, planted), 0.0)
            # The forest: the same stand-in for every picture. The game plants by the height map's slope, form or not.
            patch = noise(p[0] / 340, p[2] / 340) * 0.6 + noise(p[0] / 110 + 7, p[2] / 110) * 0.4
            trees = (1 - step(1720.0, 1930.0, altitude + 160 * (patch - 0.5))) * (1 - step(37.0, 43.0, planted)) * step(0.24, 0.36, patch)
            trees *= step(900.0, 990.0, altitude)
            crown = noise(p[0] / 7, p[2] / 7) * 0.65 + noise(p[0] / 23, p[2] / 23) * 0.35
            grain = noise(p[0] / 60, p[2] / 60) * 0.5 + noise(p[0] / 230, p[2] / 230) * 0.5
            if look:
                facing = abs(d[0] * -sx + d[1] - d[2] * sz) / math.sqrt(1 + sx * sx + sz * sz)
                foot = pixel * t / math.sqrt(max(facing, 0.06))
                extra_x, extra_z = open_ground(p[0], p[1], p[2], sx, sz, foot, s[7:11], rock, scree, fields, slopes, work, colour)
                # Close by the ground layers of #2166 take over: here its meadow, two metres a tile.
                far_enough = step(40.0, 120.0, t)
                if far_enough < 1:
                    fetch_tile(*meadow, p[0] / 2.0, p[2] / 2.0, foot / 2.0, turf_near, turf_spare)
                    tint = turf_colour(s[7]) / np.array([0.138, 0.122, 0.055])
                    for c in range(3):
                        close = turf_near[c] * tint[c] * (1 - rock) + ROCK[c] * rock
                        colour[c] = close + (colour[c] - close) * far_enough
                sx, sz = sx + extra_x * far_enough, sz + extra_z * far_enough
            else:
                for c in range(3):
                    colour[c] = (0.185, 0.17, 0.08)[c] * (0.8 + 0.4 * grain) * (1 - rock) + (0.27, 0.255, 0.235)[c] * rock
            if snow > 0:
                up_facing = 1 / math.sqrt(1 + (s[0] + s[2] * share) ** 2 + (s[1] + s[3] * share) ** 2)
                depth = snow * step(700.0, 2300.0, altitude + 220 * (grain - 0.5) + 500 * (1 - open_sky)) + 0.35 * snow
                cover = step(0.50, 0.66, up_facing + 0.05 * (grain - 0.5)) * min(depth * 2.0, 1.0)
                for c in range(3):
                    colour[c] = colour[c] * (1 - cover) + (0.88, 0.90, 0.93)[c] * cover
                sx, sz = sx - (sx - s[0] - s[2] * share) * cover, sz - (sz - s[1] - s[3] * share) * cover
            for c in range(3):
                colour[c] = colour[c] * (1 - trees) + (0.030, 0.040, 0.022)[c] * (0.55 + 0.9 * crown) * trees
            nx, ny, nz = -sx + trees * (crown - 0.5) * 0.9, 1.0, -sz
            size = math.sqrt(nx * nx + ny * ny + nz * nz)
            direct = max((nx * sun[0] + ny * sun[1] + nz * sun[2]) / size, 0.0)
            if near_shade.shape[0] > 2 and direct > 0:
                direct *= mountain_light(near_shade, far_shade, p[0], p[1], p[2])
            dome = (0.5 + 0.5 * ny / size) * open_sky
            depth_of_air = haze_depth(eye[1], p[1], t, density, falloff, offset)
            for c in range(3):
                lit = colour[c] * (light[c] * direct + (sky[0, c] * 0.75 + sky[1, c] * 0.35) * dome)
                clear = max(math.exp(-depth_of_air * (fade_r, fade_g, fade_b)[c]), 0.1)
                # KestrelStart.olo, PresetClear.FogColor, as bright as the sky at its foot.
                veil = (0.56, 0.68, 0.84)[c] * (sky[1, 0] * 0.21 + sky[1, 1] * 0.72 + sky[1, 2] * 0.07) / 0.666
                image[row, col, c] = lit * clear + veil * (1 - clear)


def linear(image):
    value = np.asarray(image.convert("RGB")).astype(np.float32) / 255
    return np.where(value <= 0.04045, value / 12.92, ((value + 0.055) / 1.055) ** 2.4).astype(np.float32)


class World:
    def __init__(self, folder: Path, look: bool, meadow: Path | None = None):
        recipe = json.loads((folder / "SliceValley.terrain.json").read_text(encoding="utf-8"))
        near = bf.read_png(folder / "SliceValley_Height.png")[..., 0].astype(np.float32) / 65535 * 1500
        cells = 2048
        gx, gz = bf.played_slopes(near, cells)
        layers = np.zeros((cells, cells, 11), np.float32)
        layers[..., 0], layers[..., 1], layers[..., 6] = gx, gz, 1.0
        if look:
            relief = bf.read_png(folder / "SliceValley_Relief.png").astype(np.float32) / 16
            layers[..., 2:4] = (relief - 2048) / 2047 * bf.SLOPE_RANGE
            layers[..., 4:7] = np.kron(bf.read_png(folder / "SliceValley_Form.png"), np.ones((2, 2, 1))) / 255
            layers[..., 7:11] = bf.read_png(folder / "SliceValley_Cover.png").astype(np.float32) / 255
        posts = np.zeros((1793, 1793), np.float32)
        drawn = np.zeros_like(posts)
        shares = np.zeros((1792, 1792, 7), np.float32)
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
                if look:
                    ring = max(abs(x), abs(z))
                    drawn[area], count = mesh_heights(tile, split_errors(tile, 4), max(6.0, 0.0024 * max(ring - 1, 0.5) * 10000))
                    self.triangles += count
                    into = shares[area[0].start:area[0].start + 256, area[1].start:area[1].start + 256]
                    into[..., :3] = bf.read_png(folder / f"Horizon/form_{x}_{z}.png").astype(np.float32) / 255
                    into[..., 3:] = bf.read_png(folder / f"Horizon/cover_{x}_{z}.png").astype(np.float32) / 255
                else:
                    at = np.arange(257) / 4
                    drawn[area] = map_coordinates(tile[::4, ::4], np.meshgrid(at, at, indexing="ij"), order=1)
                    self.triangles += 8192
        self.near, self.far = near, drawn
        dz, dx = np.gradient(posts, 70000 / 1792)
        centre = lambda f: (f[:-1, :-1] + f[1:, :-1] + f[:-1, 1:] + f[1:, 1:]) / 4  # noqa: E731
        outer = np.zeros((1792, 1792, 11), np.float32)
        outer[..., 0], outer[..., 1], outer[..., 4:] = centre(dx), centre(dz), shares
        self.near_maps, self.far_maps = pyramid(layers), pyramid(outer)
        self.look = look
        if look:
            fields = bf.read_png(folder / "Ground_Fields.png").astype(np.float32) / 255
            slopes = (bf.read_png(folder / "Ground_Slopes.png").astype(np.float32) / 127.5 - 1) * 1.5
        else:
            fields = slopes = np.zeros((16, 16, 4), np.float32)
        self.fields, self.slopes = pyramid(fields), pyramid(slopes)
        near_turf = linear(Image.open(meadow)) if meadow else np.full((16, 16, 3), (0.138, 0.122, 0.055), np.float32)
        self.meadow = pyramid(near_turf)


# The air. Density in 1/m, how fast it thins with height, the height (above 800 m) where it is `density`, and the
# share of it that is clean air, which takes blue out of the distance four times faster than red.
CLEAR = (0.0000175, 0.0018, 700.0, 0.55)
LOW_SUN = 2.2


def render(world: World, view: str, hour: str, snow: float, air, size=(1600, 900), shadows=True, samples=2):
    eye, target = (np.array(v) for v in VIEWS[view])
    floor = ground_at(world.near, world.far, eye[0], eye[2])
    eye[1] = max(eye[1], floor + 12.0)
    forward = (target - eye) / np.linalg.norm(target - eye)
    right = np.cross(forward, [0.0, 1.0, 0.0])
    right /= np.linalg.norm(right)
    up = np.cross(right, forward)
    azimuth, elevation = np.radians(sun_at(hour))
    sun = np.array([np.cos(elevation) * np.sin(azimuth), np.sin(elevation), -np.cos(elevation) * np.cos(azimuth)])
    low = 1 - min(np.degrees(elevation) / 30.0, 1.0)
    light = np.array([2.9, 2.75 - 0.75 * low, 2.5 - 1.45 * low]) * (1 - 0.35 * low)
    sky = np.array([[0.20, 0.36, 0.72], [0.60 + 0.05 * low, 0.72 - 0.08 * low, 0.88 - 0.16 * low]]) * (1 - 0.35 * low)
    # Ephemeris::HazeFactor
    thicker = 1 + (LOW_SUN - 1) * (1 - float(bf.smoothstep(4.0, 25.0, np.degrees(elevation))))
    air = (air[0] * thicker, *air[1:]) if air[0] > 0 else (0.0, 0.0, 0.0, 0.0)
    tangent = math.tan(math.radians(45.0) / 2)
    width, height = size[0] * samples, size[1] * samples
    distance = np.zeros((height, width))
    trace(world.near, world.far, eye, right, up, forward, tangent, width, height, distance)
    none = np.zeros((2, 2, 2), np.float32)
    near_shade, far_shade = sun_visibility(world.near, world.far, sun) if shadows else (none, none)
    image = np.zeros((height, width, 3))
    shade(distance, world.near, world.far, eye, right, up, forward, tangent, sun, light, sky, air, snow, world.look, near_shade, far_shade,
          world.near_maps, world.far_maps, world.fields, world.slopes, world.meadow, image)
    image = image.reshape(size[1], samples, size[0], samples, 3).mean((1, 3)) * 0.62 * (1 + 0.45 * low)  # a camera opens up for a low sun
    image = np.clip(image * (2.51 * image + 0.03) / (image * (2.43 * image + 0.59) + 0.14), 0, 1) ** (1 / 2.2)
    image += (np.random.default_rng(1).random(image.shape[:2])[..., None] - 0.5) / 255
    return Image.fromarray((np.clip(image, 0, 1) * 255 + 0.5).astype(np.uint8))


def label(image, text):
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 9 * len(text) + 16, 26), fill=(0, 0, 0))
    draw.text((8, 7), text, fill=(255, 255, 255))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--view", nargs="*", default=list(VIEWS), choices=list(VIEWS))
    parser.add_argument("--hour", nargs="*", default=list(HOURS), help="morning, noon, evening or day:solar time, such as 355:9.5")
    parser.add_argument("--ground", nargs="*", default=["winter", "bare"], choices=["winter", "bare"])
    parser.add_argument("--before", type=Path, help="an older SliceValley folder")
    parser.add_argument("--size", type=int, nargs=2, default=(1600, 900))
    parser.add_argument("--no-shadows", action="store_true", help="leave the shadows between mountains out")
    parser.add_argument("--meadow", type=Path, help="colour map of the near meadow layer, 2 m a tile")
    parser.add_argument("--samples", type=int, default=2, help="samples a pixel, each way")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    worlds = [("after", World(bf.RECIPE.parent, True, args.meadow), CLEAR)]
    if args.before:
        worlds.insert(0, ("before", World(args.before, False), (0.0, 0.0, 0.0, 0.0)))
    for name, world, _ in worlds:
        print(f"{name}: {world.triangles} horizon triangles")
    for view in args.view:
        for hour in args.hour:
            for ground in args.ground:
                for name, world, air in worlds:
                    stem = f"{view}_{ground}_{hour.replace(':', '-')}_{name}"
                    picture = render(world, view, hour, 0.8 if ground == "winter" else 0.0, air, tuple(args.size),
                                     name == "after" and not args.no_shadows, args.samples)
                    label(picture, stem.replace("_", "  ")).save(args.out / f"{stem}.png")
                    print(stem, flush=True)


if __name__ == "__main__":
    main()
