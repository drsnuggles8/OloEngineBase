# KESTREL material library

Tiling PBR texture sets for KESTREL's 1950s lifts and buildings (#1930): painted and galvanised
steel, larch boards and shingles, fieldstone, lime plaster, snow, gravel, and snow-dusted
shingles, fieldstone and paint. Each set is `<Name>Color.png` (sRGB BC7), `<Name>Normal.png`
(OpenGL convention, BC5) and `<Name>ORM.png` (occlusion, roughness, metalness; BC7 linear), with
its saved import settings. Materials, their tints, their physical repeat in metres and their
texture budgets are listed in `Tools/ArtPipeline/kestrel_materials.py`; models reference the maps
as `../../../Materials/Library/<Map>.png`.

Rebuild from the repository root with Python 3.10+ and numpy, and check the committed maps are
the script's output:

```powershell
python OloEditor/KestrelProject/Tools/ArtPipeline/build_materials.py
python OloEditor/KestrelProject/Tools/ArtPipeline/build_materials.py --check
```

## Scan-based sets (#2147)

`RubbleStone`, `LimeRender`, `BoardWall`, `ShingleRoof`, `GravelYard` and `SnowSettled` tile. `LimeRender` and `BoardWall`
tile only along a wall, whose height is one storey, foot to eaves; `ShingleRoof` only along the eave, because each of
its twelve courses is drawn once and the lowest ones carry the moss. `TrimTimber`, `TrimJoinery`,
`TrimVillage`, `TrimWindow`, `TrimLift` and `TrimSki` are trim sheets: stacks of strips that repeat along U, plus cells used once
(panes, signs, plates). The layout is `TRIMS` in `Tools/ArtPipeline/kestrel_scans.py`, and a
generator names a strip as `TrimLift:green`. They are what the
[quality standard](../../../docs/content/asset-quality-standard.md) asks new assets to use.

```powershell
python OloEditor/KestrelProject/Tools/ArtPipeline/build_scans.py          # needs numpy, scipy, Pillow
python OloEditor/KestrelProject/Tools/ArtPipeline/build_scans.py --check
```

Five more trim sheets, for slopes, machines and props, have their layout and painters in
`Tools/ArtPipeline/kestrel_slope_sheets.py` and a script of their own: `TrimSlope` (sign paint, peeled poles, planks, bamboo,
hemp, iron, cloth), `TrimSigns` (every lettered board, disc and plate, and the clock's dial), `TrimBoards` (markers and arrow boards without text,
with their post, for the names the game writes; also the signs of rental, workshop and lookout, a blue flag, straw and the finish banner), `TrimProps` (striped canvas, beech, barrel
oak, light metal, wool) and `TrimMachine` (the groomer's paint, track, glass and lamps).
The same script writes `PisteMap`, the painted mountain on the panorama board (`kestrel_panorama.py`): one picture of 1,024 pixels, on its own so
that the player's own runs can take its place (#2296).

```powershell
python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py [TrimSigns ...]
python OloEditor/KestrelProject/Tools/ArtPipeline/build_slope_sheets.py --check
```

Colour and normal maps are 2048 pixels, 683 to 1,024 per metre (2,560 where `GravelYard` is used as `Granite`), ORM maps half that: 12 MiB
a set on the graphics card. The layout is counted in 1024 units whatever the map size (`MAP_SCALE`).

`TrimVehicle` and the paints `CarPaint<Colour>` belong to the vehicles and have a script of their own, `build_vehicle_sheets.py`
(layout and painters in `kestrel_vehicle_sheets.py`). A paint has only a colour map, 1024 pixels; `CarPaintNormal` and `CarPaintORM`
serve all of them.

The scans (about 580 MB) are downloaded once into `~/.cache/kestrel-scans`, checked against the
pinned hashes, and never committed.

The pipeline: [kestrel-art-pipeline.md](../../../../../docs/guides/kestrel-art-pipeline.md).

## Provenance

The sets of #1930 are KESTREL originals: every map is synthesised from seeded noise by
`build_materials.py`, under the [project licence](../../../LICENSE). The scan-based sets derive from
CC0 scans by Poly Haven, listed with their authors in [NOTICE.txt](NOTICE.txt).
