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

Everything else (density, slope, height limits, wind, leaf material, distances) is the layer's, for all its kinds. A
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

All meshes of a species follow the convention of `MeshPath` (base at the origin, one unit tall) and should share one texture
atlas: a file several of them name is loaded once per species. The impostor is baked from the near mesh, one atlas per kind, so
`ImpostorAtlasResolution` is paid per kind (1024: 11 MB). A middle mesh that will not load is an error in the log and the near mesh
is drawn in its place, at its full triangle count.

## In the code

`FoliageKinds::Expand` turns the authored layers into the renderer's list: the authored layers in their order, then one layer per kind
(`KindOf` names its parent). So a kind has its own meshes, impostor, streaming state and canopy colour without any of those systems
knowing about kinds. A layer index below the authored count is the authored layer everywhere. How the plants of all layers
are stored and culled: [foliage-tree-table-and-cull.md](foliage-tree-table-and-cull.md).
