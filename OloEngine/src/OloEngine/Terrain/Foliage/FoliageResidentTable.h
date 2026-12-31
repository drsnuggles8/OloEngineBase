#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Terrain/Foliage/FoliageTreeTable.h"

#include <glm/glm.hpp>
#include <array>
#include <span>

namespace OloEngine
{
    // Which tiles of a tree table have their plants on the GPU, and at which rows of the pool
    // that holds them (issue #2092). CPU only: FFoliageResidentTable does the writing.
    //
    // Every view of a frame, the shadow views included, measures a layer's reach from the MAIN eye, so
    // what an eye needs is every tile within its layer's reach. A tile stays until its rows are
    // wanted for another one, so going back and forth uploads nothing.
    class FFoliageTileResidency
    {
      public:
        // The main eye of a view, in the terrain's local space, and the least the terrain
        // transform stretches any direction (FoliageGPUCuller::ViewInputs).
        struct FEye
        {
            glm::vec3 Position{};
            f32 MinStretch = 1.0f;
        };

        struct FChange
        {
            // Tiles that got rows, in the order of their rows, and tiles that lost theirs.
            TArray<u32> Placed;
            TArray<u32> Evicted;
            // The pool changed size, so every tile that has rows is in Placed at a new place.
            bool Resized = false;

            [[nodiscard]] bool IsEmpty() const
            {
                return Placed.IsEmpty() && Evicted.IsEmpty() && !Resized;
            }
        };

        // An eye is looked at again once it is this far from where its tiles were last counted.
        // They are counted for every point that near, so no tile is ever late.
        static constexpr f32 kStepMetres = 8.0f;
        // A view that has not asked for this many frames gives its tiles up. Within a frame,
        // and for the frames still in flight behind it, nothing that a view uses is replaced.
        static constexpr u64 kKeepFrames = 4;
        static constexpr sizet kMaxEyes = 8;
        // A table this small (4 MB) is kept whole: streaming it would save nothing worth having.
        static constexpr u32 kKeepWholeRows = 256u * 1024u;

        void Reset(const FFoliageTreeTable& table);
        void SetKeepWholeRows(u32 rows)
        {
            m_KeepWholeRows = rows;
        }
        [[nodiscard]] bool KeepsWhole(const FFoliageTreeTable& table) const
        {
            return table.GetHeader().RowCount <= m_KeepWholeRows;
        }
        // Forget what was counted: a layer's plants now occupy more or less than they did.
        void Recount();

        // After this every plant of `table` within its layer's reach of `eye` is resident. `reaches`
        // holds one world distance a layer, below 0 for a layer that is not drawn.
        //
        // `withMoved` gives a new tile rows for its moved poses as well, two each, right behind
        // its plants.
        void Require(const FFoliageTreeTable& table, const FEye& eye, std::span<const f32> reaches, u64 frame, bool withMoved,
                     FChange& out);
        // The moved poses have been drawn from; their rows are free for plants.
        void ReleaseMoved();
        // The eyes that asked lately, for a table that replaces this one.
        [[nodiscard]] TArray<FEye> GetLiveEyes(u64 frame) const;

        // FoliageTreeTable::kNotResident when the tile's plants are not on the GPU.
        [[nodiscard]] u32 GetFirstRow(u32 tile) const
        {
            return m_Tiles[static_cast<i32>(tile)].FirstRow;
        }
        [[nodiscard]] bool HasMoved(u32 tile) const
        {
            return m_Tiles[static_cast<i32>(tile)].MovedRows != 0u;
        }
        [[nodiscard]] u32 GetPoolRows() const
        {
            return m_PoolRows;
        }
        [[nodiscard]] u32 GetResidentRows() const
        {
            return m_ResidentRows;
        }

      private:
        struct FTileState
        {
            u32 FirstRow = FoliageTreeTable::kNotResident;
            u32 Rows = 0;
            u32 MovedRows = 0;
            u64 LastNeeded = 0;
        };
        struct FRequest
        {
            FEye Eye;
            u64 Key = 0;
            u64 LastFrame = 0;
            bool Used = false;
            TArray<f32> Reaches;
        };
        struct FRange
        {
            u32 First = 0;
            u32 Count = 0;
        };

        [[nodiscard]] static bool Needs(const FFoliageTreeTable& table, u32 tile, const FRequest& request);
        [[nodiscard]] bool IsNeeded(const FFoliageTreeTable& table, u32 tile, u64 frame) const;
        [[nodiscard]] bool TryPlace(u32 tile);
        void Release(u32 first, u32 count);
        void Evict(u32 tile, FChange& out);

