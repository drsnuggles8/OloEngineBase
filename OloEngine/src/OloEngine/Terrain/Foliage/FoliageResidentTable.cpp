#include "OloEnginePCH.h"
#include "FoliageResidentTable.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/RendererAPI.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <utility>

namespace OloEngine
{
    namespace
    {
        // The cull (FoliageCullCommon.glsl) and the draws (GPUSceneFoliage.glsl) both read it at 19.
        constexpr u32 kTableBinding = 19;

        [[nodiscard]] u64 KeyOf(std::span<const f32> reaches, f32 minStretch)
        {
            u64 key = 0xcbf29ce484222325ull;
            const auto mix = [&key](f32 value)
            { key = (key ^ std::bit_cast<u32>(value)) * 0x100000001b3ull; };
            for (const f32 reach : reaches)
                mix(reach);
            mix(minStretch);
            return key;
        }
    } // namespace

    // ── FFoliageTileResidency ─────────────────────────────────────────────────

    void FFoliageTileResidency::Reset(const FFoliageTreeTable& table)
    {
        m_Tiles.Reset();
        m_Tiles.SetNum(table.GetTiles().Num());
        for (i32 i = 0; i < m_Tiles.Num(); ++i)
            m_Tiles[i].Rows = table.GetTiles()[i].RowCount;
        m_Requests = {};
        m_Free.Reset();
        m_PoolRows = 0;
        m_ResidentRows = 0;
    }

    void FFoliageTileResidency::Recount()
    {
        // The requests stay live, so nothing they use is replaced; each is counted again.
        for (FRequest& request : m_Requests)
            request.Key = 0;
    }

    bool FFoliageTileResidency::Needs(const FFoliageTreeTable& table, u32 tile, const FRequest& request)
    {
        const FFoliageTreeTile& square = table.GetTiles()[static_cast<i32>(tile)];
        const f32 reach = square.Layer < static_cast<u32>(request.Reaches.Num()) ? request.Reaches[static_cast<i32>(square.Layer)] : -1.0f;
        if (reach < 0.0f)
            return false;
        // The chunk cull's test, for the nearest point an eye that has not been counted again
        // can stand at. Written so that a NaN keeps the tile.
        const BoundingBox box = table.GetTileBounds(square);
        const f32 distance = glm::length(glm::clamp(request.Eye.Position, box.Min, box.Max) - request.Eye.Position);
        return !((distance - kStepMetres) * request.Eye.MinStretch > reach);
    }

    bool FFoliageTileResidency::IsNeeded(const FFoliageTreeTable& table, u32 tile, u64 frame) const
    {
        for (const FRequest& request : m_Requests)
            if (request.Used && request.LastFrame + kKeepFrames >= frame && Needs(table, tile, request))
                return true;
        return false;
    }

    bool FFoliageTileResidency::TryPlace(u32 tile)
    {
        FTileState& state = m_Tiles[static_cast<i32>(tile)];
        const u32 rows = state.Rows + state.MovedRows;
        for (i32 i = 0; i < m_Free.Num(); ++i)
        {
            FRange& range = m_Free[i];
            if (range.Count < rows)
                continue;
            state.FirstRow = range.First;
            range.First += rows;
            range.Count -= rows;
            if (range.Count == 0)
                m_Free.RemoveAt(i);
            m_ResidentRows += rows;
            return true;
        }
        return false;
    }

    void FFoliageTileResidency::Release(u32 first, u32 count)
    {
        if (count == 0)
            return;
        m_ResidentRows -= count;
        i32 at = 0;
        while (at < m_Free.Num() && m_Free[at].First < first)
            ++at;
        const bool joinsBefore = at > 0 && m_Free[at - 1].First + m_Free[at - 1].Count == first;
        const bool joinsAfter = at < m_Free.Num() && first + count == m_Free[at].First;
        if (joinsBefore)
        {
            m_Free[at - 1].Count += count + (joinsAfter ? m_Free[at].Count : 0u);
            if (joinsAfter)
                m_Free.RemoveAt(at);
        }
        else if (joinsAfter)
        {
            m_Free[at].First = first;
            m_Free[at].Count += count;
        }
        else
        {
            m_Free.Insert({ first, count }, at);
        }
    }

