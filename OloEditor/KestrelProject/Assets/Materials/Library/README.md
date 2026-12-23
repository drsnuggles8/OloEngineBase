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

`RubbleStone`, `LimeRender`, `ShingleRoof` and `SnowSettled` tile; `TrimTimber`, `TrimJoinery`,
`TrimLift` and `TrimSki` are trim sheets: stacks of strips that repeat along U, plus cells used once
(panes, signs, plates). The layout is `TRIMS` in `Tools/ArtPipeline/kestrel_scans.py`, and a
generator names a strip as `TrimLift:green`. They are what the
[quality standard](../../../docs/content/asset-quality-standard.md) asks new assets to use.

```powershell
python OloEditor/KestrelProject/Tools/ArtPipeline/build_scans.py          # needs numpy, scipy, Pillow
python OloEditor/KestrelProject/Tools/ArtPipeline/build_scans.py --check
```

The scans (about 200 MB) are downloaded once into `~/.cache/kestrel-scans`, checked against the
pinned hashes, and never committed.

The pipeline: [kestrel-art-pipeline.md](../../../../../docs/guides/kestrel-art-pipeline.md).

## Provenance

The sets of #1930 are KESTREL originals: every map is synthesised from seeded noise by
`build_materials.py`, under the [project licence](../../../LICENSE). The scan-based sets derive from
CC0 scans by Poly Haven, listed with their authors in [NOTICE.txt](NOTICE.txt).
