#!/usr/bin/env python3
"""Build what KESTREL's mountain looks like from a finer survey than the ground it is played on (#2173).

    python tools/kestrel-terrain/build_form.py            # fetch, build, write
    python tools/kestrel-terrain/build_form.py --check    # build, compare with the committed files

The simulated ground stays the Copernicus GLO-30 import of build_terrain.py. This script never writes it.
It writes what is only DRAWN, from the laser-scanned terrain model of the Austrian survey office (BEV):

    SliceValley_Relief.png   what the true slope adds to the simulated ground's slope, 2048 x 2048
    SliceValley_Form.png     rock, scree, open sky and snow drift over the play area, 1024 x 1024
    SliceValley_Cover.png    what grows on open ground: dry turf, heaths, stones, cattle tracks, 2048 x 2048
    Horizon/tile_X_Z.png     heights of the mountains around it
    Horizon/form_X_Z.png     the same four for each of those tiles
    Horizon/cover_X_Z.png    what grows on open ground for each of those tiles

Every tile, the play area included, goes through the same rules on the same 4.88 m grid, and only then is
averaged to the size it ships at. That is what keeps the border of the play area from being a line.

Needs numpy, scipy, numba and rasterio (requirements.txt beside this file). See README.md for the method.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

# A tile is hundreds of range requests over the open internet: one may fail.
os.environ.setdefault("GDAL_HTTP_MAX_RETRY", "8")
os.environ.setdefault("GDAL_HTTP_RETRY_DELAY", "2")
os.environ.setdefault("GDAL_HTTP_RETRY_CODES", "ALL")
os.environ.setdefault("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR")

import numba as nb  # noqa: E402
import numpy as np  # noqa: E402
import rasterio  # noqa: E402
from rasterio.warp import transform  # noqa: E402
from rasterio.windows import Window  # noqa: E402
from scipy.ndimage import gaussian_filter, map_coordinates  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_terrain import RECIPE, REPO, fetch  # noqa: E402

FINE = 2048  # cells per 10 km tile while building: 4.88 m
MARGIN = 256  # cells of neighbouring ground a tile is built with: 1250 m
RADIUS = 3
SLOPE_RANGE = 4.0  # C++ twin: TerrainRelief::kSlopeRange
SEMI_MAJOR = 6378137.0
FLATTENING = 1.0 / 298.257223563
ECC2 = FLATTENING * (2.0 - FLATTENING)


def smoothstep(low, high, value):
    t = np.clip((value - low) / (high - low), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


# ---- Where a game position is on the Earth ------------------------------------------------------


def tangent_to_geodetic(lat0, lon0, east, north):
    """A point of the plane touching WGS 84 at (lat0, lon0), as the engine's importer places it."""
    n0 = SEMI_MAJOR / np.sqrt(1.0 - ECC2 * np.sin(lat0) ** 2)
    x = n0 * np.cos(lat0) * np.cos(lon0) - np.sin(lon0) * east - np.sin(lat0) * np.cos(lon0) * north
    y = n0 * np.cos(lat0) * np.sin(lon0) + np.cos(lon0) * east - np.sin(lat0) * np.sin(lon0) * north
    z = n0 * (1.0 - ECC2) * np.sin(lat0) + np.cos(lat0) * north
    p = np.hypot(x, y)
    lat = np.arctan2(z, p * (1.0 - ECC2))
    for _ in range(5):
        n = SEMI_MAJOR / np.sqrt(1.0 - ECC2 * np.sin(lat) ** 2)
        height = p / np.cos(lat) - n
        lat = np.arctan2(z, p * (1.0 - ECC2 * n / (n + height)))
    return np.degrees(lat), np.degrees(np.arctan2(y, x)), height