    void FFoliageTileResidency::Evict(u32 tile, FChange& out)
    {
        FTileState& state = m_Tiles[static_cast<i32>(tile)];
        Release(state.FirstRow, state.Rows + state.MovedRows);
        state.FirstRow = FoliageTreeTable::kNotResident;
        state.MovedRows = 0;
        out.Evicted.Add(tile);
    }

    void FFoliageTileResidency::ReleaseMoved()
    {
        for (FTileState& state : m_Tiles)
        {
            if (state.MovedRows == 0)
                continue;
            Release(state.FirstRow + state.Rows, state.MovedRows);
            state.MovedRows = 0;
        }
    }

    TArray<FFoliageTileResidency::FEye> FFoliageTileResidency::GetLiveEyes(u64 frame) const
    {
        TArray<FEye> eyes;
        for (const FRequest& request : m_Requests)
            if (request.Used && request.LastFrame + kKeepFrames >= frame)
                eyes.Add(request.Eye);
        return eyes;
    }

    void FFoliageTileResidency::Require(const FFoliageTreeTable& table, const FEye& eye, std::span<const f32> reaches, u64 frame,
                                        bool withMoved, FChange& out)
    {
        OLO_PROFILE_FUNCTION();
        out = {};
        const u64 key = KeyOf(reaches, eye.MinStretch);
        for (FRequest& request : m_Requests)
        {
            // Only while it is live: the tiles of one that stopped asking may be someone else's now.
            if (request.Used && request.LastFrame + kKeepFrames >= frame && request.Key == key &&
                glm::length(request.Eye.Position - eye.Position) <= kStepMetres)
            {
                request.LastFrame = frame;
                return;
            }
        }

        // Take a free place, or that of the view that asked longest ago. A camera that moved leaves
        // its last place live for a few frames, which is what keeps the plants of the
        // frames in flight where they are.
        FRequest* request = &m_Requests[0];
        for (FRequest& old : m_Requests)
            if (!old.Used ? request->Used : request->Used && old.LastFrame < request->LastFrame)
                request = &old;
        request->Used = true;
        request->Eye = eye;
        request->Key = key;
        request->LastFrame = frame;
        request->Reaches.Reset();
        const u32 allRows = table.GetHeader().RowCount;
        const bool whole = KeepsWhole(table);
        for (const f32 reach : reaches)
            request->Reaches.Add(whole && reach >= 0.0f ? std::numeric_limits<f32>::max() : reach);

        TArray<u32> missing;
        for (i32 i = 0; i < m_Tiles.Num(); ++i)
        {
            if (!Needs(table, static_cast<u32>(i), *request))
                continue;
            m_Tiles[i].LastNeeded = frame;
            if (m_Tiles[i].FirstRow == FoliageTreeTable::kNotResident)
            {
                m_Tiles[i].MovedRows = withMoved ? 2u * table.GetTiles()[i].MovedCount : 0u;
                missing.Add(static_cast<u32>(i));
            }
        }
        if (missing.IsEmpty())
            return;

        // Into free rows, then into those of the tiles no view needs, the longest unneeded first.
        TArray<u32> spare;
        bool listedSpare = false;
        i32 placed = 0;
        while (placed < missing.Num())
        {
            if (TryPlace(missing[placed]))
            {
                out.Placed.Add(missing[placed++]);
                continue;
            }
            if (!listedSpare)
            {
                listedSpare = true;
                for (i32 i = 0; i < m_Tiles.Num(); ++i)
                    if (m_Tiles[i].FirstRow != FoliageTreeTable::kNotResident && !IsNeeded(table, static_cast<u32>(i), frame))
                        spare.Add(static_cast<u32>(i));
                // Last out first, off the end.
                std::ranges::stable_sort(spare, [this](u32 a, u32 b)
                                         { return m_Tiles[static_cast<i32>(a)].LastNeeded > m_Tiles[static_cast<i32>(b)].LastNeeded; });
            }
            if (spare.IsEmpty())
                break;
            Evict(spare.Last(), out);
            spare.Pop();
        }
        if (placed == missing.Num())
            return;

        // The pool is too small, or too broken up. Lay out what is needed again, in table order,
        // with room for as much again as half of it.
        out = {};
        out.Resized = true;
        for (const u32 tile : missing)
            if (FTileState& state = m_Tiles[static_cast<i32>(tile)]; state.FirstRow == FoliageTreeTable::kNotResident)
                state.FirstRow = 0; // any row: the layout below sets it
        u64 needed = 0;
        for (i32 i = 0; i < m_Tiles.Num(); ++i)
        {
            FTileState& state = m_Tiles[i];
            if (state.FirstRow == FoliageTreeTable::kNotResident)
                continue;
            if (!IsNeeded(table, static_cast<u32>(i), frame))
            {
                state.FirstRow = FoliageTreeTable::kNotResident;
                state.MovedRows = 0;
                out.Evicted.Add(static_cast<u32>(i));
                continue;
            }
            state.FirstRow = static_cast<u32>(needed);
            needed += state.Rows + state.MovedRows;
            out.Placed.Add(static_cast<u32>(i));
        }
        const u64 roomy = std::max<u64>(needed + needed / 2u, needed + 4096u);
        m_PoolRows = static_cast<u32>(std::min<u64>(std::max<u64>(needed, std::min<u64>(roomy, allRows)), std::numeric_limits<u32>::max()));
        m_ResidentRows = static_cast<u32>(needed);
        m_Free.Reset();
        if (needed < m_PoolRows)
            m_Free.Add({ static_cast<u32>(needed), m_PoolRows - static_cast<u32>(needed) });
    }

