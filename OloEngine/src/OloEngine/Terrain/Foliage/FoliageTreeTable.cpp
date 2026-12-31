#include "OloEnginePCH.h"
#include "FoliageTreeTable.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Terrain/Foliage/FoliageWind.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <bit>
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

        u32 TileEdge(u32 chunksAcross)
        {
            return std::bit_ceil(std::max((chunksAcross + kMaxTilesAcross - 1u) / kMaxTilesAcross, 1u));
        }

        void OrderIntoChunks(const TArray<FoliagePlacement::Placement>& plants, TArray<u32>& rowOf, TArray<FChunkSpan>& chunks)
        {
            const i32 count = plants.Num();
            rowOf.SetNumUninitialized(count);
            chunks.Reset();
            if (count == 0)
                return;
            u32 across = 0;
            for (const auto& plant : plants)
                across = std::max({ across, plant.m_CellX / kChunkCells + 1u, plant.m_CellZ / kChunkCells + 1u });
            const u32 edge = TileEdge(across);
            // Only the tiles with plants: ground cover fills a few of them, far from the corner.
            glm::uvec2 firstTile(~0u);
            glm::uvec2 lastTile(0u);
            for (const auto& plant : plants)
            {
                const glm::uvec2 tile = glm::uvec2(plant.m_CellX, plant.m_CellZ) / (kChunkCells * edge);
                firstTile = glm::min(firstTile, tile);
                lastTile = glm::max(lastTile, tile);
            }
            const u64 tiles = std::max(lastTile.x - firstTile.x, lastTile.y - firstTile.y) + 1u;
            const glm::uvec2 firstChunk = firstTile * edge;
            // A chunk's place: tile after tile, and rows of chunks within a tile.
            const auto place = [edge, tiles, firstChunk](const FoliagePlacement::Placement& plant) -> u64
            {
                const u32 x = plant.m_CellX / kChunkCells - firstChunk.x;
                const u32 z = plant.m_CellZ / kChunkCells - firstChunk.y;
                return ((z / edge * tiles + x / edge) * edge + z % edge) * edge + x % edge;
            };
            // A forest fills its square, so every place gets a counter. Where the square is far
            // larger than any forest (Finish refuses the largest), only the places with plants do.
            constexpr u64 kMostPlaces = 1u << 22u;
            const u64 places = tiles * tiles * edge * edge;
            TArray<u64> filled;
            if (places > kMostPlaces)
            {
                filled.Reserve(count);
                for (const auto& plant : plants)
                    filled.Add(place(plant));
                u64* first = filled.GetData();
                std::sort(first, first + count);
                filled.SetNum(static_cast<i32>(std::unique(first, first + count) - first));
            }
            const auto counterOf = [&place, &filled](const FoliagePlacement::Placement& plant)
            {
                const u64 at = place(plant);
                const u64* first = filled.GetData();
                return static_cast<i32>(filled.IsEmpty() ? at : static_cast<u64>(std::lower_bound(first, first + filled.Num(), at) - first));
            };
            // Count each chunk's plants, give each chunk its rows, then deal the rows out in the
            // generator's order.
            TArray<u32> next;
            next.Init(0u, filled.IsEmpty() ? static_cast<i32>(places) : filled.Num());
            for (const auto& plant : plants)
                ++next[counterOf(plant)];
            u32 row = 0;
            for (i32 at = 0; at < next.Num(); ++at)
            {
                const u32 held = std::exchange(next[at], row);
                if (held == 0)
                    continue;
                const u64 square = filled.IsEmpty() ? static_cast<u64>(at) : filled[at];
                const u64 tileSize = static_cast<u64>(edge) * edge;
                const u64 within = square % tileSize;
                const u64 tile = square / tileSize;
                const glm::uvec2 chunk = firstChunk + glm::uvec2(tile % tiles * edge + within % edge, tile / tiles * edge + within / edge);
                // One plant a cell makes 64 the most a chunk can hold. A caller that
                // repeats a cell gets a second chunk on the same square, never a lost plant.
                for (u32 first = 0; first < held; first += kChunkPlants)
                    chunks.Add(FChunkSpan{ chunk.x, chunk.y, row + first, std::min(held - first, kChunkPlants) });
                row += held;
            }
            for (i32 i = 0; i < count; ++i)
                rowOf[i] = next[counterOf(plants[i])]++;
        }
    } // namespace FoliageTreeTable

    namespace
    {
        // The corner normals of a chunk of ground cover: x | z << 8, a byte for -1 to 1.
        [[nodiscard]] u32 PackGroundNormal(const glm::vec3& normal)
        {
            return PackUnorm8(0.5f * normal.x + 0.5f) | PackUnorm8(0.5f * normal.z + 0.5f) << 8u;
        }

        [[nodiscard]] glm::vec3 UnpackGroundNormal(u32 packed)
        {
            const glm::vec2 side = glm::vec2(packed & 0xffu, packed >> 8u & 0xffu) / 127.5f - 1.0f;
            return { side.x, std::sqrt(std::max(1.0f - glm::dot(side, side), 0.0f)), side.y };
        }
    } // namespace

    FFoliageTreeTable::FTree FFoliageTreeTable::TreeOf(const FoliageInstanceRecord& record, const glm::vec3& tint)
    {
        return { .Position = record.m_Position,
                 .Scale = record.m_Scale,
                 .Rotation = record.m_Rotation,
                 .Height = record.m_Height,
                 .WindPhase = FoliageWindPhase(record.m_Id),
                 .Tint = tint,
                 .Record = &record };
    }

    FFoliageTreeRow FFoliageTreeTable::EncodeRow(const FTree& tree, const FFoliageLayerRecord& layer, const FFoliageChunkRecord& chunk)
    {
        FFoliageTreeRow row;
        row.PlanXZ = FoliageTreeTable::PackPlan(tree.Position, chunk.Cell & 0xffffu, chunk.Cell >> 16u, layer.ChunkSize);
        row.HeightYaw = PackUnorm16(Fraction(tree.Position.y, chunk.YMin, chunk.YRange)) | PackTurn(tree.Rotation, 65536u) << 16u;
        row.Shape = PackUnorm16(Fraction(tree.Scale, layer.ScaleMin, layer.ScaleRange)) |
                    PackUnorm16(Fraction(tree.Height, layer.HeightMin, layer.HeightRange)) << 16u;
        row.TintPhase = PackUnorm8(tree.Tint.r / layer.TintScale) | PackUnorm8(tree.Tint.g / layer.TintScale) << 8u |
                        PackUnorm8(tree.Tint.b / layer.TintScale) << 16u | PackTurn(tree.WindPhase, 256u) << 24u;
        return row;
    }

    void FFoliageTreeTable::AddEmptyLayer()
    {
        FFoliageLayerRecord layer;
        layer.FirstChunk = static_cast<u32>(m_Chunks.Num());
        layer.FirstRow = static_cast<u32>(m_Rows.Num());
        m_Layers.Add(layer);
        m_LayerTiles.Add({ static_cast<u32>(m_Tiles.Num()), 0u });
    }

    void FFoliageTreeTable::AddLayer(std::span<const FoliageInstanceRecord> records,
                                     const TArray<FoliagePlacement::Placement>& plants,
                                     const TArray<FoliageTreeTable::FChunkSpan>& chunks, f32 spacing, u32 salt,
                                     const FoliageBoundsProfile& profile)
    {
        OLO_PROFILE_FUNCTION();
        OLO_CORE_ASSERT(records.size() == static_cast<sizet>(plants.Num()), "FFoliageTreeTable: records and plants differ");
        TArray<u32> rowOf;
        rowOf.SetNumUninitialized(plants.Num());
        for (i32 i = 0; i < plants.Num(); ++i)
            rowOf[i] = records[static_cast<sizet>(i)].m_BufferIndex;
        AddPlants(
            static_cast<u32>(plants.Num()), [&](u32 i)
            { return TreeOf(records[i], glm::vec3(plants[static_cast<i32>(i)].m_Row.ColorAlpha)); },
            rowOf, chunks, spacing, salt, profile);
    }

    void FFoliageTreeTable::AddCover(const TArray<FoliagePlacement::Placement>& plants, f32 spacing, u32 salt,
                                     const FoliageBoundsProfile& profile, const FGroundNormal& groundNormal, TArray<u32>& refs)
    {
        OLO_PROFILE_FUNCTION();
        TArray<u32> rowOf;
        TArray<FoliageTreeTable::FChunkSpan> chunks;
        FoliageTreeTable::OrderIntoChunks(plants, rowOf, chunks);
        const auto firstChunk = m_Chunks.Num();
        AddPlants(
            static_cast<u32>(plants.Num()), [&](u32 i)
            {
                const FoliageInstanceData& row = plants[static_cast<i32>(i)].m_Row;
                return FTree{ .Position = glm::vec3(row.PositionScale),
                              .Scale = row.PositionScale.w,
                              .Rotation = row.RotationHeight.x,
                              .Height = row.RotationHeight.y,
                              .WindPhase = row.RotationHeight.w,
                              .Tint = glm::vec3(row.ColorAlpha) }; },
            rowOf, chunks, spacing, salt, profile);

        const f32 size = spacing * static_cast<f32>(FoliageTreeTable::kChunkCells);
        for (i32 i = 0; i < chunks.Num(); ++i)
        {
            const auto corner = [&](u32 x, u32 z)
            { return PackGroundNormal(groundNormal(glm::vec2(chunks[i].CellX + x, chunks[i].CellZ + z) * size)); };
            m_Chunks[firstChunk + i].GroundNormals[0] = corner(0, 0) | corner(1, 0) << 16u;
            m_Chunks[firstChunk + i].GroundNormals[1] = corner(0, 1) | corner(1, 1) << 16u;
        }
        // The chunks run up in rows, so the one that holds a row is the last that starts at or before it.
        refs.SetNumUninitialized(plants.Num());
        for (i32 i = 0; i < plants.Num(); ++i)
        {
            const FoliageTreeTable::FChunkSpan* first = chunks.GetData();
            const auto* span = std::upper_bound(first, first + chunks.Num(), rowOf[i], [](u32 row, const FoliageTreeTable::FChunkSpan& chunk)
                                                { return row < chunk.First; }) -
                               1;
            refs[i] = FoliageTreeTable::MakeRef(static_cast<u32>(firstChunk) + static_cast<u32>(span - first), rowOf[i] - span->First);
        }
    }

    template<typename TreeAt>
    void FFoliageTreeTable::AddPlants(u32 count, const TreeAt& treeAt, const TArray<u32>& rowOf,
                                      const TArray<FoliageTreeTable::FChunkSpan>& chunks, f32 spacing, u32 salt,
                                      const FoliageBoundsProfile& profile)
    {
        using namespace FoliageTreeTable;
        const auto layerIndex = static_cast<u32>(m_Layers.Num());
        AddEmptyLayer();
        if (count == 0)
            return;
        FFoliageLayerRecord& layer = m_Layers.Last();
        layer.PlantCount = count;
        layer.ChunkCount = static_cast<u32>(chunks.Num());
        layer.ChunkSize = spacing * static_cast<f32>(kChunkCells);
        layer.Salt = salt;
        layer.SetProfile(profile);

        glm::vec2 scale(std::numeric_limits<f32>::max(), std::numeric_limits<f32>::lowest());
        glm::vec2 height = scale;
        f32 tint = 0.0f;
        for (u32 i = 0; i < count; ++i)
        {
            const FTree tree = treeAt(i);
            scale = { std::min(scale.x, tree.Scale), std::max(scale.y, tree.Scale) };
            height = { std::min(height.x, tree.Height), std::max(height.y, tree.Height) };
            tint = std::max({ tint, tree.Tint.r, tree.Tint.g, tree.Tint.b });
        }
        layer.ScaleMin = scale.x;
        layer.ScaleRange = scale.y - scale.x;
        layer.HeightMin = height.x;
        layer.HeightRange = height.y - height.x;
        layer.TintScale = tint > 0.0f && std::isfinite(tint) ? tint : 1.0f;

        // Plants in row order, so a chunk's are read together.
        const u32 firstRow = layer.FirstRow;
        TArray<u32> plantAt;
        plantAt.SetNumUninitialized(static_cast<i32>(count));
        for (u32 i = 0; i < count; ++i)
            plantAt[static_cast<i32>(rowOf[static_cast<i32>(i)])] = i;
        m_Rows.Reserve(m_Rows.Num() + static_cast<i32>(count));
        m_Chunks.Reserve(m_Chunks.Num() + chunks.Num());

        u32 across = 0;
        for (const FChunkSpan& span : chunks)
            across = std::max({ across, span.CellX + 1u, span.CellZ + 1u });
        const u32 tileEdge = TileEdge(across);
        glm::uvec2 tileAt(~0u);
        u32& layerTiles = m_LayerTiles.Last().y;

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
                const FTree tree = treeAt(plantAt[static_cast<i32>(span.First + slot)]);
                rootMin = glm::min(rootMin, tree.Position);
                rootMax = glm::max(rootMax, tree.Position);
                chunk.MaxScale = std::max(chunk.MaxScale, tree.Scale);
                chunk.MaxHeightScale = std::max(chunk.MaxHeightScale, tree.Scale * tree.Height);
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
                const FTree tree = treeAt(plantAt[static_cast<i32>(span.First + slot)]);
                m_Rows.Add(EncodeRow(tree, layer, chunk));

                if (!tree.Record || !tree.Record->m_Survived)
                    continue;
                const FoliageInstanceRecord& record = *tree.Record;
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

            // Chunks come tile after tile, so a new tile starts where its square does.
            const glm::uvec2 at(span.CellX / tileEdge, span.CellZ / tileEdge);
            if (at != tileAt)
            {
                tileAt = at;
                ++layerTiles;
                FFoliageTreeTile tile;
                tile.Layer = layerIndex;
                tile.FirstChunk = static_cast<u32>(m_Chunks.Num()) - 1u;
                tile.FirstRow = chunk.FirstRow;
                tile.FirstMoved = chunk.FirstMoved;
                tile.RootMin = rootMin;
                tile.RootMax = rootMax;
                m_Tiles.Add(tile);
            }
            FFoliageTreeTile& tile = m_Tiles.Last();
            ++tile.ChunkCount;
            tile.RowCount += span.Count;
            tile.MovedCount = static_cast<u32>(m_Moved.Num()) - tile.FirstMoved;
            tile.Plants += span.Count;
            tile.RootMin = glm::min(tile.RootMin, rootMin);
            tile.RootMax = glm::max(tile.RootMax, rootMax);
            tile.MaxScale = std::max(tile.MaxScale, chunk.MaxScale);
            tile.MaxHeightScale = std::max(tile.MaxHeightScale, chunk.MaxHeightScale);
        }
    }

    bool FFoliageTreeTable::Finish()
    {
        m_Header.LayerCount = static_cast<u32>(m_Layers.Num());
        m_Header.ChunkCount = static_cast<u32>(m_Chunks.Num());
        m_Header.RowCount = static_cast<u32>(m_Rows.Num());
        m_Header.MovedCount = static_cast<u32>(m_Moved.Num());
        m_Header.PlantCount = m_Header.RowCount;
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
        const u64 bytes = sizeof(*this) + m_Layers.GetAllocatedSize() + m_Chunks.GetAllocatedSize() + m_Rows.GetAllocatedSize() +
                          m_Moved.GetAllocatedSize() + m_Tiles.GetAllocatedSize() + m_LayerTiles.GetAllocatedSize();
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

    BoundingBox FFoliageTreeTable::GetTileBounds(const FFoliageTreeTile& tile) const
    {
        return FoliageTreeTable::PlantBounds(tile.RootMin, tile.RootMax, tile.MaxScale, tile.MaxHeightScale,
                                             m_Layers[static_cast<i32>(tile.Layer)]);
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
        if (chunk.GroundNormals[0] != 0u)
        {
            const f32 x = UnpackUnorm16(row.PlanXZ);
            const glm::vec3 low = glm::mix(UnpackGroundNormal(chunk.GroundNormals[0]), UnpackGroundNormal(chunk.GroundNormals[0] >> 16u), x);
            const glm::vec3 high = glm::mix(UnpackGroundNormal(chunk.GroundNormals[1]), UnpackGroundNormal(chunk.GroundNormals[1] >> 16u), x);
            out.GroundNormal = glm::normalize(glm::mix(low, high, UnpackUnorm16(row.PlanXZ >> 16u)));
        }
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

    u32 FFoliageTreeTable::GetChunkCapacity(u32 chunk) const
    {
        const u32 end = chunk + 1u < m_Header.ChunkCount ? m_Chunks[static_cast<i32>(chunk + 1u)].FirstRow : m_Header.RowCount;
        return end - m_Chunks[static_cast<i32>(chunk)].FirstRow;
    }

    u32 FFoliageTreeTable::GetTileOf(u32 chunk) const
    {
        const FFoliageTreeTile* first = m_Tiles.GetData();
        return static_cast<u32>(std::upper_bound(first, first + m_Tiles.Num(), chunk, [](u32 value, const FFoliageTreeTile& tile)
                                                 { return value < tile.FirstChunk; }) -
                                first) -
               1u;
    }

    bool FFoliageTreeTable::CanHold(u32 chunkIndex, const FoliagePlacement::Placement& plant, bool allowHeightChange) const
    {
        const FFoliageChunkRecord& chunk = m_Chunks[static_cast<i32>(chunkIndex)];
        const FFoliageLayerRecord& layer = m_Layers[static_cast<i32>(chunk.Layer())];
        const auto within = [](f32 value, f32 low, f32 range)
        {
            const f32 slack = 1.0e-5f * std::max(std::abs(low), std::abs(low + range));
            return value >= low - slack && value <= low + range + slack;
        };
        const glm::vec4& root = plant.m_Row.PositionScale;
        const f32 height = plant.m_Row.RotationHeight.y;
        const glm::vec4& tint = plant.m_Row.ColorAlpha;
        const glm::vec2 inChunk = glm::vec2(root.x, root.z) / layer.ChunkSize - glm::vec2(chunk.Cell & 0xffffu, chunk.Cell >> 16u);
        const u32 box = chunk.RootBox;
        const bool yOk = allowHeightChange ? std::isfinite(root.y) : within(root.y, chunk.YMin, chunk.YRange);
        return within(root.w, layer.ScaleMin, layer.ScaleRange) && within(height, layer.HeightMin, layer.HeightRange) &&
               yOk && within(std::max({ tint.r, tint.g, tint.b }), 0.0f, layer.TintScale) &&
               within(root.w, 0.0f, chunk.MaxScale) && within(root.w * height, 0.0f, chunk.MaxHeightScale) &&
               inChunk.x * 255.0f >= static_cast<f32>(box & 0xffu) && inChunk.y * 255.0f >= static_cast<f32>(box >> 8u & 0xffu) &&
               inChunk.x * 255.0f <= static_cast<f32>(box >> 16u & 0xffu) && inChunk.y * 255.0f <= static_cast<f32>(box >> 24u);
    }

    bool FFoliageTreeTable::RewriteChunk(u32 chunkIndex, std::span<const FSlot> slots)
    {
        FFoliageChunkRecord& chunk = m_Chunks[static_cast<i32>(chunkIndex)];
        FFoliageLayerRecord& layer = m_Layers[static_cast<i32>(chunk.Layer())];
        OLO_CORE_ASSERT(slots.size() <= GetChunkCapacity(chunkIndex), "FFoliageTreeTable: a chunk gets more plants than rows");

        // Check if any new or updated plant moved outside the chunk's vertical range.
        bool reencodeY = false;
        bool tileBoundsExpanded = false;
        f32 newYMin = chunk.YMin;
        f32 newYMax = chunk.YMin + chunk.YRange;
        for (const FSlot& from : slots)
        {
            if (from.From < 0 && from.Record)
            {
                const f32 y = from.Record->m_Position.y;
                if (y < newYMin || y > newYMax)
                {
                    newYMin = std::min(newYMin, y);
                    newYMax = std::max(newYMax, y);
                    reencodeY = true;
                }
            }
        }

        std::array<FFoliageTreeRow, FoliageTreeTable::kChunkPlants> rows{};
        glm::uvec2 survived(0u);
        if (reencodeY)
        {
            const f32 oldYMin = chunk.YMin;
            const f32 oldYRange = chunk.YRange;
            chunk.YMin = newYMin;
            chunk.YRange = std::max(newYMax - newYMin, 0.0f);
            FFoliageTreeTile& tile = m_Tiles[static_cast<i32>(GetTileOf(chunkIndex))];
            if (newYMin < tile.RootMin.y || newYMax > tile.RootMax.y)
            {
                tile.RootMin.y = std::min(tile.RootMin.y, newYMin);
                tile.RootMax.y = std::max(tile.RootMax.y, newYMax);
                tileBoundsExpanded = true;
            }
            for (u32 slot = 0; slot < static_cast<u32>(slots.size()); ++slot)
            {
                const FSlot& from = slots[slot];
                if (from.From >= 0)
                {
                    FFoliageTreeRow row = m_Rows[static_cast<i32>(chunk.FirstRow) + from.From];
                    const f32 canonicalY = from.Record
                                               ? from.Record->m_Position.y
                                               : (oldYMin + static_cast<f32>(row.HeightYaw & 0xffffu) / 65535.0f * oldYRange);
                    row.HeightYaw = PackUnorm16(Fraction(canonicalY, chunk.YMin, chunk.YRange)) | (row.HeightYaw & 0xffff0000u);
                    rows[slot] = row;
                    survived[static_cast<i32>(slot >> 5u)] |= 1u << (slot & 31u);
                }
                else
                {
                    rows[slot] = EncodeRow(TreeOf(*from.Record, from.Tint), layer, chunk);
                }
            }
        }
        else
        {
            for (u32 slot = 0; slot < static_cast<u32>(slots.size()); ++slot)
            {
                const FSlot& from = slots[slot];
                rows[slot] = from.From >= 0 ? m_Rows[static_cast<i32>(chunk.FirstRow) + from.From] : EncodeRow(TreeOf(*from.Record, from.Tint), layer, chunk);
                if (from.From >= 0)
                    survived[static_cast<i32>(slot >> 5u)] |= 1u << (slot & 31u);
            }
        }
        std::copy_n(rows.begin(), slots.size(), m_Rows.GetData() + chunk.FirstRow);
        // Nobody moved. The poses of an older rebuild are not looked at again.
        chunk.Survived[0] = survived.x;
        chunk.Survived[1] = survived.y;
        chunk.Moved[0] = chunk.Moved[1] = 0u;

        const u32 was = chunk.Count();
        const auto is = static_cast<u32>(slots.size());
        chunk.LayerCount = chunk.Layer() | is << 16u;
        layer.PlantCount += is - was;
        m_Tiles[static_cast<i32>(GetTileOf(chunkIndex))].Plants += is - was;
        m_Header.PlantCount += is - was;
        return tileBoundsExpanded;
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
