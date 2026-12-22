#!/usr/bin/env python3
"""Build the tile that gives KESTREL's open ground its grain from 40 m to 3 km (#2173).

    python tools/kestrel-terrain/build_ground_detail.py            # build, write
    python tools/kestrel-terrain/build_ground_detail.py --check    # build, compare with the committed files

Two 1024 x 1024 maps, one tile 204.8 m wide (0.2 m a pixel), read by include/TerrainOpenGround.glsl:

    Ground_Fields.png   R turf tone, G shrub field, B stone field, A patch field
    Ground_Slopes.png   RG slope of the shrub cushions along x and z, BA slope of the stones

A FIELD holds its own rank: exactly the share s of its pixels lies above 1 - s. The shader cuts a share out of it
and gets whole cushions and whole stones with sharp edges, as many as the share asks for.

The turf tone is real: the brightness of open turf in the survey office's orthophoto of this valley (BEV, 0.2 m,
CC BY 4.0), without everything wider than 10 m, quilted into a tile. Needs the network. The other fields are made.
"""

from __future__ import annotations

import argparse
import sys
import urllib.request
from pathlib import Path

import numba as nb
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_form as bf  # noqa: E402
import rasterio  # noqa: E402
from rasterio.warp import transform  # noqa: E402
from rasterio.windows import Window  # noqa: E402
from scipy.ndimage import gaussian_filter, map_coordinates  # noqa: E402

SIZE = 1024
PIXEL = 0.2
SLOPE_RANGE = 1.5  # twins: TerrainOpenGround::kSlopeRange, OPEN_GROUND_SLOPE_RANGE
OUT = bf.RECIPE.parent
PHOTO = "https://data.bev.gv.at/download/DOP/20250415/2024260_Mosaik_RGB.tif"
PHOTO_ETAG = "2a83755ca-6303b655c1080"  # 11.4 GB: a hash would need the whole file
# Open turf without trees, stones or roads: centre x, z and half sizes in game metres.
TURF = [(497.0, -3754.0, 32.0, 32.0), (475.0, -3602.0, 32.0, 32.0), (548.0, -3986.0, 32.0, 32.0), (834.0, -4208.0, 32.0, 22.0),
        (-2141.0, -4858.0, 28.0, 28.0), (-2609.0, -863.0, 32.0, 26.0), (-3652.0, -350.0, 20.0, 32.0), (-2345.0, 45.0, 32.0, 32.0)]


def blur(field, metres):
    return gaussian_filter(field, metres / PIXEL, mode="wrap")


def rank(field):
    order = np.argsort(field, axis=None, kind="stable")
    out = np.empty(field.size, np.float32)
    out[order] = (np.arange(field.size) + 0.5) / field.size
    return out.reshape(field.shape)


def photo(recipe, centre_x, centre_z, half_x, half_z):
    """Linear brightness of the orthophoto at game positions, one value every PIXEL metres."""
    settings = recipe["Import"]
    axis_x = np.arange(-half_x, half_x, PIXEL) + centre_x
    axis_z = np.arange(-half_z, half_z, PIXEL) + centre_z
    east, south = np.meshgrid(axis_x, axis_z)
    lat, lon, _ = bf.tangent_to_geodetic(np.radians(settings["CentreLatDeg"]), np.radians(settings["CentreLonDeg"]), east, -south)
    xs, ys = transform("EPSG:4326", "EPSG:31255", lon.ravel(), lat.ravel())
    with rasterio.open("/vsicurl/" + PHOTO) as data:
        cols = (np.array(xs) - data.transform.c) / data.transform.a - 0.5
        rows = (np.array(ys) - data.transform.f) / data.transform.e - 0.5
        c0, r0 = int(cols.min()) - 1, int(rows.min()) - 1
        part = data.read(window=Window(c0, r0, int(cols.max()) + 3 - c0, int(rows.max()) + 3 - r0)).astype(np.float32) / 255.0
    part = np.where(part <= 0.04045, part / 12.92, ((part + 0.055) / 1.055) ** 2.4)
    grey = 0.2126 * part[0] + 0.7152 * part[1] + 0.0722 * part[2]
    return map_coordinates(grey, [rows - r0, cols - c0], order=1, prefilter=False).reshape(east.shape)


@nb.njit(cache=True)
def cheapest_cut(cost):
    """The path down `cost` that crosses the least of it."""
    rows, cols = cost.shape
    total = cost.copy()
    for r in range(1, rows):
        for c in range(cols):
            total[r, c] += total[r - 1, max(c - 1, 0) : min(c + 2, cols)].min()
    path = np.zeros(rows, np.int64)
    path[-1] = np.argmin(total[-1])
    for r in range(rows - 2, -1, -1):
        low = max(path[r + 1] - 1, 0)
        path[r] = low + np.argmin(total[r, low : min(path[r + 1] + 2, cols)])
    return path