    // ── FFoliageResidentTable ─────────────────────────────────────────────────

    u64 FFoliageResidentTable::GetChunkBytes() const
    {
        return m_Source ? m_Source->GetChunkBytes() : 0u;
    }

    u64 FFoliageResidentTable::GetGpuBytes() const
    {
        return m_Buffer ? m_Buffer->GetSize() : 0u;
    }

    void FFoliageResidentTable::SetSource(const Ref<FFoliageTreeTable>& source)
    {
        DropBuffer();
        m_Source = source;
    }

    void FFoliageResidentTable::DropBuffer()
    {
        Retire();
        m_Staging.Empty();
        m_Writes.Reset();
        m_Written = 0;
        m_WriteCursor = 0;
    }

    void FFoliageResidentTable::Retire()
    {
        // The draws recorded so far may name the buffer; it goes once the frame has.
        if (!m_Buffer)
            return;
        m_Retired.Add(std::move(m_Buffer));
        m_RetiredAt.Add(m_LastFrame);
        m_Buffer.Reset();
    }

    void FFoliageResidentTable::ReleaseRetired(u64 frame)
    {
        for (i32 i = m_Retired.Num() - 1; i >= 0; --i)
            if (m_RetiredAt[i] + FFoliageTileResidency::kKeepFrames < frame)
            {
                m_Retired.RemoveAtSwap(i);
                m_RetiredAt.RemoveAtSwap(i);
            }
    }

