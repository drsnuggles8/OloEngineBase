#include "OloEnginePCH.h"
#include "FoliageClearingEdit.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <unordered_map>

namespace OloEngine
{
    namespace
    {
        using FoliageTreeTable::kChunkCells;

        // A plant's cell within its chunk, in the order the generator walks them.
        [[nodiscard]] u32 CellInChunk(u32 cellX, u32 cellZ)
        {
            return cellZ % kChunkCells * kChunkCells + cellX % kChunkCells;
        }

        [[nodiscard]] u64 KeyOf(u32 layer, u32 chunkCell)
        {
            return static_cast<u64>(layer) << 32u | chunkCell;
        }
    } // namespace

    std::optional<FFoliageClearingEdit> FFoliageClearingEdit::Prepare(const FInput& input)
    {
        OLO_PROFILE_FUNCTION();
        FFoliageClearingEdit edit(input.Extent);
        edit.m_Change = FoliagePlacement::CompareClearings(input.Before, input.After, input.Extent);
        if (input.ExtraChangedRegion)
            edit.m_Change.Mark({ input.ExtraChangedRegion->x, input.ExtraChangedRegion->y },
                               { input.ExtraChangedRegion->z, input.ExtraChangedRegion->w });
        edit.m_Trees.SetNum(input.Layers.Num());
        edit.m_Growth.Init(0, input.Layers.Num());
        if (edit.m_Change.IsEmpty())
            return edit;
        const auto& table = input.Table;
        if (table.GetHeader().LayerCount != static_cast<u32>(input.Layers.Num()))
            return std::nullopt;

        // The plants of every chunk square near the change, as the generator places them now.
        struct FSquare
        {
            u64 After = 0;
            std::array<u32, FoliageTreeTable::kChunkPlants> Plant{}; // by cell, into m_Trees of the layer
        };
        std::unordered_map<u64, FSquare> squares;
        TArray<FoliagePlacement::Placement> placed;
        const u32 most = table.GetHeader().PlantCount / kMostOfPlants;
        const bool anyEdgeConsumer = [&]()
        {
            for (i32 idx = 0; idx < input.Layers.Num(); ++idx)
            {
                const FoliageLayer& l = input.Layers[idx];
                if (l.KindOf < 0 && l.Enabled && l.FollowsForest && l.ForestEdgeWidth > 0.0f &&
                    FoliageKinds::FirstKind(input.Layers, idx) >= 0)
                    return true;
            }
            return false;
        }();
        const i32 pad = std::max(input.TreesAround, 0);
        const TArray<glm::ivec4> changeRects = edit.m_Change.Rectangles(pad);
        const glm::vec2 squareSize = edit.m_Change.GetSquare();
        glm::vec2 changeLow(std::numeric_limits<f32>::max());
        glm::vec2 changeHigh(std::numeric_limits<f32>::lowest());
        for (const glm::ivec4& rect : changeRects)
        {
            changeLow = glm::min(changeLow, glm::vec2(static_cast<f32>(rect.x), static_cast<f32>(rect.y)) * squareSize);
            changeHigh = glm::max(changeHigh, glm::vec2(static_cast<f32>(rect.z), static_cast<f32>(rect.w)) * squareSize);
        }
        u32 generated = 0;
        for (i32 parent = 0; parent < input.Layers.Num(); ++parent)
        {
            const FoliageLayer& layer = input.Layers[parent];
            if (layer.KindOf >= 0 || !layer.Enabled || !(layer.Density > 0.0f) || layer.CoverRadius > 0.0f)
                continue;
            const f32 spacing = FoliagePlacement::SpacingForDensity(layer.Density);
            const f32 size = spacing * static_cast<f32>(kChunkCells);
            const glm::uvec2 across(glm::ceil(input.Extent / size));
            if (changeRects.IsEmpty())
                continue;
            const i32 xFloor = static_cast<i32>(std::floor(changeLow.x / size));
            const i32 zFloor = static_cast<i32>(std::floor(changeLow.y / size));
            const u32 xBegin = xFloor > 1 ? static_cast<u32>(xFloor - 1) : 0u;
            const u32 zBegin = zFloor > 1 ? static_cast<u32>(zFloor - 1) : 0u;
            const u32 xEnd = std::min(across.x, static_cast<u32>(std::max(0.0f, std::ceil(changeHigh.x / size))) + 1u);
            const u32 zEnd = std::min(across.y, static_cast<u32>(std::max(0.0f, std::ceil(changeHigh.y / size))) + 1u);
            // Row by row of chunks and, inside one, row by row of cells: a run of chunks is one range,
            // so the plants come in the order of a whole build within every row of chunks.
            TArray<FoliagePlacement::CellWindow> cells;
            for (u32 z = zBegin; z < zEnd; ++z)
            {
                for (u32 x = xBegin; x < xEnd; ++x)
                {
                    const glm::vec2 low = glm::vec2(x, z) * size;
                    if (!edit.m_Change.Touches(low, low + size, pad))
                        continue;
                    const u32 x0 = x * kChunkCells;
                    const u32 z0 = z * kChunkCells;
                    if (!cells.IsEmpty() && cells.Last().Begin.y == z0 && cells.Last().End.x == x0)
                        cells.Last().End.x += kChunkCells;
                    else
                        cells.Add({ { x0, z0 }, { x0 + kChunkCells, z0 + kChunkCells } });
                }
            }
            if (cells.IsEmpty())
                continue;
            placed.Reset();
            FoliagePlacement::GenerateCells(layer, static_cast<u32>(parent), input.Heights, input.Resolution, input.After,
                                            input.Extent.x, input.Extent.y, input.HeightScale, cells, placed);
            generated += static_cast<u32>(placed.Num());
            if (generated > most)
                return std::nullopt;
            const i32 firstKind = FoliageKinds::FirstKind(input.Layers, parent);
            // If grading changed natural tree presence for ANY FollowsForest contributor when any
            // layer consumes the shared ForestEdge field, fall back to a full rebuild to recompute it.
            if (input.ExtraChangedRegion && anyEdgeConsumer && layer.FollowsForest)
            {
                if (!input.OldHeights || input.OldHeights->Num() != input.Heights.Num())
                    return std::nullopt;
                const bool readsSplat = layer.SplatmapChannel >= 0 || layer.ExclusionSplatmapChannel >= 0;
                const bool beforeMissingPlanes = input.Before.PlaneSpan(0).empty() && !input.After.PlaneSpan(0).empty();
                if (readsSplat && beforeMissingPlanes && input.SplatmapChanged)
                    return std::nullopt;
                FoliagePlacement::MaskSnapshot beforeComparable = input.Before;
                if (readsSplat && beforeMissingPlanes)
                {
                    beforeComparable.Resolution = input.After.Resolution;
                    beforeComparable.PlaneViews[0] = input.After.PlaneSpan(0);
                    beforeComparable.PlaneViews[1] = input.After.PlaneSpan(1);
                }
                TArray<FoliagePlacement::Placement> naturalOld;
                TArray<FoliagePlacement::Placement> naturalNew;
                FoliagePlacement::GenerateCells(layer, static_cast<u32>(parent), *input.OldHeights, input.Resolution, beforeComparable,
                                                input.Extent.x, input.Extent.y, input.HeightScale, cells, naturalOld, /*keepCleared=*/true);
                FoliagePlacement::GenerateCells(layer, static_cast<u32>(parent), input.Heights, input.Resolution, input.After,
                                                input.Extent.x, input.Extent.y, input.HeightScale, cells, naturalNew, /*keepCleared=*/true);
                if (naturalOld.Num() != naturalNew.Num())
                    return std::nullopt;
                for (i32 k = 0; k < naturalOld.Num(); ++k)
                {
                    if (naturalOld[k].m_CellX != naturalNew[k].m_CellX || naturalOld[k].m_CellZ != naturalNew[k].m_CellZ)
                        return std::nullopt;
                }
            }
            for (auto& plant : placed)
            {
                const i32 to = FoliageKinds::DealToKind(input.Layers, parent, firstKind, input.Edge, plant);
                const u32 cellX = plant.m_CellX / kChunkCells;
                const u32 cellZ = plant.m_CellZ / kChunkCells;
                const glm::vec2 low = glm::vec2(cellX, cellZ) * size;
                if (edit.m_Change.Touches(low, low + size))
                {
                    FSquare& square = squares[KeyOf(static_cast<u32>(to), cellX | cellZ << 16u)];
                    const u32 cell = CellInChunk(plant.m_CellX, plant.m_CellZ);
                    square.After |= 1ull << cell;
                    square.Plant[cell] = static_cast<u32>(edit.m_Trees[to].Num());
                }
                edit.m_Trees[to].Add(plant);
            }
        }

        // Compare each chunk in the way with what stands in it, skipping whole tiles outside the change.
        u32 standing = 0;
        for (const FFoliageTreeTile& tile : table.GetTiles())
        {
            if (tile.ChunkCount == 0u)
                continue;
            const f32 tileChunkSize = table.GetLayers()[static_cast<i32>(tile.Layer)].ChunkSize;
            if (!edit.m_Change.Touches({ tile.RootMin.x - tileChunkSize, tile.RootMin.z - tileChunkSize },
                                       { tile.RootMax.x + tileChunkSize, tile.RootMax.z + tileChunkSize }))
                continue;
            for (u32 index = tile.FirstChunk; index < tile.FirstChunk + tile.ChunkCount; ++index)
            {
                const FFoliageChunkRecord& chunk = table.GetChunks()[static_cast<i32>(index)];
                const u32 layerIndex = chunk.Layer();
                const f32 size = table.GetLayers()[static_cast<i32>(layerIndex)].ChunkSize;
                const glm::vec2 low = glm::vec2(chunk.Cell & 0xffffu, chunk.Cell >> 16u) * size;
                if (!edit.m_Change.Touches(low, low + size))
                    continue;
                standing += chunk.Count();
                if (standing > most)
                    return std::nullopt;
                FChunkEdit change;
                change.Chunk = index;
                change.Layer = layerIndex;
                change.FirstAdded = static_cast<u32>(edit.m_AddedPlants.Num());
                change.FirstUpdated = static_cast<u32>(edit.m_UpdatedPlants.Num());
                std::array<const FoliageInstanceRecord*, FoliageTreeTable::kChunkPlants> beforeRecords{};
                for (u32 slot = 0; slot < chunk.Count(); ++slot)
                {
                    const auto id = input.Registry.GetIdForBufferRow(layerIndex, table.GetLayerRow(FoliageTreeTable::MakeRef(index, slot)));
                    const FoliageInstanceRecord* record = input.Registry.Find(id);
                    const u32 cell = record ? CellInChunk(record->m_Key.m_CellX, record->m_Key.m_CellZ) : 0u;
                    const u64 bit = record ? 1ull << cell : 0u;
                    // Two plants in one cell come from no generator; let a rebuild sort it out.
                    if (bit == 0u || (change.Before & bit) != 0u)
                        return std::nullopt;
                    change.Before |= bit;
                    beforeRecords[cell] = record;
                }
                const auto found = squares.find(KeyOf(layerIndex, chunk.Cell));
                const FSquare* square = found == squares.end() ? nullptr : &found->second;
                change.After = square ? square->After : 0u;
                if (square)
                {
                    const auto& trees = edit.m_Trees[static_cast<i32>(layerIndex)];
                    const bool allowHeightChange = input.ExtraChangedRegion.has_value();
                    for (u64 left = change.After & ~change.Before; left != 0u; left &= left - 1u)
                    {
                        const auto& plant = trees[static_cast<i32>(square->Plant[static_cast<sizet>(std::countr_zero(left))])];
                        if (!table.CanHold(index, plant, allowHeightChange))
                            return std::nullopt;
                        edit.m_AddedPlants.Add(plant);
                    }
                    if (allowHeightChange)
                    {
                        for (u64 kept = change.Before & change.After; kept != 0u; kept &= kept - 1u)
                        {
                            const auto cell = static_cast<sizet>(std::countr_zero(kept));
                            const auto& plant = trees[static_cast<i32>(square->Plant[cell])];
                            const FoliageInstanceRecord* record = beforeRecords[cell];
                            const bool moved = !Math::BitwiseEqual(glm::vec3(plant.m_Row.PositionScale), record->m_Position) ||
                                               !Math::BitwiseEqual(plant.m_Row.PositionScale.w, record->m_Scale) ||
                                               !Math::BitwiseEqual(plant.m_Row.RotationHeight.x, record->m_Rotation) ||
                                               !Math::BitwiseEqual(plant.m_Row.RotationHeight.y, record->m_Height);
                            if (!moved)
                                continue;
                            if (!table.CanHold(index, plant, true))
                                return std::nullopt;
                            change.Updated |= 1ull << cell;
                            edit.m_UpdatedPlants.Add(plant);
                        }
                    }
                    squares.erase(found);
                }
                if (static_cast<u32>(std::popcount(change.After)) > table.GetChunkCapacity(index))
                    return std::nullopt;
                if (change.Before == change.After && change.Updated == 0u)
                    continue;
                const auto removed = static_cast<u32>(std::popcount(change.Before & ~change.After));
                const auto added = static_cast<u32>(std::popcount(change.After & ~change.Before));
                const auto updated = static_cast<u32>(std::popcount(change.Updated));
                if (added > 0u && input.Registry.FindAnyPlant(layerIndex) == kInvalidFoliageInstanceId)
                    return std::nullopt;
                edit.m_Removed += removed;
                edit.m_Added += added;
                edit.m_Updated += updated;
                edit.m_Growth[static_cast<i32>(layerIndex)] += static_cast<i32>(added) - static_cast<i32>(removed);
                edit.m_Chunks.Add(index);
                edit.m_Edits.Add(change);
            }
        }
        // What is left would stand in a square that never had a plant, and so has no chunk.
        if (!squares.empty())
            return std::nullopt;

        // The canopy paints the trees of a layer in the order of a whole build.
        if (input.TreesAround >= 0)
        {
            for (auto& trees : edit.m_Trees)
                std::ranges::sort(trees, {}, [](const FoliagePlacement::Placement& plant)
                                  { return static_cast<u64>(plant.m_CellZ) << 32u | plant.m_CellX; });
        }
        else
        {
            edit.m_Trees.Reset();
        }
        return edit;
    }

