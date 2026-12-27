# Ground cover

What stands on the ground within 80 m of the camera (#2166): grass, bents, bilberry and a few flowers. All of it is our
own work, built by `python Tools/ArtPipeline/build_ground_cover.py`, alpenrose,
bilberry, tussock grass and green alder by `build_low_shrubs.py`.

| Mesh | What it is | Triangles | Stands on |
|---|---|---:|---|
| `Grass` | a tuft of 30 blades | 150 | meadow, to 26 m |
| `GrassFar` | fewer, broader blades | 66 | meadow, to 80 m |
| `DryGrass` | straw stalks with seed heads over a green foot | 170 | dry meadow, to 80 m |
| `Heath` | a cushion of small leaves | 408 | heath, to 45 m |
| `Flowers` | five heads, white and yellow | 117 | meadow, to 30 m |
| `Alpenrose`, `AlpenroseFlower`, `AlpenroseAutumn` | a wide, uneven bush of about 1,700 shoots, 4.2 times as wide as high | 1,051 | not placed yet |
| `Alpenrose…Far` | the same bush with fewer, larger cards | 311 | not placed yet |
| `Bilberry`, `BilberryAutumn` | a low patch of thin upright stems with small oval leaves | 445 | not placed yet |
| `Bilberry…Far` | the same with fewer, larger cards | 154 | not placed yet |
| `Tussock`, `TussockDry` | a clump of mat-grass, green at heart or all straw, leaning one way | 400 | not placed yet |
| `Tussock…Far` | the same with fewer sheaves | 116 | not placed yet |
| `GreenAlder`, `GreenAlderAutumn`, `GreenAlderBare` | a bush of 21 stems that leave the root almost level and bend upwards | 1,092 | not placed yet |
| `GreenAlder…Far` | the same with 11 stems | 286 | not placed yet |

**Colour of the new plants:** painted for the light of the start scene at 11:00, so their layers take `BaseColor: [1, 1, 1]`, unlike
the trees. The alpenrose's greens were measured in a game picture against three photographs, the others judged by eye in the game. Blender shows them too dark.

**Green alder:** 1.5 to 3 m high, in dense thickets in gullies and on wet, shady slopes, where avalanches run. Snow presses its stems
down, and they rise again. `GreenAlder` from June, `…Autumn` in October (its leaves turn brownish, never bright), `…Bare` from November to
May. Drawn after [this photograph](https://commons.wikimedia.org/wiki/File:Alnus_viridis_in_Ukrainian_Carpathian_Mountains_path.JPG),
which is not used in it. Alpha cutoff 0.5.

**Layers that looked like a real autumn slope** (start valley, 11:00, slopes of about 25 degrees, OpenGL and Vulkan). `ClumpStrength: 1` and a
high `ClumpFalloff` make closed carpets with bare ground between them; both take most plants away, so the density is high.

| Layer | Density | ClumpScale | ClumpFalloff | SlopeSinkFactor | Height |
|---|---:|---:|---:|---:|---|
| `BilberryAutumn` | 60 | 17 | 5 | 0.35 | 0.2 to 0.34 |
| `AlpenroseAutumn` | 26 | 14 | 5 | 0.5 | 0.35 to 0.6 |
| `TussockDry` | 4, `ClumpStrength` 0.8 | 6 | 1.6 | 0.05 | 0.28 to 0.46 |
| `GreenAlderAutumn` | 0.5 | 42 | 9 | 0.35 | 1.6 to 2.8 |

All with `MiddleMeshPath` set to the `...Far` mesh, `MiddleMeshDistance: 22`, `CoverRadius: 100`. Their cost has not been measured. A lower sink leaves
dark gaps under the downhill edge of the bushes, a higher one buries the tussocks. The meadow under them needs an autumn colour as well: the
picture used `BaseColor` [0.78, 0.68, 0.36] for Meadow, [0.90, 0.76, 0.46] for DryMeadow and [0.62, 0.50, 0.32] for Heath.
Green alder: `TransmissionStrength: 0.06` and `TransmissionColor: [0.20, 0.22, 0.05]`. With the grass layer's values a bush against the sun was a flat
olive patch; with these no picture showed one, though none looked straight into the sun.

**Tussock grass:** 0.3 to 0.46 m high; `TussockDry` from September until the snow has gone. Drawn after
[this photograph](https://commons.wikimedia.org/wiki/File:Nardus_stricta_kz1.jpg), which is not used in it. Alpha cutoff 0.5.

**Bilberry:** 0.2 to 0.35 m high. It colours the slopes red from mid-September to the first snow, and drops its leaves then.
Meant to replace `Heath`. Drawn after [this photograph](https://commons.wikimedia.org/wiki/File:Vaccinium_myrtillus_in_autumn_colors_on_Pieni_Pyh%C3%A4tunturi,_Salla,_Lapland,_Finland,_2021_September.jpg),
which is not used in it. Alpha cutoff 0.5.

**Alpenrose:** 0.35 to 0.6 m high; at 0.45 m a shoot measures 7 cm, as in nature. The three seasons share their shape and
differ in the picture. It keeps its leaves in winter and only turns rust-brown in autumn; the red slopes of autumn come
from bilberry. Flowers in June and July. Alpha cutoff 0.5. Drawn after photographs, none of which is used in it:
[whole bush](https://commons.wikimedia.org/wiki/File:Rhododendron_ferrugineum_Habitus_besser.jpg),
[leaves](https://commons.wikimedia.org/wiki/File:Rhododendron_ferrugineum_Viote_02.jpg),
[flowers](https://commons.wikimedia.org/wiki/File:Rhododendron_ferrugineum_Bl%C3%BCten_fern.jpg).

A plant is one unit tall with its foot at the origin; the foliage layer's height gives its size. The normals lean
towards the sky, so a meadow is lit like the ground under it. Density and distances are in the scene's foliage layers
(`CoverRadius`, see [procedural-terrain.md](../../../../../docs/guides/procedural-terrain.md)).
