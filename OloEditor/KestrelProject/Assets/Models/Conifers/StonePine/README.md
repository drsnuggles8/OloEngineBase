# Stone pine

The tree of the highest forest, *Pinus cembra*: a dense blunt crown of rounded clumps, every brush turned up ([environment quality standard](../../../../docs/content/environment-quality-standard.md), #2166).
The trees are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects, and share one set of cards.

| Mesh | What it is | Real size | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `StonePine` | free-standing on a pasture, in its prime: needles almost to the ground | 13 m, stem 62 cm | 10,248 | 2,940 |
| `StonePineOld` | very old: a stout stem, an uneven crown, its top gone long ago | 11 m, stem 90 cm | 8,814 | 2,616 |
| `StonePineYoung` | young: single boughs that all turn up, daylight between them | 4.5 m, stem 13 cm | 4,528 | 1,100 |

Give each a layer height near its real size: its needles are drawn for it.

## How it is built

`python build_stone_pine.py` (numpy, scipy, Pillow; no Blender; about 35 seconds on six cores, seconds with `--trees-only`). `--check` fails when a published file differs.

- **Brushes** (`kestrel_stone_pine.py`): the mountain pine's, with needles of 7 to 9 cm that stand looser and bluer.
- **Cards**: a single brush; a bough's end with three or four, for the young tree; a whole closed clump with ten in three rows, for the old ones, whose foliage must hide the stem.
- **Crown**: boughs stand evenly over its outline and end in a flattened ball, with cards on its upper and outer side. The dark gaps between the balls are what one knows the tree by from afar.
  Two larger cards inside each keep the daylight out.

## Using it in a foliage layer

As the [spruce](../Spruce/README.md#using-it-in-a-foliage-layer), with `StonePineAtlasNormal.png`, `StonePineAtlasThickness.png` and `AlphaCutoff: 0.5`. It needs a tint of its own (`BaseColor`), because the start scene
is brighter than the preview; it has none yet. It holds no snow of its own: the engine lays it on.

## Not there yet

- **The look is not approved.** It has not been seen in the game, and its cost there is not measured.
- No cones, and no tree with a dead top or several stems, though both are common at the tree line.

## Measured against

Photographs, looked at only, none is in the repository: [in its prime](https://commons.wikimedia.org/wiki/File:Albeck_Seebachern_Schafferalm_Zirbelkiefern_und_Laerchen_01112013_045.jpg) (CC BY-SA 3.0 at), [young](https://commons.wikimedia.org/wiki/File:Arollambin.jpg) (CC BY-SA 4.0), [very old](https://commons.wikimedia.org/wiki/File:Gro%C3%9Farl_-_Flickr_-_-ErWin.jpg) (CC BY-SA 2.0).
