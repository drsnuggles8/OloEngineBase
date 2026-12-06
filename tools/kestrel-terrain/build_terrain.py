#!/usr/bin/env python3
"""Rebuild a KESTREL real-terrain asset from its recipe: the raw GLO-30 tile, the committed crop,
then the terrain height map the engine importer makes from that crop.

    python tools/kestrel-terrain/build_terrain.py                # all three steps
    python tools/kestrel-terrain/build_terrain.py --crop-only    # fetch + crop, no engine step
    python tools/kestrel-terrain/build_terrain.py --check        # regenerate, compare, write nothing

The recipe is OloEditor/KestrelProject/Assets/Terrain/<Name>/<Name>.terrain.json (default: the
slice valley). See README.md beside this script for what each step does and why.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from olo_dem.geotiff import crop, read_geotiff, write_geotiff  # noqa: E402

REPO = HERE.parent.parent
DEFAULT_RECIPE = REPO / "OloEditor/KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json"
DEFAULT_TESTS = REPO / "build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe"
EXPORT_TEST = "KestrelSliceTerrain.ExportsTheHeightmapFromTheCommittedCrop"
CHECK_TESTS = "KestrelSliceTerrain.*"

# WGS 84, as the engine's ElevationImport.cpp.
A = 6378137.0
F = 1.0 / 298.257223563
E2 = F * (2.0 - F)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(url: str, expected_sha256: str, cache: Path) -> Path:
    cache.mkdir(parents=True, exist_ok=True)
    target = cache / url.rsplit("/", 1)[-1]
    if not target.exists() or sha256(target) != expected_sha256:
        print(f"fetch {url}")
        partial = target.with_suffix(".part")
        urllib.request.urlretrieve(url, partial)
        partial.replace(target)
    actual = sha256(target)
    if actual != expected_sha256:
        raise SystemExit(
            f"{target.name}: SHA-256 {actual} is not the recipe's {expected_sha256}. The mirror changed the "
            "tile; review the new data and its licence before updating the recipe."
        )
    return target


def tangent_plane_to_geodetic(centre_lat: float, centre_lon: float, east: float, north: float):
    """(lat, lon) in degrees under a point of the WGS 84 tangent plane at the centre: the engine's
    TangentPlaneToGeodetic (plane point to ECEF, ECEF to geodetic), so the crop covers exactly the
    positions the importer will sample."""
    lat0, lon0 = math.radians(centre_lat), math.radians(centre_lon)
    n0 = A / math.sqrt(1.0 - E2 * math.sin(lat0) ** 2)
    origin = (n0 * math.cos(lat0) * math.cos(lon0), n0 * math.cos(lat0) * math.sin(lon0),
              n0 * (1.0 - E2) * math.sin(lat0))
    e_axis = (-math.sin(lon0), math.cos(lon0), 0.0)
    n_axis = (-math.sin(lat0) * math.cos(lon0), -math.sin(lat0) * math.sin(lon0), math.cos(lat0))
    x, y, z = (origin[i] + east * e_axis[i] + north * n_axis[i] for i in range(3))
    lon = math.atan2(y, x)
    r = math.hypot(x, y)
    lat = math.atan2(z, r * (1.0 - E2))
    for _ in range(8):
        n = A / math.sqrt(1.0 - E2 * math.sin(lat) ** 2)
        h = r / math.cos(lat) - n
        lat = math.atan2(z, r * (1.0 - E2 * n / (n + h)))
    return math.degrees(lat), math.degrees(lon)


def crop_window(raster, centre_lat: float, centre_lon: float, east_m: float, north_m: float, margin_posts: int):
    """Whole-post rows/cols covering every position the importer samples, plus `margin_posts` on
    every side (Catmull-Rom reads two posts past a node: the recipe's margin of 4 covers it).

    The bound comes from the geometry, not an estimate. The box outline is mapped exactly as the
    importer maps it (tangent_plane_to_geodetic). Along a meridian edge (east fixed) latitude and
    longitude are monotone in the north offset; along a parallel edge (north fixed) longitude is
    monotone in the east offset and latitude is even in it and monotone in its magnitude (the
    ellipsoid is symmetric about the central meridian). So every extreme row and column lies at a
    corner or an edge midpoint, and those eight points are taken exactly. Dense samples along each
    edge are added on top, which can only widen the window.

    Longitudes are taken in the raster's continuous domain, as ImportElevation does: across the
    antimeridian atan2 answers -179.99 for a raster that runs 179.9 .. 180.1.
    """
    half_e, half_n = 0.5 * east_m, 0.5 * north_m
    points = [(se * half_e, sn * half_n) for se in (-1, 1) for sn in (-1, 1)]  # corners
    points += [(0.0, half_n), (0.0, -half_n), (half_e, 0.0), (-half_e, 0.0)]  # edge midpoints
    steps = 2 * max(4, int(max(east_m, north_m) / 50.0))
    for k in range(steps + 1):
        t = k / steps - 0.5
        points += [(t * east_m, half_n), (t * east_m, -half_n), (half_e, t * north_m), (-half_e, t * north_m)]
    mid_lon = raster.origin_lon + 0.5 * (raster.cols - 1) * raster.pixel_lon
    cols, rows = [], []
    for east, north in points:
        lat, lon = tangent_plane_to_geodetic(centre_lat, centre_lon, east, north)
        turns = (lon - mid_lon) / 360.0
        lon -= 360.0 * math.copysign(math.floor(abs(turns) + 0.5), turns)  # std::round: half away from zero
        cols.append(raster.col_of_lon(lon))
        rows.append(raster.row_of_lat(lat))
    row0 = math.floor(min(rows)) - margin_posts
    row1 = math.ceil(max(rows)) + margin_posts
    col0 = math.floor(min(cols)) - margin_posts
    col1 = math.ceil(max(cols)) + margin_posts
    if row0 < 0 or col0 < 0 or row1 >= raster.rows or col1 >= raster.cols:
        raise SystemExit("the import box (with its margin) leaves the source tile; pick another centre")
    return row0, col0, row1 - row0 + 1, col1 - col0 + 1


def run_engine(tests_exe: Path, gtest_filter: str, export: bool) -> None:
    """Run the engine's tests and require that they ran: an executable older than the tests selects
    nothing and exits 0, which must not read as a regenerated or checked height map."""
    tests_exe = tests_exe.resolve()  # it runs with cwd = REPO: a relative path must not move
    if not tests_exe.exists():
        raise SystemExit(f"{tests_exe} not found: build OloEngine-Tests first, or pass --tests-exe")
    env = dict(os.environ)
    if export:
        env["OLO_KESTREL_TERRAIN_EXPORT"] = "1"
    else:
        env.pop("OLO_KESTREL_TERRAIN_EXPORT", None)
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "result.json"
        cmd = [str(tests_exe), f"--gtest_filter={gtest_filter}", f"--gtest_output=json:{report}"]
        print("run", " ".join(cmd[:2]), "(export)" if export else "")
        result = subprocess.run(cmd, cwd=REPO, env=env)
        if result.returncode != 0:
            raise SystemExit(f"engine step failed ({result.returncode})")
        try:
            suites = json.loads(report.read_text(encoding="utf-8")).get("testsuites", [])
        except (OSError, ValueError) as error:
            raise SystemExit(f"engine step wrote no readable result ({error})")
    # A skipped test still reports COMPLETED; gtest marks it with a "skipped" result field.
    ran = [t for suite in suites for t in suite.get("testsuite", [])
           if t.get("result") == "COMPLETED" and "skipped" not in t]
    if not ran:
        raise SystemExit(f"engine step ran no test matching {gtest_filter}: is {tests_exe} older than the tests?")
    if export and not any(t.get("name") == EXPORT_TEST.split(".", 1)[1] for t in ran):
        raise SystemExit("the export test did not run")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--recipe", type=Path, default=DEFAULT_RECIPE)
    parser.add_argument("--cache", type=Path, default=REPO / "build-cached/dem-cache",
                        help="where raw tiles are kept (git-ignored build tree by default)")
    parser.add_argument("--tests-exe", type=Path, default=DEFAULT_TESTS)
    parser.add_argument("--crop-only", action="store_true", help="fetch and crop; skip the engine import")
    parser.add_argument("--check", action="store_true", help="regenerate and compare; write nothing")
    args = parser.parse_args()

    recipe_path = args.recipe.resolve()
    if recipe_path != DEFAULT_RECIPE.resolve() and not args.crop_only:
        # The engine step's tests are bound to the slice valley's recipe and files; another recipe
        # would "succeed" without the engine ever importing it.
        raise SystemExit("the engine step imports only the slice valley recipe; pass --crop-only for another recipe")
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
    folder = recipe_path.parent
    source = recipe["Source"]
    imp = recipe["Import"]

    tile = fetch(source["Url"], source["Sha256"], args.cache)
    raster = read_geotiff(tile)
    window = crop_window(raster, imp["CentreLatDeg"], imp["CentreLonDeg"], imp["ExtentEastMetres"],
                         imp["ExtentNorthMetres"], recipe["Crop"]["MarginPosts"])
    recorded = recipe["Crop"]["Window"]
    if list(window) != [recorded["Row"], recorded["Column"], recorded["Rows"], recorded["Columns"]]:
        print(f"crop window {window} differs from the recipe's {recorded}", file=sys.stderr)
        if args.check:
            return 1
    cropped = crop(raster, *window)
    crop_path = folder / recipe["Crop"]["File"]

    if args.check:
        with tempfile.TemporaryDirectory() as tmp:
            fresh = Path(tmp) / crop_path.name
            write_geotiff(fresh, cropped)
            if fresh.read_bytes() != crop_path.read_bytes():
                print(f"{crop_path.name}: does not match a fresh crop of the source tile", file=sys.stderr)
                return 1
        print(f"{crop_path.name}: identical to a fresh crop ({window[2]} x {window[3]} posts)")
        if not args.crop_only:
            run_engine(args.tests_exe, CHECK_TESTS, export=False)
        return 0

    write_geotiff(crop_path, cropped)
    print(f"wrote {crop_path} ({window[2]} x {window[3]} posts, rows/cols from {window[0]}, {window[1]})")
    if recorded != {"Row": window[0], "Column": window[1], "Rows": window[2], "Columns": window[3]}:
        print("update the recipe's Crop.Window to the window above", file=sys.stderr)
        return 1
    if not args.crop_only:
        run_engine(args.tests_exe, EXPORT_TEST, export=True)
        run_engine(args.tests_exe, CHECK_TESTS, export=False)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
