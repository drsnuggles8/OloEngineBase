# kestrel-terrain: real elevation data into KESTREL terrain

Rebuilds KESTREL's slice-valley terrain from its recipe, reproducibly (issue #1732; AUD-20). The
recipe and provenance record live in
[OloEditor/KestrelProject/Assets/Terrain/SliceValley/](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/README.md).

```bash
python tools/kestrel-terrain/build_terrain.py               # fetch, crop, import (writes the crop and the height map)
python tools/kestrel-terrain/build_terrain.py --crop-only   # fetch and crop only
python tools/kestrel-terrain/build_terrain.py --check       # crop byte-compared; the crop re-imported and compared with the height map; assets untouched
```

The script only downloads: every GeoTIFF is read and written by the engine
(`OloEngine/src/OloEngine/Terrain/Import/`), through tests of a built `OloEngine-Tests`
(`build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe` by default, `--tests-exe` otherwise). The
executable must be built from this checkout: the tests read and write the project tree their build
was configured from, so the script refuses one whose `CMakeCache.txt` names another source tree.
Needs Python 3.10+ (standard library only) and the committed crop fetched from Git LFS
(`git lfs pull`): an unfetched pointer fails every step, and the crop step says it is a pointer.

## What each step does

1. **Fetch.** Downloads the recipe's western and eastern tiles from the AWS Open Data mirror into `--cache`
   (`build-cached/dem-cache/`, git-ignored) and checks its SHA-256 against the recipe. A changed
   tile stops the run: new data needs its licence and heights reviewed before the recipe moves.
2. **Crop.** Runs `KestrelSliceTerrain.CropsTheSourceTile` with `OLO_KESTREL_TERRAIN_SOURCE=<tile>`
   and `OLO_KESTREL_TERRAIN_CROP=write`: the engine reads the cloud-optimised GeoTIFF
   (`ReadGeoTiff`), takes the window of whole posts that covers the import box plus
   `Crops.Gameplay.MarginPosts` (`CropWindowForBox`), copies those posts (`CropRaster`, no resampling) and
   writes them as an uncompressed Float32 GeoTIFF (`WriteGeoTiff`). The window must equal the
   recipe's `Crops.Gameplay.Window`, so a changed box shows up in review. The test prints the window it
   computed.
3. **Import.** Runs `KestrelSliceTerrain.ExportsTheHeightmapFromTheCommittedCrop` with
   `OLO_KESTREL_TERRAIN_EXPORT=1`: the engine importer reprojects, resamples and writes the 16-bit
   height map, so the game's terrain comes from the same code any other game would use. Then it
   runs `KestrelSliceTerrain.TheHorizonStandsWhereGlo30HasIt`: the engine mosaics the two verified
   rasters, samples the 70 km square and compares it with the committed mountain tiles, which
   `build_form.py` makes from another survey. It writes none of them. `--crop-only` uses just the
   western source and gameplay window.

`--check` runs `KestrelSliceTerrain.*` with `OLO_KESTREL_TERRAIN_CROP=check` and leaves the terrain
assets untouched (it may download the tile into the cache): the crop step writes a temporary crop
and requires the committed one to be byte-identical, and the other tests re-import the committed
crop and compare the result with the decoded height map, to one 16-bit step. Each of those tests
must run and pass; an older `OloEngine-Tests` that lacks one fails the check.
`KestrelSliceTerrain.TheRecipesCropWindowIsTheEnginesWindow` checks the recipe's window on every
test run, without the tile.

## What is only drawn

