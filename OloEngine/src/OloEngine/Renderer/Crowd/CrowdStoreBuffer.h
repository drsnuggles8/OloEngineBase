#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/StorageBuffer.h"

#include <optional>
#include <span>
#include <unordered_map>

namespace OloEngine
{
    // Hands out ranges of a region that only grows at its end: first fit,
    // neighbours merge when they are freed. Counts are records.
    class CrowdRecordRanges
    {
      public:
        [[nodiscard]] std::optional<u32> Allocate(u32 count);
        [[nodiscard]] bool Fits(u32 count) const;
        void Free(u32 first, u32 count);
        void Grow(u32 capacity);
        [[nodiscard]] u32 Capacity() const
        {
            return m_Capacity;
        }
        [[nodiscard]] u32 Used() const
        {
            return m_Used;
        }
        // One past the last record in use: what a move of the region copies.
        [[nodiscard]] u32 End() const;

      private:
        struct Range
        {
            u32 First = 0;
            u32 Count = 0;
        };
        TArray<Range> m_Free; // sorted by First, never touching
        u32 m_Capacity = 0;
        u32 m_Used = 0;
    };

    // The one buffer a crowd renderer's draws read (#1928): this frame's lists
    // of surviving members, then the pose store, then the posed vertex tables.
    //
    //   | lists of every body, tier and view | bone poses | vertex tables |
    //
    // One buffer, because the draws have one storage binding for all of it. A
    // draw binds the range from its own list to the end, so instances[0] is
    // the list's first member and the store is behind it, once for all bodies.
    // Pose addresses are relative to that list.
    //
    // The lists last a frame. The store belongs to the world: poses stay while
    // a body plays their clip, tables until the limit pushes out one that no
    // frame has drawn for a while.
    class CrowdStoreBuffer
    {
      public:
        // A list starts on a boundary every backend can bind a range at.
        static constexpr u32 kListAlignment = 16;
        static_assert(kListAlignment * sizeof(InstanceData) % 256u == 0u);
        // The limit of the vertex tables, and how long a table must have gone
        // undrawn before another may take its place. A working set above the
        // limit then keeps what it has instead of rebuilding every frame.
        static constexpr u32 kTableLimitBytes = 96u * 1024u * 1024u;
        static constexpr u64 kTableIdleFrames = 60;
        // What the store may hold at any moment, with the buffers it has just
        // replaced: they stay until the frames that drew from them are done, so
        // every step of a growth counts. The rest of the crowd's 300 MiB
        // (docs/analysis/crowd-clip-store-1748.md) is the culls'. Tables only
        // grow within it, and they go when the lists or poses need the room.
        static constexpr u64 kResidentLimitBytes = 256u * 1024u * 1024u;
        // Frames until a replaced buffer's memory is back: two held here, two
        // in flight, one for the frame it was replaced in.
        static constexpr u64 kReplacedFrames = 5;
        // After the device had no memory: frames before the store asks again.
        static constexpr u64 kRetryFrames = 60;

        struct Table
        {
            u32 Offset = 0; // records from TableBase()
            u32 Stride = 0; // records per frame; zero is no table
        };

        // First call of a physical frame: the last frame's lists are free, and
        // so is what was released during it.
        void BeginFrame(u64 serial);

        // Gives the memory back. For an owner without bodies.
        void Clear();

        // Space for `records` list entries of this frame. Growing moves the
        // store to a new buffer; draws recorded before keep the old one. This
        // and StorePoses can take every table away to make room (see
        // TableGeneration). Without memory for the growth they return nothing,
        // and what the store held stays as it was.
        [[nodiscard]] std::optional<u32> AllocateLists(u32 records);

        [[nodiscard]] std::optional<u32> StorePoses(std::span<const InstanceData> records);
        void FreePoses(u32 first, u32 count);

