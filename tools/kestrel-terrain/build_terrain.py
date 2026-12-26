#!/usr/bin/env python3
"""Rebuild the ground KESTREL is played on from its recipe: fetch the raw GLO-30 tile and check its
SHA-256, then let the engine crop it and import the crop into the terrain height map. What is only
drawn, the mountains around included, comes from build_form.py.

    python tools/kestrel-terrain/build_terrain.py                # fetch, crop, import, check
    python tools/kestrel-terrain/build_terrain.py --crop-only    # fetch and crop only
    python tools/kestrel-terrain/build_terrain.py --check        # regenerate both, compare, write nothing

The recipe is OloEditor/KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json. Every
GeoTIFF is read and written by the engine (OloEngine/src/OloEngine/Terrain/Import/), through tests
of OloEngine-Tests; this script only downloads. See README.md beside it for each step.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import subprocess
import tempfile
import urllib.request
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent.parent
RECIPE = REPO / "OloEditor/KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json"
START_SCENE = REPO / "OloEditor/KestrelProject/Assets/Scenes/KestrelStart.olo"
DEFAULT_TESTS = REPO / "build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe"
CROP_TEST = "KestrelSliceTerrain.CropsTheSourceTile"
HORIZON_TEST = "KestrelSliceTerrain.TheHorizonStandsWhereGlo30HasIt"
EXPORT_TEST = "KestrelSliceTerrain.ExportsTheHeightmapFromTheCommittedCrop"
CHECK_TESTS = "KestrelSliceTerrain.*"
# What --check establishes: each must run and pass, not just some test of the suite (an older
# executable may lack some). The export test is optional there: it skips by design.
CHECK_REQUIRED = (
    CROP_TEST,
    "KestrelSliceTerrain.TheRecipesCropWindowIsTheEnginesWindow",
    "KestrelSliceTerrain.CommittedHeightmapIsTheImportOfTheCommittedCrop",
    "KestrelSliceTerrain.SummitAndValleyMatchTheSourceCropWithinOneMetre",
    "KestrelSliceTerrain.TheRuntimeSurfaceHoldsTheSummitAndValleyWithinOneMetre",
    "KestrelSliceTerrain.StartScenePlacesTheValleyAtTrueScale",
)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(url: str, expected_sha256: str, cache: Path) -> Path:
    cache.mkdir(parents=True, exist_ok=True)
    # Named by the full expected digest, and only verified bytes are ever moved there: two recipes
    # that pin different bytes never share a path, and a concurrent run can only replace the file
    # with the same verified bytes.
    target = cache / f"{expected_sha256}-{url.rsplit('/', 1)[-1]}"
    if target.exists() and sha256(target) == expected_sha256:
        return target
    print(f"fetch {url}")
    partial = target.with_suffix(f".{os.getpid()}.part")
    try:
        urllib.request.urlretrieve(url, partial)
        actual = sha256(partial)
        if actual != expected_sha256:
            raise SystemExit(
                f"{url}: SHA-256 {actual} is not the recipe's {expected_sha256}. The mirror changed the "
                "tile; review the new data and its licence before updating the recipe."
            )
        partial.replace(target)
    finally:
        partial.unlink(missing_ok=True)
    return target


def require_own_build(tests_exe: Path) -> None:
    """The tests read and write the KestrelProject of the source tree their build was configured
    from (OLO_TEST_EDITOR_ROOT is fixed by CMake), not of the working directory: an executable built
    in another checkout would crop, export and check THAT checkout's terrain. Refuse it."""
    for folder in tests_exe.parents:
        cache = folder / "CMakeCache.txt"
        if cache.is_file():
            for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
                if line.startswith("CMAKE_HOME_DIRECTORY:"):
                    source = Path(line.split("=", 1)[1].strip()).resolve()
                    if source != REPO.resolve():
                        raise SystemExit(f"{tests_exe} was built from {source}, not this checkout ({REPO}): its "
                                         "terrain tests would read and write that tree's KestrelProject")
                    return
            break
    raise SystemExit(f"{tests_exe}: no CMakeCache.txt above it names its source tree; pass an OloEngine-Tests "
                     "built from this checkout")


