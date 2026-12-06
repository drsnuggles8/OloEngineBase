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
(`build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe` by default, `--tests-exe` otherwise).
Needs Python 3.10+ (standard library only).

## What each step does

1. **Fetch.** Downloads the recipe's tile from the AWS Open Data mirror into `--cache`
   (`build-cached/dem-cache/`, git-ignored) and checks its SHA-256 against the recipe. A changed
   tile stops the run: new data needs its licence and heights reviewed before the recipe moves.
2. **Crop.** Runs `KestrelSliceTerrain.CropsTheSourceTile` with `OLO_KESTREL_TERRAIN_SOURCE=<tile>`
   and `OLO_KESTREL_TERRAIN_CROP=write`: the engine reads the cloud-optimised GeoTIFF
   (`ReadGeoTiff`), takes the window of whole posts that covers the import box plus
   `Crop.MarginPosts` (`CropWindowForBox`), copies those posts (`CropRaster`, no resampling) and
   writes them as an uncompressed Float32 GeoTIFF (`WriteGeoTiff`). The window must equal the
   recipe's `Crop.Window`, so a changed box shows up in review; the test prints the window it
   computed.
3. **Import.** Runs `KestrelSliceTerrain.ExportsTheHeightmapFromTheCommittedCrop` with
   `OLO_KESTREL_TERRAIN_EXPORT=1`: the engine importer reprojects, resamples and writes the 16-bit
   height map, so the game's terrain comes from the same code any other game would use. Then it
   runs `KestrelSliceTerrain.*` to check the result.

`--check` runs `KestrelSliceTerrain.*` with `OLO_KESTREL_TERRAIN_CROP=check` and leaves the terrain
assets untouched (it may download the tile into the cache): the crop step writes a temporary crop
and requires the committed one to be byte-identical, and the other tests re-import the committed
crop and compare the result with the decoded height map, to one 16-bit step. Each of those tests
must run and pass; an older `OloEngine-Tests` that lacks one fails the check.
`KestrelSliceTerrain.TheRecipesCropWindowIsTheEnginesWindow` checks the recipe's window on every
test run, without the tile.

## Changing the mountain

Edit the recipe's `Import` block (centre, extents, resolution), set `Source` to the tile that holds
the box (with its SHA-256 and its `Columns` / `Rows`: 3600 x 3600 below 50° N), run the script,
copy the window it prints into `Crop.Window`, and run it again. The import step prints the imported range (`[ KESTREL ] imported 1025^2, <min> .. <max> m`)
before it normalises; if the recipe's range does not hold it, normalisation then fails naming the
same span. Set `Terrain.BaseElevationMetres` / `HeightScaleMetres` to a range that holds it (the
importer refuses one that clips) and run it a third time. The source checks require at least 90 % of
the posts the box should hold, so any box size works. Update `KestrelStart.olo`'s terrain
(`WorldSizeX/Z`, `HeightScale`, the entity's X/Z at minus half the extents) and the provenance
README. `KestrelSliceTerrainTest` fails until all of it agrees.
