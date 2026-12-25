# Tree kinds and mesh levels in a foliage layer

How to make one species of tree look like a forest: several kinds of tree in one layer, chosen by the distance to the
forest's edge, and a middle mesh between the near mesh and the far picture. Issues #2092 and #2093. Fields:
[FoliageLayer.h](../../OloEngine/src/OloEngine/Terrain/Foliage/FoliageLayer.h).

## A species with four kinds

```yaml
- Name: Spruce
  MeshPath: Assets/Models/Conifers/Spruce/SpruceStand.gltf        # the main kind: a forest tree
  MiddleMeshPath: Assets/Models/Conifers/Spruce/SpruceStandMid.gltf
  MiddleMeshFadeStartDistance: 28
  MiddleMeshDistance: 40
  MeshFadeStartDistance: 85
  MeshViewDistance: 120
  ForestEdgeWidth: 25
  Kinds:
    - { Name: Edge, MeshPath: .../SpruceEdge.gltf, MiddleMeshPath: .../SpruceEdgeMid.gltf, Share: 0.04, EdgeShare: 0.70 }
    - { Name: Young, MeshPath: .../SpruceYoung.gltf, MiddleMeshPath: .../SpruceYoungMid.gltf, Share: 0.10, EdgeShare: 0.18, HeightScale: 0.4 }
    - { Name: Dead, MeshPath: .../SpruceSnag.gltf, MiddleMeshPath: .../SpruceSnagMid.gltf, Share: 0.02, EdgeShare: 0.02 }
```

| Field | Meaning |
|---|---|
| `Share` | fraction of the layer's trees inside the forest. The layer's own mesh takes what the kinds leave |
| `EdgeShare` | the same at the edge. Left out, it is `Share` |
| `ForestEdgeWidth` | metres over which `EdgeShare` turns into `Share`. 0 = no edge |
| `HeightScale` | times the layer's `MinHeight`..`MaxHeight`; meshes are one unit tall, so a young tree needs it |

Ground cover (`CoverRadius`) has no kinds. Everything else (density, slope, height limits, wind, leaf material, distances) is the layer's, for all its kinds. A
layer has at most 7 kinds.

## What a kind changes, and what it never does

- **No tree moves.** The generator places the layer once; a hash of the tree's grid cell and its distance to the edge then
  pick its mesh. Adding, removing or re-weighting kinds leaves every position, and so everything that counts trees, as it was.
- **The edge is where the trees stop**, measured from the trees of *every* layer with a `ForestEdgeWidth`: give it to larch and
  pine too, or a spruce beside larches stands at an edge. One missing tree is no edge; an opening of about 20 m is. The border
  of the terrain is no edge, because the forest goes on behind it.
- **What a player builds is not an edge.** A trail or clearing cut into the forest removes trees and changes no other one, so a
  fresh cut shows the bare stems of forest trees, as a real one does.

## Levels

Near mesh, middle mesh, then the card or impostor. Each hand-over is a dither over its band, and the three draws split a
plant's pixels exactly, so a band shows no gap and no double. The near band ends before the far one begins:
`MiddleMeshDistance` is held to `MeshFadeStartDistance`. `LodTransitionSpread` and `LodHysteresis` apply to both bands.
With `LodSolidFade` neither band is a dither: in each a line sweeps the plant, with one level on either side of it.

All meshes of a species follow the convention of `MeshPath` (base at the origin, one unit tall) and should share one texture
atlas: a file several of them name is loaded once per species. The impostor is baked from the near mesh, one atlas per kind, so
`ImpostorAtlasResolution` is paid per kind (1024: 11 MB). A middle mesh that will not load is an error in the log and the near mesh
is drawn in its place, at its full triangle count.

## Far trees

