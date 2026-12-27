# Norway spruce

The reference tree of the [environment quality standard](../../../../docs/content/environment-quality-standard.md) (#2166). Four
trees share one atlas. All are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects.

| Mesh | What it is | Real size | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `SpruceStand` | forest tree: bare stem with dead branches below, narrow crown | 25 m, stem 42 cm | 10,368 | 3,178 |
| `SpruceEdge` | forest edge or clearing: branches almost to the ground, one side longer | 20 m, stem 44 cm | 12,662 | 3,634 |
| `SpruceYoung` | regrowth | 8 m, stem 13 cm | 3,296 | 1,382 |
| `SpruceSnag` | standing dead tree | 16 m, stem 34 cm | 544 | 114 |

Give each a layer height near its real size: its stem and needles are drawn for it.

## How it is built

`python build_spruce.py` (numpy, scipy, Pillow; no Blender; about four minutes, seconds with `--trees-only`).
`--check` fails when a published file differs.

- **Atlas** (`kestrel_needles.py`): each spray is grown as axis, side shoots, twigs and single needles, about 50,000 strokes, and drawn at
  four times the final size. Coverage is then scaled so that the alpha test at 0.5 keeps the spray's area. The left fifth is
  spruce-like bark from a scan ([NOTICE](NOTICE.txt)). It repeats along V.
- **Tree** (`kestrel_conifer.py`): branches stand in whorls with single ones between, with a forester's stem profile. Each branch is
  a wooden ribbon with sprays left and right that droop more towards the crown's base, and a hanging comb under long ones.
- **Middle level**: the same branches with a third of the sprays, each larger. So outline and colour stay.

## Using it in a foliage layer

`MeshPath` to one mesh, `NormalMapPath` to `SpruceAtlasNormal.png`, `ThicknessMapPath` to `SpruceAtlasThickness.png`,
`AlphaCutoff: 0.5`, `BaseColor: [1, 1, 1]`.

- Bark and needles share the atlas because a layer has one normal and one thickness map for all its parts.
- The bark in the atlas is redder than spruce bark is, because a layer's `BaseColor` falls on the stem as well: the start scene's `[0.64, 0.84, 0.70]` made it blue-grey. With another tint, or once the
  engine leaves bark untinted, give `bark_strip` its old colour back (linear 0.108, 0.083, 0.060).
- The normal map must stay BC7: the leaf shader reads its blue channel, which BC5 does not store.
- Thickness: R = how much light passes, G = where snow can rest (#2165), B is free.
- Normals follow the branch: up on top, sideways at the edges, outwards on hanging twigs.