def quilt(sources, rng, block=96, overlap=24):
    """A tile without a seam, from pieces of real turf joined where they agree best. A piece with a path, a stone
    or a bush in it would be recognised each time it returns, so it is left out."""
    plain = []
    for source in sources:
        marks = (np.abs(gaussian_filter(source, 1.5)) > 0.2).astype(np.float32).cumsum(0).cumsum(1)
        marks = np.pad(marks, ((1, 0), (1, 0)))
        found = marks[block:, block:] - marks[:-block, block:] - marks[block:, :-block] + marks[:-block, :-block]
        plain.append(np.argwhere(found <= max(np.quantile(found, 0.35), 8))[::7])
    starts = [(k, r, c) for k, places in enumerate(plain) for r, c in places if r < sources[k].shape[0] - block and c < sources[k].shape[1] - block]
    print(f"{len(starts)} places to cut turf from")
    used = []
    step = block - overlap
    count = SIZE // step
    size = count * step
    out = np.zeros((size, size), np.float32)
    done = np.zeros((size, size), bool)
    for i in range(count):
        for j in range(count):
            rows = (np.arange(block) + i * step) % size
            cols = (np.arange(block) + j * step) % size
            here, known = out[np.ix_(rows, cols)], done[np.ix_(rows, cols)]
            best, error = None, np.inf
            for _ in range(80):
                k, r, c = starts[rng.integers(len(starts))]
                piece = sources[k][r : r + block, c : c + block]
                turn = rng.integers(4)
                piece = piece[:: 1 - 2 * (turn & 1), :: 1 - (turn & 2)]
                off = ((piece - here) ** 2)[known].mean() if known.any() else 0.0
                near = sum(1 for (k2, r2, c2) in used if k2 == k and abs(r2 - r) + abs(c2 - c) < block)
                off = (off + 1e-3) * (1.0 + 0.5 * near)
                if off < error:
                    best, error, place = piece, off, (k, r, c)
            used.append(place)
            take = np.ones((block, block), np.float32)
            gap = (best - here) ** 2
            for edge, flip in ((0, False), (0, True), (1, False), (1, True)):
                g = gap if edge == 0 else gap.T
                k = known if edge == 0 else known.T
                g, k = (g[:, ::-1], k[:, ::-1]) if flip else (g, k)
                if not k[block // 2, : overlap // 2].all():
                    continue
                cut = cheapest_cut(np.ascontiguousarray(g[:, :overlap]))
                side = np.clip((np.arange(block)[None, :] - cut[:, None]) / 4.0 + 0.5, 0.0, 1.0)
                side = side[:, ::-1] if flip else side
                take = np.minimum(take, side if edge == 0 else side.T)
            take[~known] = 1.0
            out[np.ix_(rows, cols)] = here * (1.0 - take) + best * take
            done[np.ix_(rows, cols)] = True
    at = (np.arange(SIZE) + 0.5) / SIZE * size - 0.5
    r, c = np.meshgrid(at, at, indexing="ij")
    return map_coordinates(out, [r, c], order=1, mode="grid-wrap", prefilter=False)


@nb.njit(cache=True)
def cushions(centres, radii, tops, priority, size):
    """Overlapping domes: the canopy they make, and for each pixel the first dome to grow there."""
    height = np.zeros((size, size), np.float32)
    first = np.zeros((size, size), np.float32)
    for k in range(len(radii)):
        reach = int(radii[k] * 1.3) + 2
        r0, c0 = int(centres[k, 0]), int(centres[k, 1])
        for r in range(r0 - reach, r0 + reach + 1):
            for c in range(c0 - reach, c0 + reach + 1):
                dr, dc = r - centres[k, 0], c - centres[k, 1]
                angle = np.arctan2(dr, dc)
                edge = radii[k] * (1.0 + 0.14 * np.sin(3 * angle + 9 * tops[k]) + 0.09 * np.sin(7 * angle + 23 * priority[k]))
                d = np.sqrt(dr * dr + dc * dc) / edge
                if d < 1.0:
                    h = tops[k] * (1.0 - d * d) ** 0.6
                    i, j = r % size, c % size
                    if h > height[i, j]:
                        height[i, j] = h
                    first[i, j] = max(first[i, j], priority[k] - 0.05 * d * d)
    return height, first


@nb.njit(cache=True)
def blocks(centres, radii, tilt, faces, priority, size):
    """Broken stones: each the cut of a few planes, leaning its own way."""
    height = np.zeros((size, size), np.float32)
    first = np.zeros((size, size), np.float32)
    for k in range(len(radii)):
        reach = int(radii[k] * 1.6) + 2
        r0, c0 = int(centres[k, 0]), int(centres[k, 1])
        for r in range(r0 - reach, r0 + reach + 1):
            for c in range(c0 - reach, c0 + reach + 1):
                dr, dc = (r - centres[k, 0]) / radii[k], (c - centres[k, 1]) / radii[k]
                h = 0.55 + tilt[k, 0] * dr + tilt[k, 1] * dc
                for f in range(faces.shape[1]):
                    h = min(h, 1.7 * (faces[k, f, 1] - dr * np.sin(faces[k, f, 0]) - dc * np.cos(faces[k, f, 0])))
                if h > 0.0:
                    i, j = r % size, c % size
                    metres = h * radii[k] * 0.2
                    if priority[k] > first[i, j]:
                        first[i, j] = priority[k]
                        height[i, j] = metres
    return height, first


def pink(rng, finest, widest):
    """Noise with the same strength at every size between two sizes in metres, as real ground has."""
    out = np.zeros((SIZE, SIZE), np.float32)
    size = finest
    while size <= widest:
        octave = blur(rng.standard_normal((SIZE, SIZE)).astype(np.float32), size / 2.5)
        octave -= blur(octave, size)
        out += octave / octave.std()
        size *= 2.0
    return out / out.std()


def slope_of(height):
    along_z = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) / (2 * PIXEL)
    along_x = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) / (2 * PIXEL)
    return along_x, along_z


