# Rock faces

Scanned rock that covers all steep ground of the valley (#2166). The owner chose it on 2026-12-23 over single modelled
crags in a painted slope, which looked like rocks laid on a flat picture.

| Mesh | What it is | Width x along the slope | Triangles |
|---|---|---|---:|
| `RockBlocks` | a cliff of jointed blocks, the main surface | 20 x 11 m | 9,000 |
| `RockBlocksMirror` | the same, mirrored, on the same sheets | 20 x 11 m | 9,000 |
| `RockBoulder` | a loose stone | 2.5 m | 1,000 |
| `RockStone` | a second one, longer | 2.4 x 3 m | 899 |

Plant the blocks **densely, so that they overlap**, near their true size, with `FaceDownhill`. All four want
`FollowsForest: false`: rock is not part of the stand, and snow then settles on its ledges. The blocks lean as a
48 degree slope does. The origin is on the ground in the middle of the surface, and the cut edge dives into the
ground, so no edge shows.

The side at that edge is not stretched over the drop, which would hang there like a curtain. It repeats the surface next
to it, folded over at its true size, texture and blocks. The ground below is the scree layer in large stones: a painted
cliff between real blocks shows as a flat picture, and its cracks run out over the grass.

Pieces cut out of a scan look like curtains, and scans of different cliffs side by side look like a collection:
hence one cliff, whole, and its mirror image.

Rebuild: `python Tools/ArtPipeline/build_rocks.py` (numpy, scipy, Pillow, meshoptimizer). Licences: [NOTICE](NOTICE.txt).
