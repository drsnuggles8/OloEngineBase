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

The pipeline: [kestrel-art-pipeline.md](../../../../../docs/guides/kestrel-art-pipeline.md).

## Provenance

KESTREL original: every map is synthesised from seeded noise by the script above, under the
[project licence](../../../LICENSE). No photographs, scans or third-party textures were used.