`build_form.py` makes the files that change how the mountain looks and not where it is (#2173): the
relief, the shares of rock, scree and open sky, where snow drifts, what grows on open ground, and the mountains around the
play area. `build_ground_detail.py` makes the tile that gives open ground its grain. What each file
holds: [terrain form](../../docs/guides/terrain-form.md). Why this way:
[mountain quality standard](../../OloEditor/KestrelProject/docs/content/mountain-quality-standard.md).

```bash
python -m pip install -r tools/kestrel-terrain/requirements.txt
python tools/kestrel-terrain/build_form.py                    # fetch, build, write: about 25 minutes
python tools/kestrel-terrain/build_form.py --check            # build and compare with the committed files
python tools/kestrel-terrain/build_form.py --play-area-only   # the relief and form of the 10 km square only
python tools/kestrel-terrain/build_ground_detail.py           # the tile of open ground: half a minute; also --check
python tools/kestrel-terrain/preview_form.py --out <folder>   # pictures without the engine; --light today|settings|air
```

1. **Fetch.** Reads the parts it needs of six files of the Austrian laser survey (BEV ALS DTM, 1 m,
   CC BY 4.0, 6 to 12 GB each) from their 4 m overview. The recipe's `Survey.Tiles` pins each by its
   ETag, because a hash would need the whole file. Bavaria comes from the GLO-30 tiles above. What was
   read stays in `--cache`.
2. **One rule for all 49 squares.** Each 10 km square is sampled on the same 4.88 m grid with 1.25 km of
   its neighbours, turned into rock, scree and open sky, and only then averaged to the size it ships at.
3. **Rock** is ground steeper than turf holds: 47°, more on sunny and low ground, less above 2300 m, and
   sooner on a rib than in a hollow. The mountain has hard layers, 78 m apart and dipping a little, which show rock 7° sooner:
   they give short steps at one height, one above the other (#2166). They count from 1650 to 1900 m on,
   above the forest. Where they lie is computed, the slope is the survey's.
   **Scree** is what that rock sheds, carried down the fall line and fading over 110 m, where it is flat enough to lie.
   The limits were set by eye against the orthophoto.
4. **What grows on open ground** follows rules measured on the survey office's orthophoto (`cover`): heath on steep and
   shaded slopes in sweeps along the fall line, straw on high and sunny ones, stones near rock, cattle tracks
   between 15° and 41°. On rock and debris the track channel holds streaks of fresh and old gravel instead.
5. **Relief** is the survey's slope minus the slope the terrain shader reads from the game's height map.
6. **Snow drift** (`drift`): less on ribs and crests, more in gullies and on the lee side of the prevailing wind, combed down the
   fall line. The wind is the snow surface's own (`SnowSettings.Surface.WindDirectionDegrees`).
7. **The mountains' heights** are the survey's, lowered for the Earth's curvature. In the first 700 m
   outside the play area they run over into the satellite model the ground inside comes from.

The files are the asset. Regenerating them on another machine may differ in the last bit, which `--check`
accepts.

## Changing the mountain

1. Edit the recipe's `Import` block (centre, extents, resolution) and set `Source` to the tile that
   holds the box (its SHA-256, and its `Columns` / `Rows`: 3600 x 3600 below 50° N). The box must
   be at least 200 m on each side: the source checks leave out an edge band (two terrain cells, and
   20 m) and require at least the whole rows and columns of posts the rest must hold.
2. Run the script with `--crop-only` and copy the window it prints into `Crops.Gameplay.Window`. The crop step
   trial-imports the crop before writing it, so a `Crops.Gameplay.MarginPosts` too small for the filter's
   reach (Catmull-Rom reads two posts past a node) fails there instead of writing a crop.
3. Run the script. The import step prints the imported range
   (`[ KESTREL ] imported 1025^2, <min> .. <max> m`) before it normalises; if the recipe's range does
   not hold it, normalisation then fails naming the same span.
4. Set `Terrain.BaseElevationMetres` / `HeightScaleMetres` to a range that holds it (the importer
   refuses one that clips), update `KestrelStart.olo`'s terrain (`WorldSizeX/Z`, `HeightScale`, the
   entity's X/Z at minus half the extents) and the provenance README.
5. Run the script again. `KestrelSliceTerrainTest` fails until all of it agrees.
