# kestrel-terrain: real elevation data into KESTREL terrain

Rebuilds a KESTREL real-terrain asset from its recipe, reproducibly (issue #1732; AUD-20). The
slice valley's recipe and provenance record live in
[OloEditor/KestrelProject/Assets/Terrain/SliceValley/](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/README.md).

```bash
python tools/kestrel-terrain/build_terrain.py               # fetch, crop, import (writes the crop and the height map)
python tools/kestrel-terrain/build_terrain.py --crop-only   # fetch and crop only
python tools/kestrel-terrain/build_terrain.py --check       # crop byte-compared, height map re-imported to one 16-bit step; writes nothing
python tools/kestrel-terrain/build_terrain.py --recipe <path/to/Name.terrain.json> --crop-only   # another recipe: crop only
```

The reader's offline tests (pre-commit hook `kestrel-terrain-geotiff-tests`; it must refuse what the engine refuses; the fixtures are shared with
the C++ tests through the GeoTIFF fuzz corpus): `python -m unittest discover -s tools/kestrel-terrain/tests`.

Needs Python 3.10+ with numpy, and a built `OloEngine-Tests`
(`build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe` by default, `--tests-exe` otherwise) for
the import step.

## What each step does

1. **Fetch.** Downloads the recipe's tile from the AWS Open Data mirror into `--cache`
   (`build-cached/dem-cache/`, git-ignored) and checks its SHA-256 against the recipe. A changed
   tile stops the run: new data needs its licence and heights reviewed before the recipe moves.
2. **Crop.** Decodes the cloud-optimised GeoTIFF ([olo_dem/geotiff.py](olo_dem/geotiff.py): DEFLATE,
   floating-point predictor, tiles) and writes the window of whole posts that covers the import box
   plus `Crop.MarginPosts`, as an uncompressed Float32 GeoTIFF. Posts are copied, not resampled. The
   window must equal the recipe's `Crop.Window`, so a changed box shows up in review.
3. **Import.** Runs `OloEngine-Tests --gtest_filter=KestrelSliceTerrain.ExportsTheHeightmapFromTheCommittedCrop`
   with `OLO_KESTREL_TERRAIN_EXPORT=1`: the engine's own importer
   (`OloEngine/src/OloEngine/Terrain/Import/`) reprojects, resamples and writes the 16-bit height
   map, so the game's terrain comes from the same code any other game would use. Then it runs
   `KestrelSliceTerrain.*` to check the result.

`--check` repeats steps 1 and 2 into a temporary file and requires the committed crop to be
byte-identical, then runs `KestrelSliceTerrain.*` (which re-imports the crop and compares the
height map to one 16-bit step).

## Changing the mountain

Edit the recipe's `Import` block (centre, extents, resolution), set `Source` to the tile that holds
the box (with its SHA-256), run the script, copy the window it prints into `Crop.Window`, and run it
again. The import step prints the imported range (`[ KESTREL ] imported 1025^2, <min> .. <max> m`)
before it normalises; if the recipe's range does not hold it, normalisation then fails naming the
same span. Set `Terrain.BaseElevationMetres` / `HeightScaleMetres` to a range that holds it (the
importer refuses one that clips) and run it a third time. Update `KestrelStart.olo`'s
terrain (`WorldSizeX/Z`, `HeightScale`, the entity's X/Z at minus half the extents) and the
provenance README. `KestrelSliceTerrainTest` fails until all of it agrees.