    bool FFoliageResidentTable::Allocate()
    {
        const u64 bytes = m_Source->GetChunkBytes() + static_cast<u64>(m_Residency.GetPoolRows()) * sizeof(FFoliageTreeRow);
        try
        {
            if (bytes <= std::numeric_limits<u32>::max())
            {
                // The table of a large forest can exceed
                // Vulkan's whole frame arena. Upload into the persistent SSBO in
                // command order, including when a rebuild spans multiple frames.
                // GL uploads are ordered already. Keep the resident draw hint:
                // a streaming hint made every Navi 10 cull read about 5x slower.
                const auto usage = RendererAPI::GetAPI() == RendererAPI::API::Vulkan
                                       ? StorageBufferUsage::StreamCommandOrdered
                                       : StorageBufferUsage::DynamicDraw;
                m_Buffer = StorageBuffer::Create(static_cast<u32>(bytes), kTableBinding, usage);
            }
        }
        catch (const std::exception& error)
        {
            OLO_CORE_ERROR("FFoliageResidentTable: {} byte tree table allocation failed: {}", bytes, error.what());
            m_Buffer.Reset();
            return false;
        }
        if (m_Buffer && m_Buffer->GetRHIHandle().IsValid())
            return true;
        OLO_CORE_ERROR("FFoliageResidentTable: could not allocate the {} byte tree table", bytes);
        m_Buffer.Reset();
        return false;
    }

    void FFoliageResidentTable::Stage(u64 offset, const void* data, u64 bytes)
    {
        if (bytes == 0)
            return;
        const auto first = static_cast<u64>(m_Staging.Num());
        m_Staging.Append(static_cast<const u8*>(data), static_cast<i64>(bytes));
        if (m_Writes.Num() > m_Written && m_Writes.Last().Offset + m_Writes.Last().Bytes == offset)
            m_Writes.Last().Bytes += bytes;
        else
            m_Writes.Add({ offset, first, bytes });
    }

    void FFoliageResidentTable::StageHeader()
    {
        FFoliageTreeTableHeader header = m_Source->GetHeader();
        constexpr u32 kWord = sizeof(u32);
        header.LayerOffset = 0;
        header.ChunkOffset = header.LayerCount * static_cast<u32>(sizeof(FFoliageLayerRecord) / kWord);
        header.RowOffset = header.ChunkOffset + header.ChunkCount * static_cast<u32>(sizeof(FFoliageChunkRecord) / kWord);
        header.MovedOffset = header.RowOffset; // moved poses lie in the pool, counted in its rows
        Stage(0, &header, sizeof(header));
    }

    void FFoliageResidentTable::StageChunk(u32 tileIndex, u32 index)
    {
        const FFoliageTreeTile& tile = m_Source->GetTiles()[static_cast<i32>(tileIndex)];
        const u32 firstRow = m_Residency.GetFirstRow(tileIndex);
        FFoliageChunkRecord chunk = m_Source->GetChunks()[static_cast<i32>(index)];
        if (firstRow == FoliageTreeTable::kNotResident)
            chunk.FirstRow = FoliageTreeTable::kNotResident;
        else
            chunk.FirstRow = firstRow + (chunk.FirstRow - tile.FirstRow);
        // The poses lie behind the tile's plants, two rows each. Without them a plant
        // starts at rest where it stands now.
        if (m_Residency.HasMoved(tileIndex))
            chunk.FirstMoved = firstRow + tile.RowCount + 2u * (chunk.FirstMoved - tile.FirstMoved);
        else
            chunk.Moved[0] = chunk.Moved[1] = 0u;
        Stage(sizeof(FFoliageTreeTableHeader) + static_cast<u64>(m_Source->GetHeader().LayerCount) * sizeof(FFoliageLayerRecord) +
                  static_cast<u64>(index) * sizeof(FFoliageChunkRecord),
              &chunk, sizeof(chunk));
    }

    void FFoliageResidentTable::StageChunks(u32 tileIndex)
    {
        const FFoliageTreeTile& tile = m_Source->GetTiles()[static_cast<i32>(tileIndex)];
        for (u32 i = 0; i < tile.ChunkCount; ++i)
            StageChunk(tileIndex, tile.FirstChunk + i);
    }

