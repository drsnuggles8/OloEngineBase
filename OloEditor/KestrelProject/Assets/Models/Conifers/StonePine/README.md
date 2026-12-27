# Stone pine

The tree of the highest forest, *Pinus cembra*: a dense blunt crown of rounded clumps, every brush turned up ([environment quality standard](../../../../docs/content/environment-quality-standard.md), #2166).
The trees are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects, and share one set of cards.

| Mesh | What it is | Real size | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `StonePine` | free-standing on a pasture, in its prime: needles almost to the ground | 13 m, stem 62 cm | 10,268 | 2,952 |
| `StonePineOld` | very old: a stout stem, an uneven crown, its top gone long ago | 11 m, stem 90 cm | 8,720 | 2,656 |
| `StonePineYoung` | young: single boughs that all turn up, daylight between them | 4.5 m, stem 13 cm | 4,548 | 1,112 |

Give each a layer height near its real size: its needles are drawn for it.

## How it is built

`python build_stone_pine.py` (numpy, scipy, Pillow; no Blender; about 35 seconds on six cores, seconds with `--trees-only`). `--check` fails when a published file differs.

- **Brushes** (`kestrel_stone_pine.py`): the mountain pine's, with needles of 7 to 9 cm that stand looser and bluer.
- **Cards**: a single brush; a bough's end with three or four, for the young tree; a whole closed clump with ten in three rows, for the old ones, whose foliage must hide the stem.
- **Crown**: boughs stand evenly over its outline and end in a flattened ball, with cards on its upper and outer side. The dark gaps between the balls are what one knows the tree by from afar.
  Two larger cards inside each keep the daylight out.

## Using it in a foliage layer

As the [spruce](../Spruce/README.md#using-it-in-a-foliage-layer), with `StonePineAtlasNormal.png`, `StonePineAtlasThickness.png` and `AlphaCutoff: 0.5`. Seen in the start valley at 11:00 (Deferred, OpenGL, 27 December 2026),
`BaseColor: [0.60, 0.70, 0.52]` with `TransmissionStrength: 0.05` fits it between spruces and larches. It holds no snow of its own: the engine lays it on.

`ImpostorAtlasResolution: 1024` and `MiddleMeshPath` as for the [larch](../Larch/README.md#using-it-in-a-foliage-layer).

## Not there yet

- The owner approved the look as the direction on 27 December 2026. **How it is planted in the valley is not approved yet.** Its cost in the game is not measured.
- No cones, and no tree with a dead top or several stems, though both are common at the tree line.

## Measured against

Photographs, looked at only, none is in the repository: [in its prime](https://commons.wikimedia.org/wiki/File:Albeck_Seebachern_Schafferalm_Zirbelkiefern_und_Laerchen_01112013_045.jpg) (CC BY-SA 3.0 at), [young](https://commons.wikimedia.org/wiki/File:Arollambin.jpg) (CC BY-SA 4.0), [very old](https://commons.wikimedia.org/wiki/File:Gro%C3%9Farl_-_Flickr_-_-ErWin.jpg) (CC BY-SA 2.0).
