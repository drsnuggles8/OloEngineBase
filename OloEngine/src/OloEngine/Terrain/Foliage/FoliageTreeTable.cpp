#include "OloEnginePCH.h"
#include "FoliageTreeTable.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kUnorm16 = 65535u;

        [[nodiscard]] u32 PackUnorm16(f32 fraction)
        {
            const f32 value = std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f;
            return static_cast<u32>(value * static_cast<f32>(kUnorm16) + 0.5f);
        }

        [[nodiscard]] f32 UnpackUnorm16(u32 packed)
        {
            return static_cast<f32>(packed & 0xffffu) * (1.0f / static_cast<f32>(kUnorm16));
        }

        [[nodiscard]] u32 PackUnorm8(f32 fraction)
        {
            const f32 value = std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f;
            return static_cast<u32>(value * 255.0f + 0.5f);
        }

        // An angle as a fraction of a turn, wrapping: `steps` is the same direction as 0.
        [[nodiscard]] u32 PackTurn(f32 radians, u32 steps)
        {
            const f32 turns = std::isfinite(radians) ? radians * (1.0f / glm::two_pi<f32>()) : 0.0f;
            const f32 fraction = turns - std::floor(turns);
            return static_cast<u32>(fraction * static_cast<f32>(steps) + 0.5f) % steps;
        }

        [[nodiscard]] f32 Fraction(f32 value, f32 low, f32 range)
        {
            return range > 0.0f ? (value - low) / range : 0.0f;
        }
    } // namespace

    void FFoliageLayerRecord::SetProfile(const FoliageBoundsProfile& profile)
    {
        HalfExtentXZ = profile.m_HalfExtentXZ;
        HalfExtentXZHeightScaled = profile.m_HalfExtentXZHeightScaled;
        MinY = profile.m_MinY;
        MaxY = profile.m_MaxY;
        Displacement = profile.m_WindDisplacement + profile.m_InteractionDisplacement;
    }

    namespace FoliageTreeTable
    {
        u32 Hash(u32 planXZ, u32 chunkCell, u32 salt)
        {
            // FoliagePlacement::HashCell's mixing over this plant's own bits.
            return FoliagePlacement::HashCell(planXZ, chunkCell, salt);
        }

        f32 SeedFromHash(u32 hash)
        {
            return static_cast<f32>(hash >> 8u) * (1.0f / 16777216.0f);
        }

        namespace
        {
            [[nodiscard]] u32 PackPlan(const glm::vec3& position, u32 cellX, u32 cellZ, f32 chunkSize)
            {
                return PackUnorm16(position.x / chunkSize - static_cast<f32>(cellX)) |
                       PackUnorm16(position.z / chunkSize - static_cast<f32>(cellZ)) << 16u;
            }
        } // namespace

        f32 SeedOf(const FoliageInstanceRecord& record, f32 spacing, u32 salt)
        {
            const u32 cellX = record.m_Key.m_CellX / kChunkCells;
            const u32 cellZ = record.m_Key.m_CellZ / kChunkCells;
            return SeedFromHash(Hash(PackPlan(record.m_Position, cellX, cellZ, spacing * static_cast<f32>(kChunkCells)),
                                     cellX | cellZ << 16u, salt));
        }

        BoundingBox PlantBounds(const glm::vec3& rootMin, const glm::vec3& rootMax, f32 maxScale, f32 maxHeightScale,
                                const FFoliageLayerRecord& layer)
        {
            const f32 halfXZ = std::max(layer.HalfExtentXZ * maxScale, layer.HalfExtentXZHeightScaled * maxHeightScale);
            const glm::vec3 low(halfXZ, -std::min(layer.MinY, 0.0f) * maxHeightScale, halfXZ);
            const glm::vec3 high(halfXZ, std::max(layer.MaxY, 0.0f) * maxHeightScale, halfXZ);
            return BoundingBox(rootMin - low - glm::vec3(layer.Displacement), rootMax + high + glm::vec3(layer.Displacement));
        }

        void OrderIntoChunks(const TArray<FoliagePlacement::Placement>& plants, TArray<u32>& rowOf, TArray<FChunkSpan>& chunks)
        {
            const i32 count = plants.Num();
            rowOf.SetNumUninitialized(count);
            chunks.Reset();
            TArray<u32> column;
            // The generator walks z rows, so the plants of one row of chunks follow each
            // other. Within it, count each chunk's plants, give each chunk its rows, then deal
            // them out in the generator's order.
            for (i32 begin = 0; begin < count;)
            {
                const u32 cellZ = plants[begin].m_CellZ / kChunkCells;
                u32 columns = 0;
                i32 end = begin;
                for (; end < count && plants[end].m_CellZ / kChunkCells == cellZ; ++end)
                    columns = std::max(columns, plants[end].m_CellX / kChunkCells + 1u);
                column.Init(0u, static_cast<i32>(columns));
                for (i32 i = begin; i < end; ++i)
                    ++column[static_cast<i32>(plants[i].m_CellX / kChunkCells)];
                u32 next = static_cast<u32>(begin);
                for (u32 x = 0; x < columns; ++x)
                {
                    const u32 held = std::exchange(column[static_cast<i32>(x)], next);
                    // One plant a cell makes 64 the most a chunk can hold. A caller that
                    // repeats a cell gets a second chunk on the same square, never a lost plant.
                    for (u32 first = 0; first < held; first += kChunkPlants)
                        chunks.Add(FChunkSpan{ x, cellZ, next + first, std::min(held - first, kChunkPlants) });
                    next += held;
                }
                for (i32 i = begin; i < end; ++i)
                    rowOf[i] = column[static_cast<i32>(plants[i].m_CellX / kChunkCells)]++;
                begin = end;
            }
        }
    } // namespace FoliageTreeTable

    void FFoliageTreeTable::AddEmptyLayer()
    {
        FFoliageLayerRecord layer;
        layer.FirstChunk = static_cast<u32>(m_Chunks.Num());
        layer.FirstRow = static_cast<u32>(m_Rows.Num());
        m_Layers.Add(layer);
        m_Sizing.AddDefaulted();
    }

    void FFoliageTreeTable::AddLayer(std::span<const FoliageInstanceRecord> records,
                                     const TArray<FoliagePlacement::Placement>& plants,
                                     const TArray<FoliageTreeTable::FChunkSpan>& chunks, f32 spacing, u32 salt,
                                     const FoliageBoundsProfile& profile)
    {
        OLO_PROFILE_FUNCTION();
        using namespace FoliageTreeTable;
        OLO_CORE_ASSERT(records.size() == static_cast<sizet>(plants.Num()), "FFoliageTreeTable: records and plants differ");
        const auto layerIndex = static_cast<u32>(m_Layers.Num());
        AddEmptyLayer();
        if (plants.IsEmpty())
            return;
        FFoliageLayerRecord& layer = m_Layers.Last();
        layer.PlantCount = static_cast<u32>(plants.Num());
        layer.ChunkCount = static_cast<u32>(chunks.Num());
        layer.ChunkSize = spacing * static_cast<f32>(kChunkCells);
        layer.Salt = salt;
        layer.SetProfile(profile);

        glm::vec2 scale(std::numeric_limits<f32>::max(), std::numeric_limits<f32>::lowest());
        glm::vec2 height = scale;
        f32 tint = 0.0f;
        glm::vec2 roots(std::numeric_limits<f32>::max(), std::numeric_limits<f32>::lowest());
        for (sizet i = 0; i < records.size(); ++i)
        {
            const FoliageInstanceRecord& record = records[i];
            scale = { std::min(scale.x, record.m_Scale), std::max(scale.y, record.m_Scale) };
            height = { std::min(height.x, record.m_Height), std::max(height.y, record.m_Height) };
            roots = { std::min({ roots.x, record.m_Position.x, record.m_Position.z }),
                      std::max({ roots.y, record.m_Position.x, record.m_Position.z }) };
            const glm::vec4& color = plants[static_cast<i32>(i)].m_Row.ColorAlpha;
            tint = std::max({ tint, color.r, color.g, color.b });
        }
        layer.ScaleMin = scale.x;
        layer.ScaleRange = scale.y - scale.x;
        layer.HeightMin = height.x;
        layer.HeightRange = height.y - height.x;
        layer.TintScale = tint > 0.0f && std::isfinite(tint) ? tint : 1.0f;

        // Plants in row order, so a chunk's are read together.
        const u32 firstRow = layer.FirstRow;
        TArray<u32> plantAt;
        plantAt.SetNumUninitialized(plants.Num());
        for (sizet i = 0; i < records.size(); ++i)
            plantAt[static_cast<i32>(records[i].m_BufferIndex)] = static_cast<u32>(i);
        m_Rows.Reserve(m_Rows.Num() + plants.Num());
        m_Chunks.Reserve(m_Chunks.Num() + chunks.Num());

        // About 32 sizing cells across what the layer covers, never finer than its chunks.
        const f32 sizingSize = std::max(layer.ChunkSize, (roots.y - std::min(roots.x, 0.0f)) / 32.0f);
        const auto sizingColumns = static_cast<i32>(std::max(roots.y, 0.0f) / sizingSize) + 1;
        TArray<FSizingCell> sizing;
        sizing.SetNum(sizingColumns * sizingColumns);

        for (const FChunkSpan& span : chunks)
        {
            m_CellOutOfRange = m_CellOutOfRange || span.CellX > 0xffffu || span.CellZ > 0xffffu;
            FFoliageChunkRecord chunk;
            chunk.Cell = (span.CellX & 0xffffu) | span.CellZ << 16u;
            chunk.FirstRow = firstRow + span.First;
            chunk.LayerCount = layerIndex | span.Count << 16u;
            chunk.FirstMoved = static_cast<u32>(m_Moved.Num());
            glm::vec3 rootMin(std::numeric_limits<f32>::max());
            glm::vec3 rootMax(std::numeric_limits<f32>::lowest());
            for (u32 slot = 0; slot < span.Count; ++slot)
            {
                const auto& record = records[plantAt[static_cast<i32>(span.First + slot)]];
                rootMin = glm::min(rootMin, record.m_Position);
                rootMax = glm::max(rootMax, record.m_Position);
                chunk.MaxScale = std::max(chunk.MaxScale, record.m_Scale);
                chunk.MaxHeightScale = std::max(chunk.MaxHeightScale, record.m_Scale * record.m_Height);
            }
            chunk.YMin = rootMin.y;
            chunk.YRange = rootMax.y - rootMin.y;
            const auto edge = [&layer](f32 position, u32 cell, bool up)
            {
                // Rounded outwards by one step more than the fraction needs: the drawn
                // root is the 16-bit position, half a step off this one.
                const f32 steps = (position / layer.ChunkSize - static_cast<f32>(cell)) * 255.0f;
                const f32 rounded = up ? std::ceil(steps + 0.01f) : std::floor(steps - 0.01f);
                return static_cast<u32>(std::clamp(rounded, 0.0f, 255.0f));
            };
            chunk.RootBox = edge(rootMin.x, span.CellX, false) | edge(rootMin.z, span.CellZ, false) << 8u |
                            edge(rootMax.x, span.CellX, true) << 16u | edge(rootMax.z, span.CellZ, true) << 24u;

            for (u32 slot = 0; slot < span.Count; ++slot)
            {
                const u32 plant = plantAt[static_cast<i32>(span.First + slot)];
                const FoliageInstanceRecord& record = records[plant];
                const glm::vec4& color = plants[static_cast<i32>(plant)].m_Row.ColorAlpha;
                FFoliageTreeRow row;
                row.PlanXZ = PackPlan(record.m_Position, span.CellX, span.CellZ, layer.ChunkSize);
                row.HeightYaw = PackUnorm16(Fraction(record.m_Position.y, chunk.YMin, chunk.YRange)) |
                                PackTurn(record.m_Rotation, 65536u) << 16u;
                row.Shape = PackUnorm16(Fraction(record.m_Scale, layer.ScaleMin, layer.ScaleRange)) |
                            PackUnorm16(Fraction(record.m_Height, layer.HeightMin, layer.HeightRange)) << 16u;
                row.TintPhase = PackUnorm8(color.r / layer.TintScale) | PackUnorm8(color.g / layer.TintScale) << 8u |
                                PackUnorm8(color.b / layer.TintScale) << 16u |
                                PackTurn(FoliageWindPhase(record.m_Id), 256u) << 24u;
                m_Rows.Add(row);

                if (!record.m_Survived)
                    continue;
                const u32 bit = 1u << (slot & 31u);
                chunk.Survived[slot >> 5u] |= bit;
                const GPUScenePlantPose pose = record.Pose();
                if (!Math::BitwiseEqual(pose.PositionScale, record.m_PreviousPose.PositionScale) ||
                    !Math::BitwiseEqual(pose.RotationHeight, record.m_PreviousPose.RotationHeight))
                {
                    chunk.Moved[slot >> 5u] |= bit;
                    m_Moved.Add({ record.m_PreviousPose.PositionScale, glm::vec4(record.m_PreviousPose.RotationHeight, 0.0f, 0.0f) });
                }
            }
            m_Chunks.Add(chunk);

            const glm::ivec2 at = glm::clamp(glm::ivec2(glm::vec2(rootMin.x, rootMin.z) / sizingSize), glm::ivec2(0), glm::ivec2(sizingColumns - 1));
            FSizingCell& cell = sizing[at.y * sizingColumns + at.x];
            cell.RootMin = cell.Plants == 0 ? rootMin : glm::min(cell.RootMin, rootMin);
            cell.RootMax = cell.Plants == 0 ? rootMax : glm::max(cell.RootMax, rootMax);
            cell.MaxScale = std::max(cell.MaxScale, chunk.MaxScale);
            cell.MaxHeightScale = std::max(cell.MaxHeightScale, chunk.MaxHeightScale);
            cell.Plants += span.Count;
        }
        auto& kept = m_Sizing.Last();
        for (const FSizingCell& cell : sizing)
            if (cell.Plants > 0)
                kept.Add(cell);
    }

    bool FFoliageTreeTable::Finish()
    {
        constexpr u32 kWord = sizeof(u32);
        m_Header.LayerCount = static_cast<u32>(m_Layers.Num());
        m_Header.ChunkCount = static_cast<u32>(m_Chunks.Num());
        m_Header.RowCount = static_cast<u32>(m_Rows.Num());
        m_Header.MovedCount = static_cast<u32>(m_Moved.Num());
        m_Header.LayerOffset = 0;
        m_Header.ChunkOffset = m_Header.LayerCount * static_cast<u32>(sizeof(FFoliageLayerRecord) / kWord);
        m_Header.RowOffset = m_Header.ChunkOffset + m_Header.ChunkCount * static_cast<u32>(sizeof(FFoliageChunkRecord) / kWord);
        m_Header.MovedOffset = m_Header.RowOffset + m_Header.RowCount * static_cast<u32>(sizeof(FFoliageTreeRow) / kWord);
        if (m_Header.LayerCount > FoliageTreeTable::kMaxLayers)
        {
            OLO_CORE_ERROR("Foliage: {} layers, tree kinds included, and one system draws at most {}. None of its plants are drawn.",
                           m_Header.LayerCount, FoliageTreeTable::kMaxLayers);
            return false;
        }
        if (m_CellOutOfRange || m_Header.ChunkCount >= 1u << (32u - FoliageTreeTable::kRefSlotBits) ||
            GetGpuBytes() > std::numeric_limits<u32>::max())
        {
            OLO_CORE_ERROR("Foliage: {} plants in {} chunks cannot be addressed (chunk cells past 65535: {}). None of its plants "
                           "are drawn. Lower the density or the terrain size.",
                           m_Header.RowCount, m_Header.ChunkCount, m_CellOutOfRange);
            return false;
        }
        return true;
    }

    u64 FFoliageTreeTable::GetChunkBytes() const
    {
        return sizeof(FFoliageTreeTableHeader) + static_cast<u64>(m_Layers.Num()) * sizeof(FFoliageLayerRecord) +
               static_cast<u64>(m_Chunks.Num()) * sizeof(FFoliageChunkRecord);
    }

    u64 FFoliageTreeTable::GetGpuBytes() const
    {
        return GetChunkBytes() + static_cast<u64>(m_Rows.Num()) * sizeof(FFoliageTreeRow) +
               static_cast<u64>(m_Moved.Num()) * sizeof(FFoliageMovedPose);
    }

    u64 FFoliageTreeTable::GetCpuBytes() const
    {
        u64 bytes = sizeof(*this) + m_Layers.GetAllocatedSize() + m_Chunks.GetAllocatedSize() + m_Rows.GetAllocatedSize() +
                    m_Moved.GetAllocatedSize() + m_Sizing.GetAllocatedSize();
        for (const auto& cells : m_Sizing)
            bytes += cells.GetAllocatedSize();
        return bytes;
    }

    bool FFoliageTreeTable::SetProfile(u32 layer, const FoliageBoundsProfile& profile)
    {
        if (layer >= static_cast<u32>(m_Layers.Num()))
            return false;
        FFoliageLayerRecord changed = m_Layers[static_cast<i32>(layer)];
        changed.SetProfile(profile);
        if (Math::BitwiseEqual(changed, m_Layers[static_cast<i32>(layer)]))
            return false;
        m_Layers[static_cast<i32>(layer)] = changed;
        return true;
    }

    u64 FFoliageTreeTable::GetLayerRecordOffset(u32 layer) const
    {
        return sizeof(FFoliageTreeTableHeader) + static_cast<u64>(layer) * sizeof(FFoliageLayerRecord);
    }

    bool FFoliageTreeTable::Upload(RHI::ResourceHandle buffer, u64& cursor, u64 maxBytes) const
    {
        struct Section
        {
            const void* Data;
            u64 Bytes;
        };
        const std::array sections{ Section{ &m_Header, sizeof(m_Header) },
                                   Section{ m_Layers.GetData(), static_cast<u64>(m_Layers.Num()) * sizeof(FFoliageLayerRecord) },
                                   Section{ m_Chunks.GetData(), static_cast<u64>(m_Chunks.Num()) * sizeof(FFoliageChunkRecord) },
                                   Section{ m_Rows.GetData(), static_cast<u64>(m_Rows.Num()) * sizeof(FFoliageTreeRow) },
                                   Section{ m_Moved.GetData(), static_cast<u64>(m_Moved.Num()) * sizeof(FFoliageMovedPose) } };
        u64 start = 0;
        for (const Section& section : sections)
        {
            const u64 end = start + section.Bytes;
            if (cursor < end && maxBytes > 0)
            {
                const u64 bytes = std::min(end - cursor, maxBytes);
                if (!RenderCommand::TryUploadBufferSubData(buffer, cursor, bytes,
                                                           static_cast<const u8*>(section.Data) + (cursor - start)))
                    return false;
                cursor += bytes;
                maxBytes -= bytes;
            }
            start = end;
        }
        return true;
    }

    FFoliageDecodedTree FFoliageTreeTable::Decode(u32 ref) const
    {
        const FFoliageChunkRecord& chunk = m_Chunks[static_cast<i32>(ref >> FoliageTreeTable::kRefSlotBits)];
        const FFoliageLayerRecord& layer = m_Layers[static_cast<i32>(chunk.Layer())];
        const FFoliageTreeRow& row = m_Rows[static_cast<i32>(chunk.FirstRow + (ref & (FoliageTreeTable::kChunkPlants - 1u)))];
        FFoliageDecodedTree out;
        out.Position = { (static_cast<f32>(chunk.Cell & 0xffffu) + UnpackUnorm16(row.PlanXZ)) * layer.ChunkSize,
                         chunk.YMin + UnpackUnorm16(row.HeightYaw) * chunk.YRange,
                         (static_cast<f32>(chunk.Cell >> 16u) + UnpackUnorm16(row.PlanXZ >> 16u)) * layer.ChunkSize };
        out.Rotation = static_cast<f32>(row.HeightYaw >> 16u) * (glm::two_pi<f32>() / 65536.0f);
        out.Scale = layer.ScaleMin + UnpackUnorm16(row.Shape) * layer.ScaleRange;
        out.Height = layer.HeightMin + UnpackUnorm16(row.Shape >> 16u) * layer.HeightRange;
        out.Tint = glm::vec3(row.TintPhase & 0xffu, row.TintPhase >> 8u & 0xffu, row.TintPhase >> 16u & 0xffu) *
                   (layer.TintScale / 255.0f);
        out.WindPhase = static_cast<f32>(row.TintPhase >> 24u) * (glm::two_pi<f32>() / 256.0f);
        out.Seed = FoliageTreeTable::SeedFromHash(FoliageTreeTable::Hash(row.PlanXZ, chunk.Cell, layer.Salt));
        return out;
    }

    BoundingBox FFoliageTreeTable::GetChunkBounds(u32 chunkIndex) const
    {
        const FFoliageChunkRecord& chunk = m_Chunks[static_cast<i32>(chunkIndex)];
        const FFoliageLayerRecord& layer = m_Layers[static_cast<i32>(chunk.Layer())];
        const glm::vec2 cell(chunk.Cell & 0xffffu, chunk.Cell >> 16u);
        const glm::vec2 low = (cell + glm::vec2(chunk.RootBox & 0xffu, chunk.RootBox >> 8u & 0xffu) / 255.0f) * layer.ChunkSize;
        const glm::vec2 high = (cell + glm::vec2(chunk.RootBox >> 16u & 0xffu, chunk.RootBox >> 24u) / 255.0f) * layer.ChunkSize;
        return FoliageTreeTable::PlantBounds({ low.x, chunk.YMin, low.y }, { high.x, chunk.YMin + chunk.YRange, high.y },
                                             chunk.MaxScale, chunk.MaxHeightScale, layer);
    }

    void FFoliageTreeTable::AppendRefs(u32 layerIndex, TArray<u32>& out) const
    {
        const FFoliageLayerRecord& layer = m_Layers[static_cast<i32>(layerIndex)];
        out.Reserve(out.Num() + static_cast<i32>(layer.PlantCount));
        for (u32 chunk = layer.FirstChunk; chunk < layer.FirstChunk + layer.ChunkCount; ++chunk)
            for (u32 slot = 0; slot < m_Chunks[static_cast<i32>(chunk)].Count(); ++slot)
                out.Add(FoliageTreeTable::MakeRef(chunk, slot));
    }

    u32 FFoliageTreeTable::GetLayerRow(u32 ref) const
    {
        const FFoliageChunkRecord& chunk = m_Chunks[static_cast<i32>(ref >> FoliageTreeTable::kRefSlotBits)];
        return chunk.FirstRow + (ref & (FoliageTreeTable::kChunkPlants - 1u)) - m_Layers[static_cast<i32>(chunk.Layer())].FirstRow;
    }
} // namespace OloEngine
