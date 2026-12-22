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

A **plant ref** is `chunk << 6 | slot`. It is the only thing the cull writes and the only thing a draw streams, so no plant is ever copied.

Rules:

- **The simulation reads the registry, not the table.** `FoliageInstanceRegistry` keeps the full-precision position and the id of
  every plant. The table is rounded for drawing.
- **A draw a plant makes (thinning, hand-over offset) comes from `FoliageTreeTable::Hash`**, which reads bits of the row.
  Two shader stages that hash a decoded float position can disagree in the last bit, and a plant then has a hole or a double.
- **Change the layout in both files at once.** `FoliageTreeTableTest` holds the encoder to its error bounds and
  `FoliageTreeTableShaderTest` decodes the same words on the GPU and compares.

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

A plant costs 16 B, about 1.3 B of chunk record in a full layer, and 4 B in the stream of each view that sees it. Before #2092 it
cost 136 B: a 48 B instance row, a 64 B scene record, 4 B in a group list and 20 B of scratch, and 48 B more in each view.