    void FFoliageClearingEdit::Apply(const TArray<FoliageLayer>& layers, std::span<const FoliageBoundsProfile> profiles,
                                     FFoliageTreeTable& table, FoliageInstanceRegistry& registry)
    {
        OLO_PROFILE_FUNCTION();
        if (m_Edits.IsEmpty())
            return;
        // Every id first: adding and removing moves records about.
        TArray<FoliageInstanceId> added;
        TArray<std::array<FoliageInstanceId, FoliageTreeTable::kChunkPlants>> plantsOf;
        TArray<std::array<i32, FoliageTreeTable::kChunkPlants>> slotOf;
        plantsOf.SetNum(m_Edits.Num());
        slotOf.SetNum(m_Edits.Num());
        registry.BeginEdit();
        for (i32 i = 0; i < m_Edits.Num(); ++i)
        {
            const FChunkEdit& edit = m_Edits[i];
            const u32 count = table.GetChunks()[static_cast<i32>(edit.Chunk)].Count();
            for (u32 slot = 0; slot < count; ++slot)
            {
                const auto id = registry.GetIdForBufferRow(edit.Layer, table.GetLayerRow(FoliageTreeTable::MakeRef(edit.Chunk, slot)));
                const FoliageInstanceRecord* record = registry.Find(id);
                const u32 cell = CellInChunk(record->m_Key.m_CellX, record->m_Key.m_CellZ);
                plantsOf[i][cell] = id;
                slotOf[i][cell] = static_cast<i32>(slot);
            }
        }
        // Plants that come back before any goes: a layer that loses its last tree in one chunk may still
        // get one in another, and a new plant is described by one that is there.
        for (i32 i = 0; i < m_Edits.Num(); ++i)
        {
            const FChunkEdit& edit = m_Edits[i];
            u32 next = edit.FirstAdded;
            for (u64 left = edit.After & ~edit.Before; left != 0u; left &= left - 1u)
            {
                const auto& plant = m_AddedPlants[static_cast<i32>(next++)];
                const auto cell = static_cast<sizet>(std::countr_zero(left));
                plantsOf[i][cell] = registry.AddPlant(registry.FindAnyPlant(edit.Layer), layers[static_cast<i32>(edit.Layer)],
                                                      profiles[edit.Layer], plant.m_CellX, plant.m_CellZ, plant.m_Row);
                slotOf[i][cell] = -1;
            }
        }
        for (i32 i = 0; i < m_Edits.Num(); ++i)
            for (u64 left = m_Edits[i].Before & ~m_Edits[i].After; left != 0u; left &= left - 1u)
                registry.RemovePlant(plantsOf[i][static_cast<sizet>(std::countr_zero(left))]);
        for (i32 i = 0; i < m_Edits.Num(); ++i)
        {
            const FChunkEdit& edit = m_Edits[i];
            u32 nextUpdated = edit.FirstUpdated;
            for (u64 left = edit.Updated; left != 0u; left &= left - 1u)
            {
                const auto& plant = m_UpdatedPlants[static_cast<i32>(nextUpdated++)];
                const auto cell = static_cast<sizet>(std::countr_zero(left));
                registry.UpdatePlant(plantsOf[i][cell], layers[static_cast<i32>(edit.Layer)],
                                     profiles[edit.Layer], plant.m_Row);
                slotOf[i][cell] = -1;
            }
        }

        // The chunk keeps the generator's order of its cells, as a build gives it.
        std::array<FFoliageTreeTable::FSlot, FoliageTreeTable::kChunkPlants> slots;
        for (i32 i = 0; i < m_Edits.Num(); ++i)
        {
            const FChunkEdit& edit = m_Edits[i];
            const u32 firstRow = table.GetLayerRow(FoliageTreeTable::MakeRef(edit.Chunk, 0u));
            u32 count = 0;
            u32 nextAdded = edit.FirstAdded;
            u32 nextUpdated = edit.FirstUpdated;
            for (u64 left = edit.After; left != 0u; left &= left - 1u, ++count)
            {
                const auto cell = static_cast<sizet>(std::countr_zero(left));
                FFoliageTreeTable::FSlot& slot = slots[count];
                slot = {};
                slot.From = slotOf[i][cell];
                slot.Record = registry.Find(plantsOf[i][cell]);
                registry.SetBufferRow(edit.Layer, firstRow + count, plantsOf[i][cell]);
                if (slot.From < 0)
                {
                    const bool isUpdated = (edit.Updated & (1ull << cell)) != 0u;
                    const auto& sourcePlant = isUpdated ? m_UpdatedPlants[static_cast<i32>(nextUpdated++)]
                                                        : m_AddedPlants[static_cast<i32>(nextAdded++)];
                    slot.Tint = glm::vec3(sourcePlant.m_Row.ColorAlpha);
                }
            }
            for (u32 row = count; row < table.GetChunkCapacity(edit.Chunk); ++row)
                registry.SetBufferRow(edit.Layer, firstRow + row, kInvalidFoliageInstanceId);
            if (table.RewriteChunk(edit.Chunk, { slots.data(), count }))
                m_TileBoundsExpanded = true;
        }
        registry.EndEdit();
    }
} // namespace OloEngine
