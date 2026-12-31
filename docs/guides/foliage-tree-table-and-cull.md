# The tree table and the foliage cull

How the engine stores every plant of a terrain on the GPU and decides what each view draws. Issue #2092. Code:
[FoliageTreeTable.h](../../OloEngine/src/OloEngine/Terrain/Foliage/FoliageTreeTable.h),
[FoliageGPUCuller.h](../../OloEngine/src/OloEngine/Terrain/Foliage/FoliageGPUCuller.h) and
[FoliageTreeTable.glsl](../../OloEditor/assets/shaders/include/FoliageTreeTable.glsl).

## One table for all layers

| Section | Size | Holds |
|---|---|---|
| Header | 64 B | the counts and where each section starts |
| Layer record | 64 B a layer | the ranges its plants' fractions refer to, and the bounds of one plant |
| Chunk record | 64 B a chunk | the chunk's square, height range and largest plant; which plants survived the last rebuild and which moved |
| Plant row | 16 B a plant | place, height, turn, scale, height, tint, wind phase |
| Moved pose | 32 B a moved plant | where a plant stood before the last rebuild, for one frame of motion |

A **chunk** is a square of 8 by 8 generator cells of one layer. A cell holds at most one plant, so a chunk holds at most 64, one
compute work group, and a plant never changes its chunk. At 90 trees a hectare a chunk is 84 m wide and its positions are exact to
1.3 mm; a denser layer has smaller chunks and a finer step.

A **tile** is a square of chunks, the unit that is streamed.

A **plant ref** is `chunk << 6 | slot`. It is the only thing the cull writes and the only thing a draw streams, so no plant is ever copied.

Rules:

- **The simulation reads the registry, not the table.** `FoliageInstanceRegistry` keeps the full-precision position and the id of
  every plant. The table is rounded for drawing.
- **A draw a plant makes (thinning, hand-over offset) comes from `FoliageTreeTable::Hash`**, which reads bits of the row.
  Two shader stages that hash a decoded float position can disagree in the last bit, and a plant then has a hole or a double.
- **Change the layout in both files at once.** `FoliageTreeTableTest` holds the encoder to its error bounds and
  `FoliageTreeTableShaderTest` decodes the same words on the GPU and compares.

## Only near plants are on the GPU

The CPU keeps the whole table. The GPU has the header, every layer and every chunk, and behind them a pool with the rows of the plants
some camera can draw ([FoliageResidentTable.h](../../OloEngine/src/OloEngine/Terrain/Foliage/FoliageResidentTable.h)). A chunk whose plants
are not there is rejected by its record alone, and a ref into it draws nothing.

- **The unit is a tile**, a square of chunks. A layer has at most 32 by 32 tiles, and a tile's plants are consecutive rows.
- **What a camera needs** is every tile within its layer's `ViewDistance`. Shadow views measure from the same main camera, so they need
  nothing of their own. All of it is written before the view is culled: a plant is never late, whatever the camera does.
- **A tile leaves only when its rows are needed**, the longest unused first, and never while a view of the last four frames could
  draw it. So standing still or going back costs nothing. The pool grows in steps of half and never shrinks.
- **A forest up to 262,144 plants (4 MB) is kept whole.**

The forest of the start mountain is drawn to 1,400 m on a 10 km map, so about an eighth of its trees are on the GPU.

## Ground cover has a table of its own

A layer with a `CoverRadius` grows around the camera and changes every few metres, so it is not in the forest's table.
`FoliageRenderer::UpdateGroundCover` builds it a small table of the same layout (`FFoliageTreeTable::AddCover`) and replaces that as a whole.

- **No cull and no registry records.** Its refs lie square after square, and a view draws the runs of squares it sees, directly.
- **A tuft is lit by the ground's normal**, which its chunk holds at the four corners. `GroundNormals` of 0 means none, as for every tree.
- `FoliageRenderer::TableOf` says which table a layer's draws read. A loop over layers that culls or streams must skip `m_Cover`.

## Cutting a trail or grading ground

A construction edit (`FoliageRenderer::SetExclusion`, `TerrainData::SetForestClearings`, or a local `Scene::EditTerrainHeights` via
`FoliageRenderer::QueueHeightEdit`) changes the published forest in the frame it is made, without a rebuild
([FoliageClearingEdit.h](../../OloEngine/src/OloEngine/Terrain/Foliage/FoliageClearingEdit.h)):

1. `CompareClearings` marks where what is built differs, on a map of 256 by 256 squares, plus any queued height-edit rectangle expanded by
   two posts for the normal stencil and splatmap margin.
2. The cells of the chunks under a mark are generated again and compared with the plants that stand there.
3. The registry removes, adds, and updates moved surviving plants in place, and each touched chunk is written again (expanding its vertical
   range and re-encoding surviving rows if a height edit moved a plant past the old Y bounds). A chunk keeps its square and its rows, so
   nothing else moves. Surviving plants whose height changed keep their id; a tree that comes back gets a new id, as after a rebuild.
4. The canopy map is painted again around the marks, in the texture the terrain already has.

The result is the forest a rebuild places, plant for plant. `TryEditClearings` says no, and the whole forest is rebuilt, when anything
else changed too, when the edit touches more than a quarter of the plants, when a clearing that changed reaches past the terrain (an
unchanged clearing crossing the edge, such as an access road, does not force a rebuild), and when a tree comes back where none stood at
the last rebuild (a trail that was already there when the save was loaded).

## One cull a view

Five dispatches, whatever the number of layers:

1. `FoliageChunkCull.comp` tests each chunk's box against the view (`FoliageChunkCullVsm.comp` also against the shadow map's dirty pages).
2. `FoliageChunkList.comp` lists the chunks that passed and sizes the next dispatches. A chunk that failed costs nothing more.
3. `FoliagePlantMark.comp`, one work group a chunk: tests each plant and gives it the levels it draws at.
4. `FoliageStreamScan.comp` turns the counts into places in the stream and into the draws' instance counts.
5. `FoliagePlantScatter.comp` writes the refs.

The stream holds every near mesh, then every middle mesh, then every picture; within a level, layer after layer, and within a layer in
table order. Each draw finds its run through its first instance. A plant inside a hand-over is in two runs.

A stream that is too short drops from its end, so pictures are lost before meshes. The shortfall is counted
(`FoliageCullDropped`) and grows the stream for the next frame; a camera cut is sized before its first frame (#1911).

## What it costs

A plant near a camera costs 16 B, and 4 B in the stream of each view that sees it. Every plant costs its share of a chunk record, 1.3 B in
a full layer. Before #2092 every plant of the map cost 136 B: a 48 B instance row, a 64 B scene record, 4 B in a group list and 20 B of
scratch, and 48 B more in each view.
