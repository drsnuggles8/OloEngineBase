# Boulders and scree

What lies between bare rock and meadow (#2166): five boulders that really differ, three smaller stones, and rubble on a slope. Two scans of mossy stones, one sheet for all.

| Mesh | What it is | Size as built | Triangles |
|---|---|---|---:|
| `BoulderPeak` | a leaning point with a ridge behind it | 2.1 x 2.0 m | 1,500 |
| `BoulderLong` | a long slab, moss on its upper side | 1.8 x 3.0 m | 1,500 |
| `BoulderStep` | broad and stepped, moss above | 2.1 x 2.8 m | 1,500 |
| `BoulderBlock` | a sharp block that broke off not long ago, no moss | 2.1 x 1.1 m | 1,500 |
| `BoulderLichen` | white with lichen | 1.9 x 1.5 m | 1,500 |
| `StoneFlat`, `StoneWedge`, `StoneRound` | to lie round the large ones | 1.2 to 1.7 m; plant them at 0.25 to 0.75 of that | 600 |
| `ScreeFan` | about 200 stones from 15 cm to 1 m, broad, the largest at the foot, single ones at the edge | 8 x 6 m | 8,572 |
| `ScreeTongue` | the same, narrow and long | 4 x 9 m | 7,136 |

Scales from 0.3 to 1.8 give boulders of half a metre to four metres. At the largest the sheet still has about 190 pixels for each metre.

## How they are built

`python Tools/ArtPipeline/build_boulders.py` (numpy, scipy, Pillow, meshoptimizer). `--check` fails when a published file differs; `--all --stage DIR` writes all thirteen stones of the scans, to choose from.

- The rock is brought to the grey of the [rock faces](../Faces/README.md), its moss to a dull green, its lichen stays pale.
- A fifth to a third of each boulder is underground, so that it lies **in** the meadow.
- The scree leans as a slope of 34 degrees does, the angle at which rubble comes to rest, and falls towards +Z. It has no ground of its own: grass or gravel shows between the stones.
  Its stones are the scans welded and cut down to 39 or 112 facets; each facet takes its picture from one piece of the sheet, or it would tear at the seams. None is tipped by more than
  40 degrees, because the scans are open underneath.

## Using them in a foliage layer

As the rock faces: `FollowsForest: false`, `NormalMapPath` to `Boulders_Normal.jpg`, `MinHeight` and `MaxHeight` 1, the size through `MinScale` and `MaxScale`. Scree needs `FaceDownhill: true`, slopes from about 27 to 42 degrees and
`SplatmapChannel: 2`, the ground of gravel: without that it covers half of all meadows. Seen in the start valley: boulders at 0.0008 to the square metre each, small stones at 0.005, scree at 0.02.

**At the foot of a rock face.** The scree's origin is in the middle of the patch, because a layer needs it there. To put its upper end at a foot line (`Rock/Bands`), move `ScreeFan` by about
+2.5 m in z and -1.7 m in y, `ScreeTongue` by +3.6 and -2.5. That is calculated for ground that falls at 34 degrees towards +Z, and not tried; on flatter ground tip the patch with it.

## Not there yet

- The owner approved the look as the direction on 27 December 2026. **How it is planted in the valley is not approved yet.** Its cost in the game is not measured.
- Moss is where the scan had it, mostly on top. A layer turns each stone at random, so it cannot always be on the shaded side.
- The asset catalogue has 1,500 triangles for each of these; the scree has several times that, because it is 200 stones.