class Sources:
    """The survey (Austria only) and the satellite model (everywhere), both sampled at game positions."""

    def __init__(self, recipe: dict, cache: Path):
        self.recipe = recipe
        self.survey = recipe["Survey"]
        settings = recipe["Import"]
        self.lat0 = np.radians(settings["CentreLatDeg"])
        self.lon0 = np.radians(settings["CentreLonDeg"])
        source = recipe["Source"]
        east = recipe["Crops"]["Horizon"]["EastSource"]
        self.glo = [str(fetch(s["Url"], s["Sha256"], cache)) for s in (source, east)]
        self.cache = cache

    def check_pins(self):
        import urllib.request

        for name, etag in self.survey["Tiles"].items():
            request = urllib.request.Request(self.survey["UrlPrefix"] + name, method="HEAD")
            actual = urllib.request.urlopen(request, timeout=60).headers["ETag"].strip('"')
            if actual != etag:
                raise SystemExit(f"{name}: ETag {actual} is not the recipe's {etag}. Review the new data first.")

    def positions(self, tile_x, tile_z, cells, margin):
        """Centres of the cells of one tile and its margin: latitude, longitude, height above the ellipsoid, and
        the survey's own metres. Projected every 32 cells and interpolated: the error is under a millimetre."""
        size = 10000.0 / cells
        count = cells + 2 * margin
        knots = np.arange(-1, count // 32 + 2) * 32.0
        axis = (knots - margin + 0.5) * size - 5000.0
        east, south = np.meshgrid(axis + tile_x * 10000.0, axis + tile_z * 10000.0)
        lat, lon, height = tangent_to_geodetic(self.lat0, self.lon0, east, -south)
        xs, ys = transform("EPSG:4326", "EPSG:3035", lon.ravel(), lat.ravel())
        at = np.arange(count) / 32.0 + 1.0
        rows, cols = np.meshgrid(at, at, indexing="ij", sparse=False)
        return [map_coordinates(np.asarray(f, np.float64).reshape(lat.shape), [rows, cols], order=1, prefilter=False)
                for f in (lat, lon, height, xs, ys)]

    def survey_at(self, xs, ys):
        """The survey at positions in its own metres, NaN outside Austria.

        Always from the files' 4 m overview, at whole pixels. Asking the library to resample a window lets it pick
        another overview when the window touches the edge of a file, and two neighbouring tiles then disagree."""
        out = np.full(xs.shape, np.nan, np.float32)
        for north in range(int(ys.min() // 50000) * 50000, int(ys.max()) + 1, 50000):
            for east in range(int(xs.min() // 50000) * 50000, int(xs.max()) + 1, 50000):
                inside = (xs >= east) & (xs < east + 50000) & (ys >= north) & (ys < north + 50000)
                if not inside.any():
                    continue
                name = f"ALS_DTM_CRS3035RES50000mN{north}E{east}.tif"
                if name not in self.survey["Tiles"]:
                    raise SystemExit(f"{name} is not pinned in the recipe's Survey.Tiles")
                with rasterio.open("/vsicurl/" + self.survey["UrlPrefix"] + name, overview_level=1) as data:
                    to = data.transform
                    cols = (xs[inside] - to.c) / to.a - 0.5
                    rows = (ys[inside] - to.f) / to.e - 0.5
                    c0, r0 = max(int(cols.min()) - 2, 0), max(int(rows.min()) - 2, 0)
                    c1, r1 = min(int(cols.max()) + 3, data.width), min(int(rows.max()) + 3, data.height)
                    part = data.read(1, window=Window(c0, r0, c1 - c0, r1 - r0))
                part[part < -1000.0] = np.nan
                out[inside] = map_coordinates(part, [rows - r0, cols - c0], order=1, mode="nearest", prefilter=False)
        return out

    def satellite_at(self, lat, lon):
        out = np.full(lat.shape, np.nan, np.float32)
        for path in self.glo:
            with rasterio.open(path) as data:
                col = (lon - data.transform.c) / data.transform.a - 0.5
                row = (lat - data.transform.f) / data.transform.e - 0.5
                inside = (col >= -0.5) & (col <= data.width - 0.5)
                if not inside.any():
                    continue
                c0, r0 = int(max(col[inside].min() - 4, 0)), int(row[inside].min() - 4)
                c1, r1 = int(min(col[inside].max() + 5, data.width)), int(row[inside].max() + 5)
                part = data.read(1, window=Window(c0, r0, c1 - c0, r1 - r0))
                out[inside] = map_coordinates(part, [row[inside] - r0, col[inside] - c0], order=3, mode="nearest")
        return out

    def tile(self, tile_x, tile_z, cells=FINE, margin=MARGIN):
        """True bare ground in metres, and the ellipsoid's fall below the plane."""
        store = self.cache / f"ground-{tile_x}_{tile_z}-{cells}-{margin}.npz"
        if store.exists():
            saved = np.load(store)
            return saved["ground"], saved["fall"]
        lat, lon, height, xs, ys = self.positions(tile_x, tile_z, cells, margin)
        ground = self.survey_at(xs, ys)
        missing = np.isnan(ground)
        if missing.any():
            # Bavaria. Both models meet over 400 m, so the frontier is no step.
            satellite = self.satellite_at(lat, lon)
            weight = np.clip(gaussian_filter((~missing).astype(np.float32), 40) * 2.0 - 1.0, 0.0, 1.0)
            weight[missing] = 0.0
            ground = np.where(missing, satellite, ground * weight + satellite * (1.0 - weight))
        store.parent.mkdir(parents=True, exist_ok=True)
        np.savez(store, ground=ground.astype(np.float32), fall=height.astype(np.float32))
        return ground.astype(np.float32), height.astype(np.float32)


# ---- What lies where ----------------------------------------------------------------------------


@nb.njit(cache=True)
def debris_supply(ground, rock, cell, reach):
    """Rock broken off above a place and carried down its fall line, fading over `reach` metres."""
    rows, cols = ground.shape
    order = np.argsort(-ground.ravel())
    supply = np.zeros((rows, cols), np.float32)
    for index in order:
        r, c = index // cols, index % cols
        load = supply[r, c] + rock[r, c]
        if load < 1e-3 or r == 0 or c == 0 or r == rows - 1 or c == cols - 1:
            continue
        total = 0.0
        for dr in range(-1, 2):
            for dc in range(-1, 2):
                if dr or dc:
                    drop = (ground[r, c] - ground[r + dr, c + dc]) / (1.41421356 if dr and dc else 1.0)
                    if drop > 0.0:
                        total += drop**1.5
        if total <= 0.0:
            continue
        for dr in range(-1, 2):
            for dc in range(-1, 2):
                if dr or dc:
                    run = 1.41421356 if dr and dc else 1.0
                    drop = (ground[r, c] - ground[r + dr, c + dc]) / run
                    if drop > 0.0:
                        supply[r + dr, c + dc] += load * drop**1.5 / total * np.exp(-run * cell / reach)
    return supply


@nb.njit(cache=True, parallel=True)
def open_sky(ground, cell, reach):
    """Share of the sky's light a level surface at each place receives, from the horizon in 16 directions."""
    rows, cols = ground.shape
    out = np.zeros((rows, cols), np.float32)
    steps = [1.0]
    while steps[-1] * cell < reach:
        steps.append(max(steps[-1] + 1.0, steps[-1] * 1.22))
    distances = np.array(steps)
    for r in nb.prange(rows):
        for c in range(cols):
            total = 0.0
            for k in range(16):
                angle = (k + 0.5) * np.pi / 8.0
                dr, dc = np.sin(angle), np.cos(angle)
                steepest = 0.0
                for distance in distances:
                    rr, cc = r + dr * distance, c + dc * distance
                    if rr < 0 or cc < 0 or rr > rows - 1.001 or cc > cols - 1.001:
                        break
                    i, j = int(rr), int(cc)
                    u, v = rr - i, cc - j
                    height = (ground[i, j] * (1 - v) + ground[i, j + 1] * v) * (1 - u) + (
                        ground[i + 1, j] * (1 - v) + ground[i + 1, j + 1] * v) * u
                    steepest = max(steepest, (height - ground[r, c]) / (distance * cell))
                total += 1.0 - steepest * steepest / (1.0 + steepest * steepest)
            out[r, c] = total / 16.0
    return out


def slopes(ground, cell):
    along_z, along_x = np.gradient(ground, cell)
    return along_x, along_z


# ---- What grows on open ground ------------------------------------------------------------------


@nb.njit(cache=True)
def lattice(i, j, seed):
    """A number in [0, 1) for a lattice point, the same on every machine."""
    h = (i * 374761393 + j * 668265263 + seed * 1274126177) & 0xFFFFFFFF
    h = ((h ^ (h >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((h ^ (h >> 16)) & 0xFFFFFF) / 16777216.0


@nb.njit(cache=True, parallel=True)
def ground_noise(tile_x, tile_z, cells, margin, sizes, seed):
    """Smooth noise over the game's own metres, one octave for each size, spread about 1. Neighbouring tiles
    agree on their common ground."""
    count = cells + 2 * margin
    out = np.zeros((count, count), np.float32)
    cell = 10000.0 / cells
    for r in nb.prange(count):
        z = (r - margin + 0.5) * cell + tile_z * 10000.0
        for c in range(count):
            x = (c - margin + 0.5) * cell + tile_x * 10000.0
            total = 0.0
            for k in range(len(sizes)):
                u, v = x / sizes[k] + 0.37 * k, z / sizes[k] + 0.71 * k
                i, j = int(np.floor(u)), int(np.floor(v))
                fu, fv = u - i, v - j
                fu, fv = fu * fu * (3 - 2 * fu), fv * fv * (3 - 2 * fv)
                s = seed + 17 * k
                total += ((lattice(i, j, s) * (1 - fu) + lattice(i + 1, j, s) * fu) * (1 - fv) +
                          (lattice(i, j + 1, s) * (1 - fu) + lattice(i + 1, j + 1, s) * fu) * fv) - 0.5
            out[r, c] = total * 4.6 / np.sqrt(len(sizes))
    return out


@nb.njit(cache=True, parallel=True)
def down_the_slope(field, dx, dz, steps):
    """The mean of `field` along the fall line, `steps` cells up and down. What water, snow and stones do to a
    slope lies in streaks along it."""
    rows, cols = field.shape
    out = np.zeros_like(field)
    for r in nb.prange(rows):
        for c in range(cols):
            total, weight = field[r, c], 1.0
            for way in (-1.0, 1.0):
                y, x = float(r), float(c)
                for k in range(steps):
                    i, j = int(y + 0.5), int(x + 0.5)
                    steep = np.sqrt(dx[i, j] ** 2 + dz[i, j] ** 2)
                    if steep < 0.05:
                        break
                    y += way * dz[i, j] / steep
                    x += way * dx[i, j] / steep
                    if y < 0 or x < 0 or y > rows - 1 or x > cols - 1:
                        break
                    w = 1.0 - (k + 1.0) / (steps + 1.0)
                    total += w * field[int(y + 0.5), int(x + 0.5)]
                    weight += w
            out[r, c] = total / weight
    return out


# The prevailing winter wind, as the snow surface has it: SnowSettings.Surface.WindDirectionDegrees = 70 (#2165).
WIND = np.array([0.94, 0.34])  # where it blows to: x east, z south


def drift(ground, cell):
    """Where wind and gravity leave snow: 0 = blown bare, 0.5 = as much as fell, 1 = filled. Ribs and crests lose
    it, gullies and the lee behind a ridge keep it."""
    smooth = gaussian_filter(ground, 1.0)
    dx, dz = slopes(smooth, cell)
    run = np.hypot(dx, dz)
    small = np.clip((gaussian_filter(ground, 13.0 / cell) - smooth) / 0.9, -1.6, 1.6)
    large = np.clip((gaussian_filter(ground, 45.0 / cell) - smooth) / 5.0, -1.6, 1.6)
    # Falling away from the wind is lee. Steeper than snow lies, it slides on into the gully below.
    lee = np.clip(-(dx * WIND[0] + dz * WIND[1]) / 0.7, -1.0, 1.0)
    value = 0.5 + 0.16 * small + 0.13 * large + 0.10 * lee - 0.05 * smoothstep(0.75, 1.3, run)
    # Avalanches and spindrift comb it down the fall line.
    return np.clip(0.55 * value + 0.45 * down_the_slope(value.astype(np.float32), dx, dz, 7), 0.0, 1.0).astype(np.float32)


def logistic(value):
    return 1.0 / (1.0 + np.exp(-value))


def hard_layers(ground, cell, tile_x, tile_z):
    """Where a hard layer of the mountain comes to the surface, 0..1. The layers are 78 m apart and dip a little; each
    shows for 50 to 200 m along the slope, then lies buried."""
    count = ground.shape[0]
    margin = (count - round(10000.0 / cell)) // 2
    along = (np.arange(count) - margin + 0.5) * cell
    x, z = along[None, :] + tile_x * 10000.0, along[:, None] + tile_z * 10000.0

    def noise(sizes, seed):
        return ground_noise(tile_x, tile_z, count - 2 * margin, margin, np.array(sizes), seed)

    level = (ground + 0.10 * x - 0.06 * z + 9.0 * noise([500.0], 72) + 3.0 * noise([80.0, 28.0], 73)) / 78.0
    number = np.floor(level).astype(np.int64)
    first = int(number.min())
    own = np.array([lattice(k, 0, 74) for k in range(first, int(number.max()) + 1)])[number - first]
    thick = 0.18 + 0.20 * own
    part = level - number
    # Sharp above, where the turf breaks off, and ragged below.
    layer = smoothstep(0.0, thick * 0.3, part) * (1.0 - smoothstep(thick, thick + 0.05, part))
    return (layer * smoothstep(-0.35, 0.35, noise([260.0, 70.0], 71) + 1.2 * (own - 0.5))).astype(np.float32)


def form(ground, cell, tile_x, tile_z):
    """Rock, scree and open sky, each 0..1, for one tile with its margin."""
    dx, dz = slopes(ground, cell)
    steep = np.degrees(np.arctan(np.hypot(dx, dz)))
    # Limits set against the official orthophoto of the play area: here turf climbs the headwalls, rock shows on
    # their steepest ribs, and debris lies in streaks down the gullies. Turf holds steeper on the sunny side and
    # on low ground, and from 2300 m up less and less of it holds at all. South is +z.
    facing_south = -dz / np.maximum(np.hypot(dx, dz), 1e-4)
    limit = 47.0 + 2.5 * facing_south + 8.0 * (1.0 - smoothstep(1350.0, 1950.0, ground))
    limit -= 19.0 * smoothstep(2250.0, 2900.0, ground)
    rib = np.clip((ground - gaussian_filter(ground, 25.0 / cell)) / 2.5, -1.0, 1.0)
    # A hard layer shows rock on less steep ground than a soft one: short steps at one height, one above the other (#2166).
    # Only above the forest: below, they would be grey patches among the trees.
    hard = hard_layers(ground, cell, tile_x, tile_z)
    rock = smoothstep(-6.0, 7.0, steep - limit + 5.0 * rib + (8.5 * hard - 1.5) * smoothstep(1650.0, 1900.0, ground))
    supply = debris_supply(ground, rock.astype(np.float32), cell, 110.0)
    lies = smoothstep(17.0, 27.0, steep) * (1.0 - smoothstep(38.0, 45.0, steep))
    gully = smoothstep(-0.25, 0.7, -rib)
    # High up nothing grows over it.
    streaks = np.maximum(gully, smoothstep(2150.0, 2500.0, ground))
    scree = smoothstep(0.6, 3.5, supply) * lies * (0.2 + 0.8 * streaks) * smoothstep(1450.0, 1850.0, ground) * (1.0 - rock)
    # Light from the sky changes slowly: half the grid carries it, at a quarter of the time.
    sky = np.kron(open_sky(shrink(ground, 2), 2.0 * cell, 1200.0), np.ones((2, 2), np.float32))
    return rock.astype(np.float32), scree.astype(np.float32), sky


def cover(ground, cell, tile_x, tile_z, rock, scree, sky):
    """Dry turf, heath, stones and cattle tracks (streaks, on rock and debris), each 0..1. Heath is bilberry, heather and alpenrose.

    The leading numbers are measured: the survey office's orthophoto of the play area, sorted by colour and infrared
    into turf, heaths and bare stone, against this same survey (333,000 open cells above 1600 m). Shrubs hold
    20 % of the shaded slopes and 5 % of the sunny ones, 4 % of flat ground and 25 % at 40 degrees, and end near
    2000 m; the low mats go on to about 2300 m. Turf is driest on high, flat, sunny ground. A third of the variation follows the relief; patches make the rest.
    From the air only the dark cushions show. The low mats around them, green in summer and brown-red from September
    on, cover three to four times that (photographs of the Schmittenhöhe in the quality standard): heath is both.
    """
    dx, dz = slopes(gaussian_filter(ground, 1.0), cell)
    run = np.hypot(dx, dz)
    steep = np.degrees(np.arctan(run))
    south = -dz / np.maximum(run, 0.05)
    east = -dx / np.maximum(run, 0.05)
    hollow = np.clip((gaussian_filter(ground, 30.0 / cell) - ground) / 3.0, -1.5, 1.5)
    high = (ground - 1900.0) / 200.0
    noise = lambda sizes, seed: ground_noise(tile_x, tile_z, FINE, MARGIN, np.array(sizes), seed)  # noqa: E731
    streaks = down_the_slope(noise([11.0, 17.0, 29.0], 1), dx, dz, 9)
    streaks /= max(float(streaks.std()), 1e-3)
    patches = noise([38.0, 83.0, 190.0], 2)
    dry = 0.60 + 0.05 * np.clip(high, -2.0, 2.0) - 0.06 * (steep - 25.0) / 10.0 + 0.17 * south - 0.10 * hollow
    dry += 0.9 * (np.clip(sky, 0.7, 1.0) - 0.91) + 0.10 * patches + 0.07 * streaks
    heath = -1.35 + 0.55 * (steep - 25.0) / 10.0 - 0.75 * south - 0.35 * east + 0.35 * hollow
    heath = logistic(heath + 1.35 * noise([48.0, 115.0, 270.0], 3) + 0.8 * streaks)
    heath *= (1.0 - smoothstep(2060.0, 2330.0, ground + 60.0 * patches)) * smoothstep(1250.0, 1600.0, ground)
    near_rock = np.clip(gaussian_filter(rock + scree, 18.0 / cell) * 2.0, 0.0, 1.0)
    stone = logistic(-6.2 + 0.8 * np.clip(high, -3.0, 2.0) - 0.3 * hollow + 3.4 * near_rock + 1.3 * noise([14.0, 37.0, 90.0], 4) + 0.6 * streaks)
    track = smoothstep(15.0, 23.0, steep) * (1.0 - smoothstep(34.0, 41.0, steep)) * smoothstep(1300.0, 1550.0, ground)
    track *= smoothstep(-0.5, 0.9, noise([45.0, 110.0, 240.0], 5) + 0.5 * south) * (1.0 - 0.7 * smoothstep(0.2, 0.7, heath + stone))
    # Rock and debris have no cattle on them. There the same channel holds the streaks that run down the fall line:
    # chutes of fresh gravel, light, between older ground, dark. 0.5 is neither.
    chutes = down_the_slope(noise([6.0, 11.0, 19.0], 6), dx, dz, 16)
    chutes = 0.5 + 0.24 * chutes / max(float(chutes.std()), 1e-3)
    bare = smoothstep(0.02, 0.15, gaussian_filter(rock + scree, 6.0 / cell))
    track = track * (1.0 - bare) + np.clip(chutes, 0.0, 1.0) * bare
    return [np.clip(f, 0.0, 1.0).astype(np.float32) for f in (dry, heath, stone, track)]


def pack_cover(fields):
    # 5 bits each: the shader breaks the edges up, and patches do not compress.
    return (np.round(np.clip(np.stack(fields, -1), 0.0, 1.0) * 31.0) * 255.0 / 31.0 + 0.5).astype(np.uint8)


def shrink(field, factor):
    rows, cols = field.shape
    return field.reshape(rows // factor, factor, cols // factor, factor).mean((1, 3))


# ---- Files --------------------------------------------------------------------------------------


def write_png(path: Path, pixels: np.ndarray):
    """8 or 16 bits, 1 to 4 channels: a grey + alpha 16-bit PNG is what holds two slopes."""
    pixels = np.atleast_3d(pixels)
    rows, cols, channels = pixels.shape
    raw = pixels.astype(">u2" if pixels.dtype == np.uint16 else "u1").tobytes()
    bytes_per_pixel = channels * pixels.dtype.itemsize
    lines = np.frombuffer(raw, np.uint8).reshape(rows, cols * bytes_per_pixel).astype(np.int16)
    up = np.vstack([np.zeros((1, lines.shape[1]), np.int16), lines[:-1]])
    left = np.hstack([np.zeros((rows, bytes_per_pixel), np.int16), lines[:, :-bytes_per_pixel]])
    corner = np.hstack([np.zeros((rows, bytes_per_pixel), np.int16), up[:, :-bytes_per_pixel]])
    guess = left + up - corner
    da, db, dc = np.abs(guess - left), np.abs(guess - up), np.abs(guess - corner)
    paeth = np.where((da <= db) & (da <= dc), left, np.where(db <= dc, up, corner))
    data = np.hstack([np.full((rows, 1), 4, np.uint8), ((lines - paeth) & 255).astype(np.uint8)])

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

    colour = {1: 0, 2: 4, 3: 2, 4: 6}[channels]
    header = struct.pack(">IIBBBBB", cols, rows, pixels.dtype.itemsize * 8, colour, 0, 0, 0)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(data.tobytes(), 9)) +
                     chunk(b"IEND", b""))


def read_png(path: Path) -> np.ndarray:
    with rasterio.open(path) as image:
        return np.moveaxis(image.read(), 0, -1)


def pack_form(*fields):
    return (np.clip(np.stack(fields, -1), 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)


def pack_slope(value):
    # 12 bits hold 0.1 degree. The low bits would only be noise that does not compress.
    steps = np.round(np.clip(value / SLOPE_RANGE, -1.0, 1.0) * 2047.0) + 2048.0
    return (steps * 16.0).astype(np.uint16)


# ---- The two halves -----------------------------------------------------------------------------


def played_ground(recipe):
    terrain = recipe["Terrain"]
    heights = read_png(RECIPE.parent / terrain["Heightmap"])[..., 0].astype(np.float32) / 65535.0
    return heights * terrain["HeightScaleMetres"] + terrain["BaseElevationMetres"]


def played_slopes(heights, cells):
    """The slope the terrain shader reads from the height map (TerrainPixelNormal.glsl) at each cell's centre."""
    posts = heights.shape[0]
    size = 10000.0 / (posts - 1)
    at = (np.arange(cells) + 0.5) / cells * (posts - 1)
    rows, cols = np.meshgrid(at, at, indexing="ij")

    def sample(dr, dc):
        return map_coordinates(heights, [rows + dr, cols + dc], order=1, mode="nearest", prefilter=False)

    return (sample(0, 1) - sample(0, -1)) / (2.0 * size), (sample(1, 0) - sample(-1, 0)) / (2.0 * size)


def build_play_area(sources, recipe, out):
    cell = 10000.0 / FINE
    ground, _ = sources.tile(0, 0)
    inner = slice(MARGIN, MARGIN + FINE)
    dx, dz = (s[inner, inner] for s in slopes(ground, cell))
    base_x, base_z = played_slopes(played_ground(recipe), FINE)
    # Fade out over the last 120 m: beyond the border the horizon's own height map shades the ground.
    edge = (np.arange(FINE) + 0.5) * cell
    edge = smoothstep(0.0, 120.0, np.minimum(edge, 10000.0 - edge))
    weight = np.minimum.outer(edge, edge)
    out["SliceValley_Relief.png"] = np.stack(
        [pack_slope((dx - base_x) * weight), pack_slope((dz - base_z) * weight)], -1)
    shares = form(ground, cell, 0, 0)
    out["SliceValley_Form.png"] = pack_form(*(shrink(f[inner, inner], 2) for f in (*shares, drift(ground, cell))))
    out["SliceValley_Cover.png"] = pack_cover([f[inner, inner] for f in cover(ground, cell, 0, 0, *shares)])


def posts_from(field, margin, count, extra=0):
    """Values at the corners of the tile grid, from cell centres. The mean of a quarter post spacing each way
    keeps summits; a wider one would plane them off."""
    at = np.arange(-extra, count + extra) * (FINE / (count - 1)) + margin - 0.5
    rows, cols = np.meshgrid(at, at, indexing="ij")
    return map_coordinates(gaussian_filter(field, 1.5), [rows, cols], order=1, prefilter=False)


def build_horizon(sources, recipe, out, tiles):
    horizon = recipe["Crops"]["Horizon"]
    terrain = recipe["Terrain"]
    count = horizon["TileResolution"]
    cell = 10000.0 / FINE
    inner = slice(MARGIN, MARGIN + FINE)

    def one(tile):
        x, z = tile
        ground, fall = sources.tile(x, z)
        heights = posts_from(ground, MARGIN, count) - posts_from(fall, MARGIN, count)
        if max(abs(x), abs(z)) == 1:
            # The play area is the satellite model, which stands on the treetops. Meet it at the border and let
            # the difference run out over 700 m: broad parts of it slowly, single trees at once.
            # Built with 24 posts of its neighbours, so two tiles agree about the edge they share.
            size = 10000.0 / (count - 1)
            extra = 24
            axis = np.arange(-extra, count + extra) * size - 5000.0
            east, south = np.meshgrid(axis + x * 10000.0, axis + z * 10000.0)
            lat, lon, _ = tangent_to_geodetic(sources.lat0, sources.lon0, east, -south)
            step = sources.satellite_at(lat, lon) - posts_from(ground, MARGIN, count, extra)
            away = np.hypot(np.maximum(np.abs(east) - 5000.0, 0.0), np.maximum(np.abs(south) - 5000.0, 0.0))
            broad = gaussian_filter(step, 160.0 / size, mode="nearest", truncate=4.0)
            change = broad * (1.0 - smoothstep(0.0, 700.0, away)) + (step - broad) * (1.0 - smoothstep(0.0, 130.0, away))
            heights = heights + change[extra:-extra, extra:-extra]
        value = (heights - terrain["BaseElevationMetres"]) / terrain["HeightScaleMetres"]
        encoded = (value + 1.0) / 4.0
        if encoded.min() < 0.0 or encoded.max() > 1.0:
            raise SystemExit(f"tile {x} {z} leaves the encoded height range")
        rock, scree, sky = form(ground, cell, x, z)
        coarse = FINE // (count - 1)
        shares = pack_form(*(shrink(f[inner, inner], coarse) for f in (rock, scree, sky, drift(ground, cell))))
        grown = pack_cover([shrink(f[inner, inner], coarse) for f in cover(ground, cell, x, z, rock, scree, sky)])
        return np.round(encoded * 65535.0).astype(np.uint16), shares, grown

    for tile in tiles:
        x, z = tile
        out[f"Horizon/tile_{x}_{z}.png"], out[f"Horizon/form_{x}_{z}.png"], out[f"Horizon/cover_{x}_{z}.png"] = one(tile)
        print(f"tile {x} {z}", flush=True)
    for x, z in tiles:
        here = out[f"Horizon/tile_{x}_{z}.png"].astype(np.int64)
        for name, mine, theirs in ((f"Horizon/tile_{x + 1}_{z}.png", np.s_[:, -1], np.s_[:, 0]),
                                   (f"Horizon/tile_{x}_{z + 1}.png", np.s_[-1], np.s_[0])):
            if name in out and np.abs(here[mine] - out[name].astype(np.int64)[theirs]).max() > 1:
                raise SystemExit(f"tile {x} {z} and {name} disagree along the edge they share")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cache", type=Path, default=REPO / "build-cached/dem-cache")
    parser.add_argument("--check", action="store_true", help="compare with the committed files; write nothing")
    parser.add_argument("--play-area-only", action="store_true")
    args = parser.parse_args()
    recipe = json.loads(RECIPE.read_text(encoding="utf-8"))
    sources = Sources(recipe, args.cache.resolve())
    sources.check_pins()
    tiles = [(x, z) for z in range(-RADIUS, RADIUS + 1) for x in range(-RADIUS, RADIUS + 1) if x or z]
    if args.play_area_only:
        tiles = []
    # Network first, a few tiles at a time; the building itself uses every core numba is given.
    with ThreadPoolExecutor(4) as pool:
        list(pool.map(lambda t: sources.tile(*t) and None, [(0, 0), *tiles]))
    out: dict[str, np.ndarray] = {}
    build_play_area(sources, recipe, out)
    build_horizon(sources, recipe, out, tiles)

    digest = hashlib.sha256()
    worst = 0
    for name, pixels in sorted(out.items()):
        digest.update(name.encode() + np.ascontiguousarray(pixels).tobytes())
        path = RECIPE.parent / name
        if args.check:
            committed = read_png(path).astype(np.int64)
            # Another processor may round the last bit of a float differently: one step is not a difference.
            step = 16 if name.endswith("Relief.png") else 1
            off = int(np.abs(committed - np.atleast_3d(pixels).astype(np.int64)).max())
            worst = max(worst, off)
            if off > step:
                raise SystemExit(f"{name}: differs from the committed file by {off}")
        else:
            write_png(path, pixels)
    print(f"{'checked' if args.check else 'wrote'} {len(out)} files, pixels {digest.hexdigest()}, largest difference {worst}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
