# Terrain at strategy-camera distance

Use a `.terrain.json` recipe as the terrain's `HeightmapPath` for a resident
gameplay field with continuous LOD. A recipe as small as
`{"Terrain":{"Heightmap":"centre.png"}}` works without a horizon.
Leave `StreamingEnabled` off. That switch selects the
older camera-centred tile grid, where gameplay can only query loaded tiles. Its default
seven-by-seven window spans 1,792 m at 256 m per tile and its budget holds only 25 tiles.
A high oblique camera can see much further than that. The moving grid accepts two
signed decimal slots, including zero-padded names such as `tile_%03d_%03d.raw`.
Invalid patterns disable requests and log an error at configuration time.

The [Slice Valley recipe](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json)
and [strategy views](../../OloEditor/KestrelProject/Benchmarks/README.md) exercise
[the mountain milestone](../process/north-star.md) and [#1733](https://github.com/drsnuggles8/OloEngineBase/issues/1733).
The game owns its crop, cameras and material choices. The engine owns sampling, streaming and drawing.

## Gameplay field and edits

Use a square grid with a power of two intervals, from 257 to 4097 posts per side.
For the 10 km valley, keep **1025 × 1025** samples at **9.765625 m** spacing.
This is the actual [#1732 import](real-terrain-import.md), with 1024 intervals and
shared endpoints. The CPU array occupies just over 4 MiB. It already oversamples GLO-30.
A 4096² array would cost 64 MiB without adding source detail. Revisit this choice if
#1855 needs narrower authorable grades or a finer survey becomes available.

The simulation uses the resident field for both height and slope (G-17, EXP-17 and AUD-18).
`PinTerrainFields` pins the recipe field on startup or the first headless step,
and again before the next simulation step after regeneration. A server needs no
GPU. `TerrainGroundSampler::HeightAt` and `SlopeDegreesAt` return empty outside the
field. Within a batch both queries use the same samples and transforms. The horizon
supplies no gameplay, picking or collision surface. `Scene::CpuTerrainHeights` defaults
to the built field. The explicit `Authored` option reads the original source for callers
such as world initialisation that deliberately exclude runtime changes.

Call `Scene::EditTerrainHeights(entity, x, z, width, depth, samples)` on the game thread
with a whole row-major rectangle of normalised replacement heights. The origin is a
sample index and the last row and column are inclusive only when covered by the counts.
The hook rejects an invalid rectangle, non-finite or out-of-range values and a stale
authoring mirror before the first write. Store old samples in the grading transaction
for undo. Success means the CPU edit committed. Physics updates the dirty region
once. Between views the renderer unions the edited rectangles and refreshes the
affected chunk and shadow geometry plus the matching material weights, including
the normal stencil. Interior grades keep all horizon meshes and materials.
The height texture uploads only the edited rectangle (`SubImage`) and
regenerates its mip chain, the min/max quadtree pyramid updates only the nodes
overlapping the edited region, local foliage and central canopy updates touch
only the affected chunks and texels (falling back to a full rebuild only for
large edits or out-of-range chunk bounds), and the virtual texture is invalidated.
Batch brush samples into one rectangle per transaction. Continuous editor sculpting
still uses the GPU brush.

## Horizon

The [D-15 decision](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990)
includes the mountains beyond the playable square. The recipe names the central PNG
in `Terrain.Heightmap` and sibling tile directory in `Crops.Horizon.Directory`.
The importer joins adjacent west and east post grids **before** filtering, preserving
the Catmull-Rom support across 13° E. Project every node of the outer crop onto one
WGS 84 tangent frame. The signed dot product of the ellipsoid displacement and the
frame's up vector lowers the distant elevations by about 70 m at 30 km. Gameplay
heights retain their geoid datum.

`RadiusTiles` ranges from 1 to 4. Each tile covers the same square extent as the
centre. The recipe selects 65, 129, 257 or 513 samples per side. The mesh takes
its vertices from them, most of them on crests ([terrain form](terrain-form.md)).
Slice Valley uses 257 posts per side (39.0625 m spacing)
to retain the ridges in the normal and weight maps, with radius 3 giving a 70 km square with
48 tiles around a missing centre. The PNGs are named `tile_X_Z.png`, east positive
X, south positive Z. Adjacent tiles share one row or column. Decode each grey value
`h` as `(4h − 1) × HeightScale` above the entity origin. This accommodates valleys
below the central base and summits above the local height range.

`TerrainStreamer` queues this bounded set once. Workers decode the PNGs while the
central mesh builds. The first view waits for the remaining reads so the skyline
appears together. This trades startup time for complete coverage on camera cuts.
The game thread matches the inner edges and corners to the latest central samples before
upload, and refreshes the adjacent tiles when their source revision changes.
The full ring stays available across camera cuts. A missing tile produces a load
error. A failed central load remains unavailable until `Regenerate()` or scene
reload, avoiding a file read every headless tick. Package staging follows all
tile references and the licence notice. The
source GeoTIFFs are only needed for regeneration.

## Rendering

Enable tessellation for the GPU quadtree. Recipe nodes split by the projected size of
one quad at the nearest point of the node footprint. All nodes use the same vertical
distance to the field's height range. A shared vertex therefore uses the same
distance on both sides of a seam. The vertex shader collapses odd grid coordinates
onto their parent over the last 30% of each transition. Only an exterior edge
uses the number of source intervals between its endpoints as its tessellation
factor. All interior edges keep a factor of one and seam snapping. This preserves
every rim post without forcing the neighbouring patches to the finest level.
The four adjacent tiles split just their border triangles
to match, so even an edit halfway between coarse posts stays visible. Height filtering
follows projected spacing continuously and uses the exact border posts at the rim.
Each distant tile draws one fixed mesh (`TerrainHorizonMesh`).
Fixed-mesh draws add the snow clipmap offset to their explicit heights so the
shared posts still coincide under snow, in both colour and shadow draws.
The visual clipmap uses uniform density-scaled snowfall and melt. It does not
sample wind or slope. Each enabled update advances the unstamped reference once.
The compute shader restores a stamped deficit by at most
`RestorationRate × elapsed seconds`, bounded by the previous reference, then
applies growth, the depth cap and melt. Local particle deposits are independent.
A reset clears both histories. This is separate from the
[KESTREL snowpack](../../OloEditor/KestrelProject/docs/gameplay/snowpack.md).
Shadow cascades retain independent caster culling including off-camera terrain.
The strategy benchmark uses a 10 px quad target and a 1,800 m directional
shadow range with a cascade split lambda of 0.8.

The adaptive virtual texture addresses only the central material. Its 16 × 16 physical
cache holds at most 256 pages, with at most eight bakes per frame in the fixture.
With auto-material enabled, each horizon tile builds its own 257 × 257 weight maps
from the same elevation and slope rules and shares the central layer arrays.
It cannot repeat the central splatmap or consume its cache pages. Terrain
overlays stay on the playable
[height span](terrain-data-overlay.md).

What the mountain looks like beyond these heights (relief, rock, open sky) is
the [terrain form](terrain-form.md). It moves no height.

Run `ElevationImport.*`, `KestrelSliceTerrain.*`, `TerrainLodMetric.*`,
`TerrainGPUQuadtree.*` and `TerrainSculptCollisionTest.*` for the CPU contracts.
The depth test `TessellatedRimAndFixedFanMeetAtTheSameHeights` measures both
sides of a graded edge and repeats with a half-post shift on the GPU only.
The [benchmark instructions](../../OloEditor/KestrelProject/Benchmarks/README.md)
cover the device checks, zoom sequence and cost measurements.

## Measured envelope

The [RX 5600 XT run](https://github.com/drsnuggles8/OloEngineBase/actions/runs/48978262177)
measured a 3.822 ms median terrain contribution across the ridge's colour, depth
and terrain caster passes at 1080p. The whole-frame increase was 3.911 ms.
Peak tracked terrain backing was 146.3 MiB. The [baseline](https://github.com/drsnuggles8/OloEngineBase/actions/runs/48961916967)
cost 6.210 ms in the same passes at the ridge without the surrounding mountains.
These are paired medians on Linux OpenGL. Check the combined workload again in
#1757 before spending the small remaining margin.

## Forest at strategy distance

Add a `FoliageComponent` to the terrain and a `Forest` object to the recipe's
`Terrain` section. [Slice Valley](../../OloEditor/KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json)
uses a continuous noise mask with painted openings. `Seed` selects the field,
`PatchMetres` sets its scale and each opening gives centre X, centre Z and
radius in local metres. The outer fifth of a brush feathers the density.
`FollowsTerrain` shapes the edges by the ground instead of leaving round
patches: [how the forest meets the open ground](foliage-tree-kinds-and-levels.md#where-the-forest-ends).
`CasterDistance` caps the range of GPU-culled shadow instances from the main
camera. It leaves receiving surfaces and the terrain's own shadow range alone.

Set species in the scene. The layer's altitude limits are metres above the
terrain origin. Slice Valley's datum is 800 m, so the spruce, larch and pine
ceilings of 1080, 1230 and 1300 m put the last trees at 1880, 2030 and 2100 m.
Use one common fade interval for all species. The individual mesh gives way
to its baked atlas. Set `LodSolidFade` on every layer when the game runs without
temporal anti-aliasing, or the fades show as see-through trees
([why](../agent-rules/foliage-lod-transition-coverage.md#5-dither-a-fade-only-where-a-temporal-resolve-averages-it)). Across the final fade, the ground takes on the canopy
colour of surviving trees. Each forest recipe uses the terrain macro texture
slot for premultiplied colour and cover, replacing any authored macro tint.
This happens after the virtual texture resolve.

The tiles around the terrain get such a map too, but no horizon instances
(`ForestLand` in `ForestCanopy.h`):

| Tiles | Map | Texel on a 10 km tile | Painted from |
|---|---|---|---|
| the terrain itself | 4096 | 2.4 m | its trees |
| the eight around it | 2048 | 4.9 m | the trees the same generator places on them |
| the next ring | 512 | 20 m | the mean cover of the same rule |
| farther out | 256 | 39 m | the mean cover of the same rule |

So the forest does not change where the play area ends (#2265). Openings, trails
and clumps go on across the border, and so do the crowns that stand on it. A
painted central splatmap affects the central roots only, so use the recipe mask
for features that cross. The terrain's own map takes 85 MiB with its mips. Those
around it are BC7, packed while the game loads (`TextureCompression::EncodeBC7Quick`):
50 MiB for a radius of 3. A tile's map is painted again when its
own heights, the species, the mask or a clearing that changed reaches that tile
(even when an unchanged clearing, such as an access road, already crosses the
terrain edge). A grade or clearing inside the terrain leaves all surrounding
maps alone.

Call `TerrainData::SetForestClearings` with the full set of committed
`ForestCorridor` segments on the resident field, between frames. Each segment
has two terrain-local XZ endpoints and a full width in metres. The union
includes its rounded ends. A 30 m strip therefore rejects roots out to and
including 15 m on either side. An invalid segment rejects the replacement.
The next primary view publishes the new roots, shadow casters and canopy
together. Submitting an unchanged set is cheap. A changed set replaces the
trees around the changed segments only
([local clearings](foliage-tree-table-and-cull.md)); one that covers too much
ground rebuilds the forest, so batch a drag into one transaction. A failed
upload keeps the previous generation. A different clearing, layer, mask, scale
or height field bypasses the failed projection's retry delay.

Construction owns those segments. After undo, redo, load or terrain
regeneration, it supplies the resulting set again (`ProjectForest` in the
KESTREL module), including an empty set for a complete undo. A renderer cache never enters the save. See the
[forest verification instructions](../../OloEditor/KestrelProject/Benchmarks/README.md#forest).