        TArray<FTileState> m_Tiles;
        std::array<FRequest, kMaxEyes> m_Requests;
        TArray<FRange> m_Free; // by First, never touching
        u32 m_PoolRows = 0;
        u32 m_ResidentRows = 0; // moved poses included
        u32 m_KeepWholeRows = kKeepWholeRows;
    };

    template<>
    struct TIsTriviallyRelocatable<FFoliageTileResidency::FEye>
    {
        static constexpr bool Value = true;
    };

    // The tree table on the GPU: the header, the layers and the chunks whole, and behind them a pool
    // with the plants of the resident tiles. A chunk whose plants are not there costs its
    // 64 bytes; the cull rejects it and a ref into it draws nothing.
    //
    // Every write goes into the frame's command order, so a draw recorded before it still
    // reads what was there.
    class FFoliageResidentTable
    {
      public:
        // Starts a table with what `eyes` need. The buffer's content is only complete once
        // Advance has said so. False, and logged, when there is nothing to draw or no memory.
        [[nodiscard]] bool Create(const Ref<FFoliageTreeTable>& source, std::span<const f32> reaches,
                                  std::span<const FFoliageTileResidency::FEye> eyes, u64 frame);
        // Everything resident and written, for a table that is replaced as a whole (ground cover, tests).
        [[nodiscard]] bool CreateWhole(const Ref<FFoliageTreeTable>& source, u64 frame = 0);
        // Writes up to `maxBytes` of what is waiting. False when a transfer failed.
        [[nodiscard]] bool Advance(u64 maxBytes);
        [[nodiscard]] bool IsWritten() const
        {
            return m_Buffer && m_Written == m_Writes.Num();
        }

        // Tests stream a small forest with 0.
        void SetKeepWholeRowsForTesting(u32 rows)
        {
            m_Residency.SetKeepWholeRows(rows);
        }

        // Keep the CPU table with no buffer: Create runs again with the next view.
        void SetSource(const Ref<FFoliageTreeTable>& source);
        void DropBuffer();

        // Makes what `eye` needs resident and writes it. False when a write failed; the buffer
        // is dropped then, because a half-written table draws plants that do not exist.
        [[nodiscard]] bool Require(const FFoliageTileResidency::FEye& eye, std::span<const f32> reaches, u64 frame);
        // The layer's record changed: its plants occupy more or less than they did.
        [[nodiscard]] bool WriteLayer(u32 layer);
        // A clearing edit rewrote these chunks of the CPU table (FFoliageTreeTable::RewriteChunk).
        // Pass `tileBoundsChanged = true` when any tile expanded its bounds so cached residency requests recount.
        [[nodiscard]] bool WriteChunks(std::span<const u32> chunks, bool tileBoundsChanged = false);

        [[nodiscard]] bool IsValid() const
        {
            return m_Source && m_Buffer;
        }
        [[nodiscard]] const Ref<FFoliageTreeTable>& GetSource() const
        {
            return m_Source;
        }
        [[nodiscard]] RHI::ResourceHandle GetHandle() const
        {
            return m_Buffer ? m_Buffer->GetRHIHandle() : RHI::NullResource;
        }
        [[nodiscard]] const FFoliageTileResidency& GetResidency() const
        {
            return m_Residency;
        }
        // The buffer's size, and what of it is not plants.
        [[nodiscard]] u64 GetGpuBytes() const;
        [[nodiscard]] u64 GetChunkBytes() const;
        [[nodiscard]] u64 GetStagingBytes() const
        {
            return static_cast<u64>(m_Staging.Num());
        }

      private:
        struct FWrite
        {
            u64 Offset = 0; // in the buffer
            u64 First = 0;  // in m_Staging
            u64 Bytes = 0;
        };

        [[nodiscard]] bool Allocate();
        void Retire();
        void ReleaseRetired(u64 frame);
        void Stage(u64 offset, const void* data, u64 bytes);
        void StageChange(const FFoliageTileResidency::FChange& change);
        void StageHeader();
        void StageChunk(u32 tile, u32 chunk);
        void StageChunks(u32 tile);
        void StageRows(u32 tile);

        Ref<FFoliageTreeTable> m_Source;
        Ref<StorageBuffer> m_Buffer;
        FFoliageTileResidency m_Residency;
        // A buffer this frame's recorded draws may still name.
        TArray<Ref<StorageBuffer>> m_Retired;
        TArray<u64> m_RetiredAt;
        u64 m_LastFrame = 0;
        u64 m_FirstUse = 0; // the frame of the first Require; 0 = none yet
        bool m_MovedReleased = false;

        TArray64<u8> m_Staging;
        TArray<FWrite> m_Writes;
        i32 m_Written = 0;     // writes finished
        u64 m_WriteCursor = 0; // bytes of the write after them
    };
} // namespace OloEngine
