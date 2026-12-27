# European larch

Needles in tufts, a crown one looks through, and four faces in a year ([environment quality standard](../../../../docs/content/environment-quality-standard.md),
#2166). The six trees are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects, and share one set of cards.

| Mesh | What it is | Real size | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `LarchOld…` | old and free-standing, for pastures and the tree line: a stout stem, few heavy crooked limbs, a second leader. **One among many**: twin tops are rare | 15 m, stem 74 cm | 12,338 | 4,074 |
| `LarchOldB…` | the same kind of tree with one top | 18 m, stem 68 cm | 9,046 | 3,126 |
| `LarchStand…` | grown up in a stand: a bare stem with dead stubs, a narrow crown in the upper half. **Most larches of a forest look like this** | 24 m, stem 36 cm | 8,334 | 2,768 |
| `LarchStandB…` | the same from a more open stand: a broader crown that starts lower and touches its neighbours' | 21 m, stem 40 cm | 8,078 | 2,574 |
| `LarchYoung…` | young, with room: a slender cone that runs out into one long shoot | 9 m, stem 17 cm | 9,116 | 3,042 |
| `LarchYoungB…` | younger and lower, its branches almost to the ground | 6 m, stem 11 cm | 5,654 | 1,888 |

Each comes as `…Green`, `…Gold`, `…Bare` and `…Snow`. **The four are one mesh** (`LarchOld.bin`) with another colour map: green from May, golden in October,
bare from November, and bare with snow on limbs and twigs. A game that can exchange a layer's colour map needs only one of the four. **The engine cannot do that yet.**

Give each a layer height near its real size: its stem and twigs are drawn for it.

## How it is built

`python build_larch.py` (numpy, scipy, Pillow; no Blender; about 90 seconds on six cores, seconds with `--trees-only`; `--season Bare Snow` draws only those).
`--check` fails when a published file differs.

- **Sprays** (`kestrel_larch.py`): a side branch from beside, with shoots up and ahead and long ones that fall like a curtain, and the same in any other plane through its line.
  Each twig has a spur every 31 mm and a tuft of 17 to 26 needles on each; the last part of a shoot has single needles; cones sit on the older wood. A spray is grown once and drawn
  once for each season. In the pictures without needles it has more fine twigs, which nobody would see among needles.
- **Trees**: every limb is a tube of wood, because in winter one sees it. An old tree has few heavy limbs that bend and fork, and gaps between them; a slender one many thin
  branches and a long shoot at its top. Side branches stand **all round** a limb, on cards that are never level: level cards make a crown of shelves, as a cedar has.
  A limb's strip of bark meets on its upper side: there the winter picture has its snow.
- **Middle level**: the same limbs with a third of the side branches, each larger.

## Using it in a foliage layer

As the [spruce](../Spruce/README.md#using-it-in-a-foliage-layer): `NormalMapPath` to `LarchAtlasNormal.png`, `ThicknessMapPath` to `LarchAtlasThickness.png`, `AlphaCutoff: 0.5`,
`BaseColor` as below. The engine's snow lies on it as on the spruces (seen after a snowfall, 27 December):
for that the thickness map's green channel is at least 0.65 wherever there is wood or needles, and the cards' normals point more upward than the cards do. Relief and thickness are the green tree's in every season; where a bare twig stands they fit, the rest is cut away.

The start scene is much brighter than the preview; untinted, the bare tree is salmon pink. Seen in the start valley at 11:00 (Deferred, OpenGL, 27 December 2026), first values, not approved:

| Face | `BaseColor` | `TransmissionStrength` |
|---|---|---:|
| `…Gold` | [0.94, 0.92, 0.28] | 0.12, colour [0.46, 0.42, 0.04] |
| `…Green` | [0.72, 0.84, 0.55] | 0.12, colour [0.30, 0.40, 0.10] |
| `…Bare` | [0.36, 0.38, 0.40] | 0 |

Give the layer `ImpostorAtlasResolution: 1024` and the `…Mid` mesh as `MiddleMeshPath`: all layers share one memory for their distance pictures, and with 2048 it was full in the start scene.

## Give each tree a tint

No two larches of a stand turn on the same day, and one colour for all is seen at once. Measured on crowns in [the photograph of a stand in autumn](https://commons.wikimedia.org/wiki/File:Arancione.jpg),
linear green over linear red:

| Crown | Green / red | Times ours |
|---|---:|---:|
| deep orange | 0.46 | 0.77 |
| orange | 0.54 to 0.58 | 0.90 to 0.97 |
| **ours, `…Gold`** | **0.60** | 1 |
| golden yellow | 0.65 | 1.08 |
| still partly green | 0.86, red about 0.65 of the others' | 1.43 |

So multiply each golden tree's green by 0.77 to 1.08, most of them between 0.90 and 1.08, and draw one in ten or so in `…Green` or between the two (**the shares are reasoned**, not counted).

## Not there yet

- The owner approved the look as the direction on 27 December 2026. **How it is planted in the valley is not approved yet.** Its cost in the game is not measured.
- **In the game use `…Bare` in winter, not `…Snow`.** Trees hold no snow of their own ([standard](../../../../docs/content/environment-quality-standard.md)): the engine lays the simulated
  snow on what points up, and would snow on the painted one a second time. `…Snow` is for pictures and for what draws trees without that snow.
- **Spruces beside them are not too dark.** An earlier version of this page said that our spruce has two thirds of the brightness of its photograph. That was the preview's mistake: Blender
  turns a card's normal round on its back side, the engine turns it to the viewer. With the engine's rule (`preview_nature.py`) the crown's mean linear luminance is 0.027; the photograph's 0.028.
- Snow lies on limbs and twigs as after one quiet night, not in loads.

## Measured against

Only looked at, their licence does not allow a copy here: [an old larch in winter, Guarda](https://commons.wikimedia.org/wiki/File:Larch_in_Guarda_(crop).jpg),
[young ones in autumn](https://commons.wikimedia.org/wiki/File:HerbstL%C3%A4rchen.jpg), [young ones in summer, Maloja](https://commons.wikimedia.org/wiki/File:2011-08-01_12-21-22_Switzerland_Maloja.jpg),
[a stand in autumn](https://commons.wikimedia.org/wiki/File:Arancione.jpg), [twigs, tufts and a cone](https://commons.wikimedia.org/wiki/File:Larix_decidua_02.JPG).

## Provenance

KESTREL original geometry and pictures, generated by the Python source in this directory, except the bark: a CC0 scan ([NOTICE](NOTICE.txt)).