    void FFoliageResidentTable::StageRows(u32 tileIndex)
    {
        static_assert(sizeof(FFoliageMovedPose) == 2 * sizeof(FFoliageTreeRow));
        const FFoliageTreeTile& tile = m_Source->GetTiles()[static_cast<i32>(tileIndex)];
        const u64 at = m_Source->GetChunkBytes() + static_cast<u64>(m_Residency.GetFirstRow(tileIndex)) * sizeof(FFoliageTreeRow);
        Stage(at, m_Source->GetRows().GetData() + tile.FirstRow, static_cast<u64>(tile.RowCount) * sizeof(FFoliageTreeRow));
        if (m_Residency.HasMoved(tileIndex))
            Stage(at + static_cast<u64>(tile.RowCount) * sizeof(FFoliageTreeRow), m_Source->GetMovedPoses().GetData() + tile.FirstMoved,
                  static_cast<u64>(tile.MovedCount) * sizeof(FFoliageMovedPose));
    }

    void FFoliageResidentTable::StageChange(const FFoliageTileResidency::FChange& change)
    {
        if (change.Resized)
        {
            StageHeader();
            Stage(sizeof(FFoliageTreeTableHeader), m_Source->GetLayers().GetData(), static_cast<u64>(m_Source->GetLayers().Num()) * sizeof(FFoliageLayerRecord));
            for (i32 tile = 0; tile < m_Source->GetTiles().Num(); ++tile)
                StageChunks(static_cast<u32>(tile));
        }
        else
        {
            for (const u32 tile : change.Evicted)
                StageChunks(tile);
            for (const u32 tile : change.Placed)
                StageChunks(tile);
        }
        for (const u32 tile : change.Placed)
            StageRows(tile);
    }

    bool FFoliageResidentTable::Create(const Ref<FFoliageTreeTable>& source, std::span<const f32> reaches,
                                       std::span<const FFoliageTileResidency::FEye> eyes, u64 frame)
    {
        OLO_PROFILE_FUNCTION();
        // The outgoing buffer may have been drawn from until now, whether or not anyone called Require.
        m_LastFrame = std::max(m_LastFrame, frame);
        SetSource(source);
        ReleaseRetired(frame);
        if (!source || source->GetHeader().RowCount == 0)
            return false;
        m_Residency.Reset(*source);
        m_LastFrame = frame;
        m_FirstUse = 0;
        m_MovedReleased = false;
        FFoliageTileResidency::FChange change;
        for (const auto& eye : eyes)
            m_Residency.Require(*source, eye, reaches, frame, true, change);
        // A table that is kept whole needs no eye. Any other without one gets its chunks now and
        // its plants with the first view.
        if (eyes.empty() && m_Residency.KeepsWhole(*source))
            m_Residency.Require(*source, {}, reaches, frame, true, change);
        // The tiles were only placed so far; write the final layout once.
        change = {};
        change.Resized = true;
        for (i32 tile = 0; tile < source->GetTiles().Num(); ++tile)
            if (m_Residency.GetFirstRow(static_cast<u32>(tile)) != FoliageTreeTable::kNotResident)
                change.Placed.Add(static_cast<u32>(tile));
        std::ranges::sort(change.Placed, {}, [this](u32 tile)
                          { return m_Residency.GetFirstRow(tile); });
        if (!Allocate())
            return false;
        StageChange(change);
        return true;
    }

    bool FFoliageResidentTable::CreateWhole(const Ref<FFoliageTreeTable>& source, u64 frame)
    {
        if (!source)
            return false;
        TArray<f32> reaches;
        reaches.Init(std::numeric_limits<f32>::max(), source->GetLayers().Num());
        const FFoliageTileResidency::FEye anywhere;
        return Create(source, { reaches.GetData(), static_cast<sizet>(reaches.Num()) }, { &anywhere, 1 }, frame) &&
               Advance(std::numeric_limits<u64>::max());
    }

