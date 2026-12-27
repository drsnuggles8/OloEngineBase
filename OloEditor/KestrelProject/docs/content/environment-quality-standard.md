# Environment quality standard: trees, rock and ground

Status: first version, 2026-12-22 (#2166, first round). **Not approved yet**: the owner judges it together with the first
stand of spruce and the first rock face. Nothing else is produced before that. It serves
[U-01](../experience/art-direction.md#u-01) (photoreal, romantic Alpine realism) and
[U-17](../experience/art-direction.md#u-17) (the expected preset looks amazing). It is the companion of the asset
quality standard for buildings and machines (`asset-quality-standard.md`, #2147). How things are made and checked:
[art pipeline](../../../../docs/guides/kestrel-art-pipeline.md).

## What was wrong

From the first in-game pictures of the reference assets (2026-12-22), against the photographs below:

| Seen | Cause | Kind |
|---|---|---|
| Fat trunks | the stem was 14 % of the height across at the ground: 3.4 m on a 24 m tree. A real one is about 0.45 m | proportion |
| Smooth cones and bulbs inside the crown | a solid body at 58 % of the crown radius filled every tree | mesh |
| Branches like flat leaves, in tidy tiers | 6 to 8 wide cards in each of 8 tiers. A spruce has 150 to 250 branches, each with many hanging side sprays and gaps between them | mesh |
| Painted look | the needles were a drawn gradient with a leaf outline. No twig or needle was in the picture | texture |
| Blue-green, all the same | average (63, 84, 72) in the game, (78, 82, 51) in the photograph. Green hardly exceeds red in a real spruce, and blue is lowest | colour |
| Every tree the same age, ending on a line | one mesh per species, one density up to a height limit | composition |
| Rock, ground and far slopes in one flat colour | the terrain layers had a colour and no maps, at 256 pixels per layer | texture |
| No cliffs, boulders or scree | there were none | composition |

## The photographs

Trees and rock are measured against these, in the Kitzbühel Alps and the Pongau, close to the slice's valley. Authors and
licences: [NOTICE](reference/environment/NOTICE.md).

| Shows | Sets the bar for |
|---|---|
| [spruce group, Spertal](reference/environment/spruce-group-spertal.jpg) | a stand from 30 m: stems, hanging sprays, light between the trees |
| [open-grown spruce](reference/environment/open-grown-spruce-pre-carrel.jpg) | the outline of a tree with room: branches to the ground, a ragged edge |
| [spruce stem](reference/environment/spruce-stem-zell.jpg) | bark at arm's length |
| [rock face, St. Johann im Pongau](reference/environment/rock-face-st-johann-im-pongau.jpg) ([front](reference/environment/rock-face-st-johann-im-pongau-front.jpg)) | a face from eye height: joints, overhangs, stains, grass at the foot |
| [slope below the Schmittenhöhe](reference/environment/spruce-slope-schmittenhoehe.jpg) | forest at 100 m to 3 km: groups, clearings, a tree line that thins out |

Linked only, because their licence is not on KESTREL's allowlist:
[broken rock of the greywacke zone](https://commons.wikimedia.org/wiki/File:Hangaufschluss,_Grauwackenzone.jpg) (the local
stone and its scree), [the Schmittenhöhe in winter](https://commons.wikimedia.org/wiki/File:Schmitten.jpg) (5 km: dark forest
cut by white runs), [spruce in fog](https://commons.wikimedia.org/wiki/File:Descending_Fog_(148155103).jpeg) (outlines only).

## What must be true at each distance

Each line is yes or no; one "no" sends the asset back.

**Eye height, up to about 10 m**

1. Single twigs and needles can be seen, and sky or stem shows between them. No card shows its edge.
2. Side sprays hang from the branch. The branch is wood, thinner to the tip.
3. The stem has a forester's proportions: height over breast-height diameter between 45 and 90, a small root flare.
4. Bark, rock and soil come from scans at 150 pixels per metre or better, and nothing is stretched.
5. Rock breaks along joints that share one direction. Its big forms are blocks, never lumps or noise.
6. An object meets the ground: roots spread, rock goes on below it, fallen blocks lie at the foot of a face.

**25 m**

7. The outline is ragged and no two neighbours share it. Stems show through in places.
8. A stand has at least three kinds of tree: forest trees with a bare stem, edge trees with branches low down, regrowth. Now and
   then a dead one.
9. The sunlit side is warm olive, the shaded side dark. Green exceeds red by no more than about 15 %.

**500 m**

10. The change from mesh to picture cannot be found in a still: same height, width, colour and gaps.
11. The forest has groups, clearings and an uneven edge. Cliffs and scree stand out from meadow by tone.
12. No repeat of a ground texture can be seen from above.

**5 km**

13. The forest is a dark, slightly rough cover, close to the colour of the trees in it. Runs and clearings cut it sharply.
14. The tree line dissolves over 100 to 200 m of height into single trees.
15. Rock shows its layers and gullies in low sun.

## The first round

| Item | Triangles near / middle | Measured against |
|---|---:|---|
| [Spruce](../../Assets/Models/Conifers/Spruce/README.md): forest tree | 10,368 / 3,178 | Spertal group |
| edge tree | 12,662 / 3,634 | open-grown spruce |
| young tree | 3,296 / 1,382 | the edges of the Schmittenhöhe slope |
| dead tree | 544 / 114 | — |
| [Larch](../../Assets/Models/Conifers/Larch/README.md): free-standing, two | 12,338 / 4,074; 9,046 / 3,126 | a larch at Guarda in winter |
| from a stand, two | 8,334 / 2,768; 8,078 / 2,574 | a stand in autumn |
| young, two | 9,116 / 3,042; 5,654 / 1,888 | young larches in autumn and summer |
| [Mountain pine](../../Assets/Models/Conifers/MountainPine/README.md): free-standing; low | 10,960 / 2,308; 10,960 / 2,308 | a bush in summer, a thicket at the Rax |
| a hump of snow | 2,858 / 438; 3,190 / 464 | — |
| [Stone pine](../../Assets/Models/Conifers/StonePine/README.md): in its prime; very old; young | 10,268 / 2,952; 8,720 / 2,656; 4,548 / 1,112 | three trees at the tree line |
| [Crag](../../Assets/Models/Rock/Crag/README.md): wall, 28 m wide | 13,999 | St. Johann face |
| buttress, outcrop, fallen blocks | 6,999; 2,999; 2,599 | same |
| [Rock faces](../../Assets/Models/Rock/Faces/README.md): blocks and mirror, 20 m wide | 9,000 | the owner, on 2026-12-23 |
| boulder, stone | 1,000; 899 | same |
| [Boulders](../../Assets/Models/Rock/Boulders/README.md): five; three smaller stones | 1,500; 600 each | approved as the direction |
| scree: fan; tongue | 8,152; 6,702 | approved as the direction |
| [Dead wood](../../Assets/Models/Deadwood/README.md): two stumps, two trunks | 1,498 each | approved as the direction |

The rock faces cover all steep ground of the start valley. The crag stands in no scene.

Ground layers without snow: meadow, forest litter, scree, cliff, 1024 pixels each (`Assets/Terrain/Ground`). The cliff
layer and the crags are two scans of the same kind of rock, brought to one colour. Lay a scan at the size it was taken:
a 20 m face squeezed into 8 m reads as fur. Meadow and litter are matte
(roughness 0.94 and up): anything glossier mirrors the sky at a low angle and turns the ground grey-blue.

Within 80 m of the camera, [ground cover](../../Assets/Models/GroundCover/README.md) stands on meadow and heath: a texture alone
reads as a flat, grainy sheet from eye height.

## Budgets

The kinds `Tree`, `Rock`, `RockFace`, `LooseGround` and `GroundCover` in [ArtPipeline.yaml](../../Tools/ArtPipeline/ArtPipeline.yaml):

| Kind | Triangles | Largest map | Maps | Note |
|---|---:|---:|---:|---|
| Tree | 13,000 near, about 3,500 middle | 2048 | 12 MiB | all trees of a species share one atlas. The game asks for one more map of that size (light through needles, snow) |
| Rock | 15,000 | 4096 | 48 MiB | all crags together, not each |
| RockFace | 9,000 | 2048 | 12 MiB | scanned pieces, thousands in view; the two block pieces share their maps |
| LooseGround | 9,000 | 4096 | 24 MiB | boulders, rubble, dead wood; each folder's pieces share one sheet |
| GroundCover | 450 | 256 | 1 MiB | per tuft; density and `CoverRadius` set what a view draws |

The [frame budget](../../../../docs/analysis/kestrel-performance-budget.md) for the forest (1.0 ms, shadows included) does not
change. The cost of the new trees on the target class is **owed**: the numbers above are upper limits for the look, and the
game draws whichever level fits the budget.

## What the engine must deliver

The forest shows these trees fully only when the foliage renderer can do the following. This page names it; the issues own it.

| Need | Why | Issue |
|---|---|---|
| A second mesh level per species | today the near mesh is drawn up to 120 m, then a picture. The middle meshes exist and match | #2093 |
| Several meshes in one layer, chosen per tree | today every kind of tree is a layer of its own, so ages cannot follow the edge of the forest | #2092 |
| Tree kind from the distance to the forest edge | edge trees belong at the edge, forest trees inside | #2092 |
| Canopy colour weighted by drawn surface | today it is the average of the whole texture, and the bark in the atlas counts too | #2093 |
| Sway by part: stem, branch, spray | the cards are short now, so whole-tree sway looks stiff up close. The renderer does it (`WindBranchWeight`, `WindLeafWeight`); the spruce layers leave both at 0 until somebody has looked at them moving | #2094 |

**Snow** (#2165): needle normals follow the branch, up on top and sideways at the edge, so snow lies where the normal points up. The
green channel of the thickness map marks the twigs that hold snow. Ground layers and trees hold no snow of their own.

## Making the next species

1. Find photographs of the tree near the valley: a stand, a free-standing tree, bark.
2. Write its needles as a `NeedleStyle` and its form as a `TreeShape` (`kestrel_needles.py`, `kestrel_conifer.py`), in
   forester's numbers. A larch's tufts and its four seasons are in
   `kestrel_larch.py`; stone pine needs tufts too, longer and in fives.
3. Compare with `preview_nature.py` beside the photograph until lines 1 to 9 hold, near and middle level side by side.
4. Validate, then capture in the game at the four distances on both backends.

**Buying instead**: not needed for spruce, in our view. If the owner prefers bought trees, these were found on 2026-12-22, and
nothing was bought: a [Norway spruce pack](https://payhip.com/b/xr45e) at USD 999.99, and
[single trees](https://www.cgtrader.com/3d-models/plant/leaf/norway-spruce-picea-abies-5m) from about USD 20. Their licence terms
were not checked.