def build(recipe):
    rng = np.random.default_rng(2173)
    request = urllib.request.Request(PHOTO, method="HEAD")
    actual = urllib.request.urlopen(request, timeout=60).headers["ETag"].strip('"')
    if actual != PHOTO_ETAG:
        raise SystemExit(f"The orthophoto's ETag is {actual}, not {PHOTO_ETAG}. Review the new data first.")
    # Turf.
    sources = []
    for place in TURF:
        tone = np.log(np.maximum(photo(recipe, *place), 1e-3))
        tone = tone - gaussian_filter(tone, 10.0 / PIXEL / 2.355)
        sources.append(np.clip(tone, -0.45, 0.45).astype(np.float32))
    turf = quilt(sources, rng)
    turf -= turf.mean()
    # Shrubs: cushions 0.6 to 2 m across the radius, in groups.
    groups = pink(rng, 5.0, 20.0)
    count = 26000
    centres = rng.random((count, 2)) * SIZE
    radii = (0.45 + 1.1 * rng.random(count) ** 2.0) / PIXEL
    order = groups[centres[:, 0].astype(int), centres[:, 1].astype(int)]
    canopy, first = cushions(centres, radii, 0.25 + 0.55 * rng.random(count), (2.5 + 0.55 * order + 0.5 * rng.standard_normal(count)), SIZE)
    canopy += 0.05 * pink(rng, 0.4, 0.8)
    shrub = rank(first + 1e-4 * rng.random(first.shape))
    # Stones: many small, few large, in fields.
    groups = pink(rng, 4.0, 32.0)
    count = 90000
    centres = rng.random((count, 2)) * SIZE
    metres = np.clip(0.22 * (1.0 - rng.random(count)) ** (-1.0 / 2.1), 0.22, 2.2)
    faces = np.stack([(np.arange(6) + rng.random((count, 6)) * 0.8) * np.pi / 3.0, 0.55 + 0.45 * rng.random((count, 6))], -1)
    order = groups[centres[:, 0].astype(int), centres[:, 1].astype(int)]
    field, first = blocks(centres, metres / PIXEL, 0.45 * rng.standard_normal((count, 2)), faces,
                          3.0 + 0.8 * order + 0.6 * rng.standard_normal(count), SIZE)
    stone = rank(first + 1e-4 * rng.random(first.shape))
    patches = rank(pink(rng, 0.8, 26.0))

    def signed(value):
        return np.clip(value / SLOPE_RANGE, -1.0, 1.0) * 127.0 + 127.5

    tone = np.clip(turf / 0.45, -1.0, 1.0) * 127.0 + 127.5
    fields = np.stack([tone, shrub * 255.0, stone * 255.0, patches * 255.0], -1)
    slopes = np.stack([signed(s) for s in (*slope_of(canopy), *slope_of(field))], -1)
    print(f"turf tone {turf.std():.3f}, shrub slope {slope_of(canopy)[0].std():.2f}, stone slope {slope_of(field)[0].std():.2f}")
    return {"Ground_Fields.png": np.clip(fields, 0, 255).astype(np.uint8), "Ground_Slopes.png": np.clip(slopes, 0, 255).astype(np.uint8)}


def main() -> int:
    import json

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="compare with the committed files; write nothing")
    args = parser.parse_args()
    for name, pixels in build(json.loads(bf.RECIPE.read_text(encoding="utf-8"))).items():
        if args.check:
            off = np.abs(bf.read_png(OUT / name).astype(int) - pixels.astype(int))
            # A rank moves by a step where another processor rounds a sine differently.
            if np.percentile(off, 99.9) > 1:
                raise SystemExit(f"{name}: differs from the committed file")
        else:
            bf.write_png(OUT / name, pixels)
        print(name)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