Past the meshes a tree is an impostor: a card with 64 baked pictures of it. What the far field costs is the pixels of those cards, so
three things keep them few and cheap (#2093):

- **The card is cut to the tree.** It is baked as a square around the bounding sphere, of which a conifer fills a third. From 220 m on
  (where the parallax has faded) the vertex stage crops it to the upright cylinder around the mesh, as it looks from the camera: 40 % of the
  square from the side, 34 % from 60 degrees above. Nothing of the tree is lost, because each pixel finds its place in the pictures by itself.
- **A small card takes one picture a pixel.** Below 56 pixels of card height a pixel reads one of the three nearest pictures, as often
  as its weight says, instead of blending all three: two texture reads instead of six.
  Only a temporal resolve averages that choice, so a layer with `LodSolidFade` keeps blending all three.
- **`MinScreenHeight`** ends a layer by size instead of distance: a plant smaller than this many pixels is not drawn, and it dissolves
  over the last 30 % of the way there (with `LodSolidFade` it shrinks away). It follows the field of view and the resolution, which `ViewDistance` does not. 0 is off.

**The canopy layer takes over what the trees leave.** The terrain blends in the painted canopy by distance. Those distances are fitted
to the share of the ground the drawn trees still cover: the density LOD with its growth, the fade at the end of the layer (by size under
`LodSolidFade`), and `MinScreenHeight`. Layers outside the forest (`FollowsForest` off) and ground cover (`CoverRadius`) have no part in it.
So tune the trees alone. An earlier `DensityLodStartDistance` or a lower `DensityLodMinFraction` brings the canopy in earlier by itself; the
two add up to within 9 % at every distance (`Forest.TheCanopyTakesOverWhatTheTreesLeave`).

For conifers at 150 trees a hectare, drawing about two thirds of the impostors that the values of #2076 draw:

```yaml
  DensityLodStartDistance: 300
  DensityLodEndDistance: 1000
  DensityLodMinFraction: 0.30
  DensityLodMaxScale: 1.35
  FadeStartDistance: 800
  ViewDistance: 1300
  MinScreenHeight: 6
```

Keep `MinScreenHeight` at a few pixels. At 14 (1080 lines) the canopy stands in for trees whose shape still shows: six of seven trees go,
the slope reads flat and is up to 7 % darker (`ForestEvidence.TheFarLevelsLookLikeTheFullOnes` holds 6 pixels to 4 %).

**The canopy's colour is the plant's.** It is the mean of the mesh's albedo weighed by the surface each texel is on, so the bark in a shared
atlas counts for the one stem it covers and not for its half of the texture.

The ground between far trees is darkened by the terrain (`oloTerrainApplyStandShade`), because trees cast shadows up to the recipe's
`CasterDistance` only.

`OLO_FOLIAGE_NO_FAR_LEVELS=1` (or `olo_debug_levers_set`) draws far trees as before #2093, for a comparison in one session.

## Where the forest ends

Set `"FollowsTerrain": true` in the recipe's `Forest` object. Without it the forest is round patches with round openings, which read as
spots from the strategy camera. With it:

- **Edges run down the slope.** The patches are averaged along the fall line, so a slope has its trees and its gaps in strips from top to
  bottom, like avalanche tracks. Flat ground keeps patches of any direction.
- **Ribs carry more trees than gullies**, measured across the fall line over 70 m to each side.
- **The tree line breaks into groups.** Where a species' altitude, slope or moisture band runs out, the forest shrinks to its densest
  spots instead of losing every second tree everywhere. As many trees stand as before.
- **Openings get an uneven outline**, only ever larger than the painted circle, so a building site stays clear.

Switching it moves trees, on a map that is already built too. The number stays: within 3 % on Slice Valley. The mask reads the heights of the recipe
and not the edited ones (`TerrainData::GetForestGround`), so grading a piste does not move the trees beside it. The horizon's tiles use the
same mask with their own heights.

**A forest reads as closed from about 500 trees a hectare.** At 150 with crowns 8 m wide about half of the ground is covered, and snow shows
between all of them; at 500 it is nine tenths. An Alpine spruce forest has 400 to 800 trees a hectare. Raise `Density` when the budget allows it; the shade above
narrows the gap and does not close it.

## In the code

`FoliageKinds::Expand` turns the authored layers into the renderer's list: the authored layers in their order, then one layer per kind
(`KindOf` names its parent). So a kind has its own meshes, impostor, streaming state and canopy colour without any of those systems
knowing about kinds. A layer index below the authored count is the authored layer everywhere. How the plants of all layers
are stored and culled: [foliage-tree-table-and-cull.md](foliage-tree-table-and-cull.md).