    bool FFoliageResidentTable::Advance(u64 maxBytes)
    {
        OLO_PROFILE_FUNCTION();
        if (!m_Buffer)
            return false;
        while (m_Written < m_Writes.Num() && maxBytes > 0)
        {
            const FWrite& write = m_Writes[m_Written];
            const u64 bytes = std::min(write.Bytes - m_WriteCursor, maxBytes);
            if (!RenderCommand::TryUploadBufferSubData(m_Buffer->GetRHIHandle(), write.Offset + m_WriteCursor, bytes,
                                                       m_Staging.GetData() + write.First + m_WriteCursor))
            {
                OLO_CORE_ERROR("FFoliageResidentTable: a {} byte write at {} of the tree table failed", bytes, write.Offset + m_WriteCursor);
                return false;
            }
            maxBytes -= bytes;
            m_WriteCursor += bytes;
            if (m_WriteCursor == write.Bytes)
            {
                ++m_Written;
                m_WriteCursor = 0;
            }
        }
        if (m_Written == m_Writes.Num())
        {
            m_Staging.Empty();
            m_Writes.Reset();
            m_Written = 0;
        }
        return true;
    }

    bool FFoliageResidentTable::Require(const FFoliageTileResidency::FEye& eye, std::span<const f32> reaches, u64 frame)
    {
        if (!IsValid())
            return false;
        m_LastFrame = frame;
        ReleaseRetired(frame);
        // The poses from before a rebuild are read in the first frame that draws it, which can be
        // many frames after the rebuild started to fill this table.
        if (m_FirstUse == 0)
            m_FirstUse = std::max<u64>(frame, 1u);
        if (!m_MovedReleased && m_FirstUse + FFoliageTileResidency::kKeepFrames < frame)
        {
            m_MovedReleased = true;
            m_Residency.ReleaseMoved();
        }
        FFoliageTileResidency::FChange change;
        m_Residency.Require(*m_Source, eye, reaches, frame, false, change);
        if (change.IsEmpty())
            return true;
        if (change.Resized)
        {
            OLO_CORE_INFO("Foliage: the plants near the camera need {} rows of the tree table; making room for {} of {} on the GPU.",
                          m_Residency.GetResidentRows(), m_Residency.GetPoolRows(), m_Source->GetHeader().RowCount);
            Retire();
            if (!Allocate())
                return false;
        }
        StageChange(change);
        if (Advance(std::numeric_limits<u64>::max()))
            return true;
        DropBuffer();
        return false;
    }

    bool FFoliageResidentTable::WriteLayer(u32 layer)
    {
        if (!IsValid() || layer >= m_Source->GetHeader().LayerCount)
            return false;
        // The boxes of the layer's tiles changed with it, so what each eye needs may have too.
        m_Residency.Recount();
        Stage(sizeof(FFoliageTreeTableHeader) + static_cast<u64>(layer) * sizeof(FFoliageLayerRecord),
              &m_Source->GetLayers()[static_cast<i32>(layer)], sizeof(FFoliageLayerRecord));
        if (Advance(std::numeric_limits<u64>::max()))
            return true;
        DropBuffer();
        return false;
    }

    bool FFoliageResidentTable::WriteChunks(std::span<const u32> chunks, bool tileBoundsChanged)
    {
        if (!IsValid())
            return false;
        if (tileBoundsChanged)
            m_Residency.Recount();
        StageHeader();
        for (const u32 index : chunks)
        {
            const u32 tileIndex = m_Source->GetTileOf(index);
            StageChunk(tileIndex, index);
            const u32 firstRow = m_Residency.GetFirstRow(tileIndex);
            if (firstRow == FoliageTreeTable::kNotResident)
                continue;
            const FFoliageChunkRecord& chunk = m_Source->GetChunks()[static_cast<i32>(index)];
            const u32 inTile = chunk.FirstRow - m_Source->GetTiles()[static_cast<i32>(tileIndex)].FirstRow;
            Stage(m_Source->GetChunkBytes() + static_cast<u64>(firstRow + inTile) * sizeof(FFoliageTreeRow),
                  m_Source->GetRows().GetData() + chunk.FirstRow, static_cast<u64>(chunk.Count()) * sizeof(FFoliageTreeRow));
        }
        if (Advance(std::numeric_limits<u64>::max()))
            return true;
        DropBuffer();
        return false;
    }
} // namespace OloEngine
