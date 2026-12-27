# Mountain pine

The bush of the tree line, *Pinus mugo*: broad, many-stemmed, every end turned up like a candle ([environment quality standard](../../../../docs/content/environment-quality-standard.md),
#2166). The bushes are at unit height (y from 0 to 1, a little below for slopes), as a foliage layer expects, and share one set of cards.

| Mesh | What it is | Real height | Triangles | Middle level (`...Mid`) |
|---|---|---|---:|---:|
| `MountainPine` | free-standing, higher than a guest, several domes grown together | 2.3 m, about 4.5 m across | 10,960 | 2,308 |
| `MountainPineHump` | the same buried: a hump of snow, whole ends looking out near its top | 2.6 m | 2,858 | 438 |
| `MountainPineLow` | low and broad, for covering slopes | 1.2 m, about 5 m across | 10,960 | 2,308 |
| `MountainPineLowHump` | the same buried | 1.5 m | 3,190 | 464 |

**There is no bush "after a snowfall".** Trees hold no snow of their own ([standard](../../../../docs/content/environment-quality-standard.md)): the engine lays the simulated snow on
every needle that points up. A bush with painted snow would be snowed on twice. The hump is the one exception, because the engine cannot bury a bush: draw it only where the simulated
snow is deeper than about two thirds of the bush, and the plain one everywhere else. **Nothing in the engine makes that change yet.**

Give each a layer height near its real one: its shoots are drawn for it. A thicket is many of them grown into one another, two or three metres apart, turned and scaled.

## How it is built

`python build_mountain_pine.py` (numpy, scipy, Pillow; no Blender; about 50 seconds on six cores, seconds with `--bushes-only`). `--check` fails when a published file differs.

- **Shoots** (`kestrel_mountain_pine.py`): a brush about 12 cm thick. Needles leave the wood steeply and bend forward, dark at their foot and light at their end; the last ones close
  over a red-brown bud. Two of the six have a cone. **One shoot to a card**, two cards crossed: several shoots on one card run together into a leaf.
- **Bush**: domes grown into one another; branch ends stand evenly over their common surface, three shoots to each, those at the rim leaning out. A layer of larger ones further in keeps
  the daylight out. Below, bare stems creep outward and turn up.
- **Hump**: one soft cover over the domes that runs out on the ground. An end is drawn only where it stands well above the snow, most of them near the top.

## Using it in a foliage layer

As the [spruce](../Spruce/README.md#using-it-in-a-foliage-layer): `NormalMapPath` to `MountainPineAtlasNormal.png`, `ThicknessMapPath` to `MountainPineAtlasThickness.png`,
`AlphaCutoff: 0.5`. Seen in the start valley at 11:00 (Deferred, OpenGL, 27 December 2026), `BaseColor: [0.55, 0.68, 0.45]` with `TransmissionStrength: 0.05` gives its dark green; untinted it is a pale grey-green.

`ImpostorAtlasResolution: 1024` and `MiddleMeshPath` as for the [larch](../Larch/README.md#using-it-in-a-foliage-layer).

## Not there yet

- The owner approved the look as the direction on 27 December 2026. **How it is planted in the valley is not approved yet.** Its cost in the game is not measured.
- **It costs more than planned.** The [asset catalogue](../../../../docs/content/asset-catalogue.md) has 2,000 triangles for it and tens of thousands of bushes on a mountain. The middle level
  is near that; the near one, as heavy as a tree, is for the few bushes beside the camera. A distant level is missing.
- No photograph of a snowed-in hump was found that is sharp enough to measure against; the hump is reasoned from the bush under it.

## Measured against

Photographs, looked at only, none is in the repository: [a free-standing bush](https://commons.wikimedia.org/wiki/File:Pinus_mugo_kz01.jpg) (Krzysztof Ziarnek, CC BY 4.0) and
["Pinus mugo subsp. mugo at Rax, Austria" of 2 November 2017](https://commons.wikimedia.org/wiki/File:2017-11-02_%28378%29_Pinus_mugo_subsp._mugo_at_Rax,_Austria.jpg) (GT1976, CC BY-SA 4.0).
