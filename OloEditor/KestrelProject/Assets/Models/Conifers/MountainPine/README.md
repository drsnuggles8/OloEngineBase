# Mountain pine

The bush of the tree line, *Pinus mugo*: broad, many-stemmed, every end turned up like a candle ([environment quality standard](../../../../docs/content/environment-quality-standard.md),
#2166). The bushes are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects, and share one set of cards.

| Mesh | What it is | Real height | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `MountainPineGreen` | free-standing, higher than a guest, several domes grown together | 2.3 m, about 4.5 m across | 10,960 | 2,308 |
| `MountainPineSnow` | the same after a snowfall: pads of snow on the shoots | 2.3 m | 12,640 | 2,828 |
| `MountainPineHump` | the same deep in winter: a hump of snow, some ends looking out | 2.6 m | 3,488 | 642 |
| `MountainPineLowGreen` | low and broad, for covering slopes | 1.2 m, about 5 m across | 10,960 | 2,308 |
| `MountainPineLowSnow` | after a snowfall | 1.2 m | 12,640 | 2,828 |
| `MountainPineLowHump` | deep in winter | 1.5 m | 4,098 | 726 |

Give each a layer height near its real one: its shoots are drawn for it. A thicket is many of them grown into one another, two or three metres apart, turned and scaled.

## How it is built

`python build_mountain_pine.py` (numpy, scipy, Pillow; no Blender; about 70 seconds on six cores, seconds with `--bushes-only`). `--check` fails when a published file differs.

- **Shoots** (`kestrel_mountain_pine.py`): a brush about 12 cm thick. Needles leave the wood steeply and bend forward, dark at their foot and light at their end; the last ones close
  over a red-brown bud. Two of the six have a cone. **One shoot to a card**, two cards crossed: several shoots on one card run together into a leaf.
- **Bush**: domes grown into one another; branch ends stand evenly over their common surface, three shoots to each, those at the rim leaning out. A layer of larger ones further in keeps
  the daylight out. Below, bare stems creep outward and turn up.
- **A card's front faces outward.** A renderer turns the normals of a back side round; before this rule half of the bush was dark and its snow grey.
- **Hump**: one soft cover over the domes that runs out on the ground. An end is drawn only where it stands 7 cm or more above the snow.

## Using it in a foliage layer

As the [spruce](../Spruce/README.md#using-it-in-a-foliage-layer): `NormalMapPath` to `MountainPineAtlasNormal.png`, `ThicknessMapPath` to `MountainPineAtlasThickness.png`,
`AlphaCutoff: 0.5`, `BaseColor: [1, 1, 1]`. Green, snow and hump are three meshes, not one with three colour maps as the larch: the snow has a shape. A game that changes them with the
season has to exchange the layer's mesh.

## Not there yet

- **The look is not approved.** No look at it in the game, and its cost there is not measured.
- **It costs more than planned.** The [asset catalogue](../../../../docs/content/asset-catalogue.md) has 2,000 triangles for it and tens of thousands of bushes on a mountain. The middle level
  is near that; the near one, as heavy as a tree, is for the few bushes beside the camera. A distant level is missing.
- Relief and thickness are the green bush's under snow too.
- No photograph of a snowed-in hump was found that is sharp enough to measure against; the hump is reasoned from the bush under it.

## Measured against

Photographs, looked at only, none is in the repository: [a free-standing bush](https://commons.wikimedia.org/wiki/File:Pinus_mugo_kz01.jpg) (Krzysztof Ziarnek, CC BY 4.0) and
["Pinus mugo subsp. mugo at Rax, Austria" of 2 November 2017](https://commons.wikimedia.org/wiki/File:2017-11-02_%28378%29_Pinus_mugo_subsp._mugo_at_Rax,_Austria.jpg) (GT1976, CC BY-SA 4.0).