def sync_geo_reference(recipe: dict, check: bool) -> None:
    settings = recipe["Import"]
    if settings["NorthOffsetDegrees"] != 180.0 or settings["MirrorAzimuth"] is not True:
        raise SystemExit("The elevation importer projects east along +X and north along -Z")
    values = {
        "LatitudeDegrees": settings["CentreLatDeg"],
        "LongitudeDegrees": settings["CentreLonDeg"],
        "BaseElevationMetres": recipe["Terrain"]["BaseElevationMetres"],
        "NorthOffsetDegrees": settings["NorthOffsetDegrees"],
        "MirrorAzimuth": settings["MirrorAzimuth"],
    }
    existing = START_SCENE.read_text(encoding="utf-8")

    def component_pattern(name):
        return re.compile(rf"^    {name}:\n(?:^      [^\n]*\n)+", re.MULTILINE)

    def parsed(raw):
        try:
            return json.loads(raw)
        except ValueError:
            return raw.strip()

    def same_value(current, wanted):
        # Compare values, not text: the editor writes `180` where json.dumps writes `180.0`.
        if isinstance(current, bool) or isinstance(wanted, bool):
            return current is wanted
        if isinstance(current, (int, float)) and isinstance(wanted, (int, float)):
            return math.isclose(current, wanted, rel_tol=1e-6, abs_tol=1e-6)
        return current == wanted

    def sync_fields(scene, component, fields):
        """Set `fields` in the component block in place. Lines whose value already matches are
        kept byte for byte and in their original order, so an ordinary editor save (which writes
        the fields in serializer order) is not a difference; missing fields are appended."""
        pattern = component_pattern(component)

        def update(match):
            remaining = dict(fields)
            out = []
            for line in match.group().splitlines(keepends=True):
                key, _, raw = line.partition(":")
                top_level = line.startswith("      ") and not line.startswith("       ")
                name = key.strip()
                if top_level and name in remaining:
                    wanted = remaining.pop(name)
                    if not same_value(parsed(raw), wanted):
                        line = f"      {name}: {json.dumps(wanted)}\n"
                out.append(line)
            out.extend(f"      {name}: {json.dumps(value)}\n" for name, value in remaining.items())
            return "".join(out)

        updated, count = pattern.subn(update, scene)
        if count != 1:
            raise SystemExit(f"{START_SCENE}: expected one {component} block")
        return updated

    def numeric_field(text, name):
        match = re.search(rf"^      {name}:\s*([^\n]+)$", text, re.MULTILINE)
        if not match:
            raise SystemExit(f"{START_SCENE}: missing {name}")
        return float(match.group(1))

    weather = component_pattern("KestrelWeatherComponent").search(existing)
    if not weather:
        raise SystemExit(f"{START_SCENE}: missing weather authoring")
    # This recipe's unrotated terrain is authored with world Y=0 at the base.
    # Bake derived defaults for Edit and Simulate, where the game clock is idle.
    updated = sync_fields(existing, "KestrelGeoReferenceComponent", values)
    updated = sync_fields(updated, "TimeOfDayComponent", {
        "LatitudeDegrees": values["LatitudeDegrees"],
        "NorthOffsetDegrees": values["NorthOffsetDegrees"],
    })
    cloud_base = numeric_field(weather.group(), "CloudBaseAltitudeMetres")
    # Match the cloudscape renderer's kMinimumCloudLayerThicknessMetres.
    cloud_top = max(numeric_field(weather.group(), "CloudTopAltitudeMetres"), cloud_base + 100.0)
    updated = sync_fields(updated, "CloudscapeComponent", {
        "LayerBottom": cloud_base - values["BaseElevationMetres"],
        "LayerTop": cloud_top - values["BaseElevationMetres"],
    })
    if existing != updated:
        if check:
            raise SystemExit(f"{START_SCENE}: geo-reference differs from the terrain recipe")
        START_SCENE.write_text(updated, encoding="utf-8", newline="\n")


