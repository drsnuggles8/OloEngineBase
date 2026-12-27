# Stumps and fallen trunks

Dead wood for the forest floor and the edges of cut trails (#2166, #1742). Four scans, one sheet.

| Mesh | What it is | Size | Triangles |
|---|---|---|---:|
| `StumpMossy` | an old stump, rotten and mossy | 1.4 x 1.6 m, 0.4 m high | 1,498 |
| `StumpCut` | a sawn stump on its mound of roots and needles | 1.5 x 1.4 m, 0.4 m high | 1,495 |
| `TrunkForked` | a fallen, forked trunk that rests on one branch, half its bark gone | 6 m | 1,495 |
| `TrunkBare` | a straight trunk without bark | 5.5 m | 1,498 |

`python Tools/ArtPipeline/build_deadwood.py` (numpy, scipy, Pillow, meshoptimizer); `--check` fails when a published file differs. The stumps' scans have forest floor round them; their cut edge goes underground.
The trunks are tipped until both ends touch the ground. The scans of the trunks are 1.5 and 1.8 times their true size here.

In a foliage layer: `NormalMapPath` to `Deadwood_Normal.jpg`, `MinHeight` and `MaxHeight` 1, `FollowsForest` as the forest, slopes up to about 30 degrees.

## Not there yet

- The owner approved the look as the direction on 27 December 2026. **How it is planted in the valley is not approved yet.** Its cost in the game is not measured.
- A layer turns each trunk at random and does not lay it along a slope: on uneven ground an end can stand in the air.
- No log piles and no freshly felled trunk with bark.
