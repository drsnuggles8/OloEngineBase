# Ground cover

What stands on the ground within 80 m of the camera (#2166): grass, bents, bilberry and a few flowers. All of it is our
own work, built by `python Tools/ArtPipeline/build_ground_cover.py`.

| Mesh | What it is | Triangles | Stands on |
|---|---|---:|---|
| `Grass` | a tuft of 30 blades | 150 | meadow, to 26 m |
| `GrassFar` | fewer, broader blades | 66 | meadow, to 80 m |
| `DryGrass` | straw stalks with seed heads over a green foot | 170 | dry meadow, to 80 m |
| `Heath` | a cushion of small leaves | 408 | heath, to 45 m |
| `Flowers` | five heads, white and yellow | 117 | meadow, to 30 m |

A plant is one unit tall with its foot at the origin; the foliage layer's height gives its size. The normals lean
towards the sky, so a meadow is lit like the ground under it. Density and distances are in the scene's foliage layers
(`CoverRadius`, see [procedural-terrain.md](../../../../../docs/guides/procedural-terrain.md)).