def run_engine(tests_exe: Path, gtest_filter: str, env_extra: dict[str, str], must_run: tuple[str, ...]) -> None:
    """Run the engine's tests and require that they ran: an executable older than the tests selects
    nothing and exits 0, and a skipped step must not read as a regenerated or checked file."""
    if not tests_exe.exists():
        raise SystemExit(f"{tests_exe} not found: build OloEngine-Tests first, or pass --tests-exe")
    env = {k: v for k, v in os.environ.items() if not k.startswith("OLO_KESTREL_TERRAIN_")}
    env.update(env_extra)
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "result.json"
        cmd = [str(tests_exe), f"--gtest_filter={gtest_filter}", f"--gtest_output=json:{report}"]
        print("run", " ".join(cmd[:2]), " ".join(f"{k}={v}" for k, v in env_extra.items()))
        result = subprocess.run(cmd, cwd=REPO, env=env)
        if result.returncode != 0:
            raise SystemExit(f"engine step failed ({result.returncode})")
        try:
            suites = json.loads(report.read_text(encoding="utf-8")).get("testsuites", [])
        except (OSError, ValueError) as error:
            raise SystemExit(f"engine step wrote no readable result ({error})")
    # A skipped test still reports COMPLETED; gtest marks it with a "skipped" result field.
    ran = {t.get("name") for suite in suites for t in suite.get("testsuite", [])
           if t.get("result") == "COMPLETED" and "skipped" not in t}
    if not ran:
        raise SystemExit(f"engine step ran no test matching {gtest_filter}: is {tests_exe} older than the tests?")
    missing = [name for name in must_run if name.split(".", 1)[1] not in ran]
    if missing:
        raise SystemExit(f"{', '.join(missing)} did not run: is {tests_exe} older than the tests?")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cache", type=Path, default=REPO / "build-cached/dem-cache",
                        help="where raw tiles are kept (git-ignored build tree by default)")
    parser.add_argument("--tests-exe", type=Path, default=DEFAULT_TESTS)
    parser.add_argument("--crop-only", action="store_true", help="fetch and crop; skip the height map")
    parser.add_argument("--check", action="store_true", help="regenerate and compare; write nothing")
    args = parser.parse_args()
    tests_exe = args.tests_exe.resolve()  # the tests run with cwd = REPO: a relative path must not move
    if not tests_exe.exists():
        raise SystemExit(f"{tests_exe} not found: build OloEngine-Tests first, or pass --tests-exe")
    require_own_build(tests_exe)

    recipe = json.loads(RECIPE.read_text(encoding="utf-8"))
    source = recipe["Source"]
    tile = fetch(source["Url"], source["Sha256"], args.cache).resolve()
    crop_env = {"OLO_KESTREL_TERRAIN_SOURCE": str(tile), "OLO_KESTREL_TERRAIN_CROP": "check" if args.check else "write"}
    if not args.crop_only:
        east = recipe["Crops"]["Horizon"]["EastSource"]
        crop_env["OLO_KESTREL_TERRAIN_EAST"] = str(fetch(east["Url"], east["Sha256"], args.cache).resolve())

    if args.check:
        # The crop must be the engine's byte-exact crop of the tile; the other tests re-import it
        # and compare the committed height map to one 16-bit step.
        if args.crop_only:
            run_engine(tests_exe, CROP_TEST, crop_env, (CROP_TEST,))
        else:
            sync_geo_reference(recipe, check=True)
            run_engine(tests_exe, CHECK_TESTS, crop_env, CHECK_REQUIRED + (HORIZON_TEST,))
        return 0
    run_engine(tests_exe, CROP_TEST, crop_env, (CROP_TEST,))
    if not args.crop_only:
        run_engine(tests_exe, EXPORT_TEST, {"OLO_KESTREL_TERRAIN_EXPORT": "1"}, (EXPORT_TEST,))
        run_engine(tests_exe, HORIZON_TEST, crop_env, (HORIZON_TEST,))
        sync_geo_reference(recipe, check=False)
        run_engine(tests_exe, CHECK_TESTS, {}, CHECK_REQUIRED[1:])
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