        // Whether a table of this size can be stored now, so that nobody poses
        // vertices that have nowhere to go. Grows the region up to its limit,
        // once a frame, for everything the last frame asked for in vain, and only
        // when the lists and poses have stopped growing: each step copies the
        // whole store. Above the limit it pushes out tables nobody draws, whose
        // space is free from the next frame on. Ask once a frame for a table.
        enum class Room : u8
        {
            Now,
            Later, // the store is still growing, or a table was pushed out for it
            Full   // every table is in use, or the device has no memory
        };
        [[nodiscard]] Room FindTableRoom(u32 records);
        // The table's name, or zero when it could not be stored.
        [[nodiscard]] u64 StoreTable(std::span<const InstanceData> records, u32 stride);
        // The table for this frame's draws, or none once it was evicted.
        [[nodiscard]] Table UseTable(u64 table);
        // The same without claiming it for this frame, for a pose that is only
        // the previous one of a member that changed its clip.
        [[nodiscard]] Table PeekTable(u64 table) const;
        void FreeTable(u64 table);
        // Changes when all tables were dropped at once. A Table read before
        // then names a place that is gone.
        [[nodiscard]] u64 TableGeneration() const
        {
            return m_TableGeneration;
        }

        [[nodiscard]] RHI::ResourceHandle Handle() const
        {
            return m_Buffer ? m_Buffer->GetRHIHandle() : RHI::ResourceHandle{};
        }
        [[nodiscard]] u32 PoseBase() const
        {
            return m_ListCapacity;
        }
        [[nodiscard]] u32 TableBase() const
        {
            return m_ListCapacity + m_Poses.Capacity();
        }
        [[nodiscard]] u32 Records() const
        {
            return TableBase() + m_Tables.Capacity();
        }

        struct Stats
        {
            u64 ListBytes = 0; // reserved
            u64 PoseBytes = 0; // in use
            u64 TableBytes = 0;
            u64 BufferBytes = 0;   // the whole allocation
            u64 ResidentBytes = 0; // with the replaced buffers that are still alive
            u64 PeakResidentBytes = 0;
            u32 Tables = 0;
            u64 Evictions = 0;
        };
        [[nodiscard]] Stats GetStats() const;
        void SetTableLimitForTesting(u32 records)
        {
            m_TableLimit = records;
        }
        void SetResidentLimitForTesting(u64 bytes)
        {
            m_ResidentLimit = bytes;
        }

      private:
        struct TableSlot
        {
            u32 First = 0;
            u32 Count = 0;
            u32 Stride = 0;
            u64 LastUsed = 0;
        };
        struct Released
        {
            bool IsTable = false;
            u32 First = 0;
            u32 Count = 0;
        };

        struct Replaced
        {
            u64 Serial = 0;
            u64 Bytes = 0;
        };

        // The lists or the poses need more: what a draw cannot do without. Gives
        // up the tables when they do not fit beside it.
        [[nodiscard]] bool GrowDraws(u32 lists, u32 poses);
        [[nodiscard]] Room GrowTables(u32 records);
        [[nodiscard]] bool Resize(u32 lists, u32 poses, u32 tables);
        void DropTable(std::unordered_map<u64, TableSlot>::iterator table);
        void DropAllTables();
        [[nodiscard]] u64 ResidentBytes() const;

        Ref<StorageBuffer> m_Buffer;
        // Replaced this frame, so its earlier draws still name them; then one
        // frame more, for whatever holds a handle across the boundary.
        TArray<Ref<StorageBuffer>> m_ReplacedNow, m_ReplacedBefore;
        TArray<Replaced> m_Dying; // the memory of those, until the device has it back
        TArray<Released> m_Released;
        CrowdRecordRanges m_Poses;
        CrowdRecordRanges m_Tables;
        std::unordered_map<u64, TableSlot> m_TableSlots;
        u64 m_NextTable = 1;
        u64 m_TableGeneration = 0;
        u64 m_Serial = ~u64{ 0 };
        u64 m_DrawsGrew = 0;  // the frame the lists or poses last grew in
        u64 m_TablesGrew = 0; // and the tables
        u64 m_RetryFrame = 0; // no growth before this frame, after a failure
        u64 m_Evictions = 0;
        u64 m_PeakResident = 0;
        u64 m_ResidentLimit = kResidentLimitBytes;
        u64 m_TablesAsked = 0;  // records of tables this frame had no room for
        u64 m_TablesWanted = 0; // the same, of the last frame
        u32 m_ListCapacity = 0;
        u32 m_ListCursor = 0;
        u32 m_TableLimit = kTableLimitBytes / static_cast<u32>(sizeof(InstanceData));
        bool m_WarnedLimit = false;
    };
} // namespace OloEngine
