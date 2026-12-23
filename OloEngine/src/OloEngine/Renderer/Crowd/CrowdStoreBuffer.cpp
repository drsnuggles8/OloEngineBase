#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdStoreBuffer.h"

#include "OloEngine/Core/Assert.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "OloEngine/Renderer/MemoryBarrierFlags.h"
#include "OloEngine/Renderer/RenderCommand.h"

#include <algorithm>
#include <limits>

namespace OloEngine
{
    namespace
    {
        constexpr u64 kRecordBytes = sizeof(InstanceData);
        constexpr u32 kFirstLists = 4096;  // 1.1 MiB: 1,300 members in one view
        constexpr u32 kFirstPoses = 4096;  // the same: about six clips of a 22-bone rig
        constexpr u32 kFirstTables = 8192; // 2.1 MiB

        [[nodiscard]] u32 Doubled(u32 capacity, u64 needed, u32 least)
        {
            const u64 wanted = std::max({ static_cast<u64>(capacity) * 2u, needed, static_cast<u64>(least) });
            return static_cast<u32>(std::min<u64>(wanted, std::numeric_limits<u32>::max() / 2u));
        }

        [[nodiscard]] u64 Bytes(u32 lists, u32 poses, u32 tables)
        {
            return (static_cast<u64>(lists) + poses + tables) * kRecordBytes;
        }
    } // namespace

    std::optional<u32> CrowdRecordRanges::Allocate(u32 count)
    {
        if (count == 0u)
            return std::nullopt;
        for (i32 i = 0; i < m_Free.Num(); ++i)
        {
            Range& range = m_Free[i];
            if (range.Count < count)
                continue;
            const u32 first = range.First;
            range.First += count;
            range.Count -= count;
            if (range.Count == 0u)
                m_Free.RemoveAt(i);
            m_Used += count;
            return first;
        }
        return std::nullopt;
    }

    bool CrowdRecordRanges::Fits(u32 count) const
    {
        return std::ranges::any_of(m_Free, [count](const Range& range)
                                   { return range.Count >= count; });
    }

    void CrowdRecordRanges::Free(u32 first, u32 count)
    {
        if (count == 0u)
            return;
        OLO_CORE_ASSERT(first + count <= m_Capacity && count <= m_Used, "CrowdRecordRanges: range was not allocated here");
        i32 at = 0;
        while (at < m_Free.Num() && m_Free[at].First < first)
            ++at;
        OLO_CORE_ASSERT((at == 0 || m_Free[at - 1].First + m_Free[at - 1].Count <= first) && (at == m_Free.Num() || first + count <= m_Free[at].First),
                        "CrowdRecordRanges: range freed twice");
        m_Used -= count;
        const bool joinsPrevious = at > 0 && m_Free[at - 1].First + m_Free[at - 1].Count == first;
        const bool joinsNext = at < m_Free.Num() && first + count == m_Free[at].First;
        if (joinsPrevious)
        {
            m_Free[at - 1].Count += count + (joinsNext ? m_Free[at].Count : 0u);
            if (joinsNext)
                m_Free.RemoveAt(at);
        }
        else if (joinsNext)
        {
            m_Free[at].First = first;
            m_Free[at].Count += count;
        }
        else
        {
            m_Free.Insert(Range{ first, count }, at);
        }
    }

    void CrowdRecordRanges::Grow(u32 capacity)
    {
        if (capacity <= m_Capacity)
            return;
        const u32 first = m_Capacity;
        const u32 count = capacity - m_Capacity;
        m_Capacity = capacity;
        if (!m_Free.IsEmpty() && m_Free.Last().First + m_Free.Last().Count == first)
            m_Free.Last().Count += count;
        else
            m_Free.Add({ first, count });
    }

    u32 CrowdRecordRanges::End() const
    {
        if (!m_Free.IsEmpty() && m_Free.Last().First + m_Free.Last().Count == m_Capacity)
            return m_Free.Last().First;
        return m_Capacity;
    }

    void CrowdStoreBuffer::BeginFrame(u64 serial)
    {
        if (m_Serial == serial)
            return;
        m_ReplacedBefore.Reset();
        if (serial == m_Serial + 1u)
            m_ReplacedBefore = MoveTemp(m_ReplacedNow);
        m_ReplacedNow.Reset();
        m_Serial = serial;
        m_ListCursor = 0;
        for (i32 i = m_Dying.Num() - 1; i >= 0; --i)
            if (m_Dying[i].Serial + kReplacedFrames <= serial)
                m_Dying.RemoveAt(i);
        m_TablesWanted = m_TablesAsked;
        m_TablesAsked = 0;
        // Freed only now: a draw recorded in the frame that released a range
        // may still read it, and an upload into it would come first.
        for (const Released& range : m_Released)
            (range.IsTable ? m_Tables : m_Poses).Free(range.First, range.Count);
        m_Released.Reset();
    }

    void CrowdStoreBuffer::Clear()
    {
        CrowdStoreBuffer empty;
        empty.m_TableLimit = m_TableLimit;
        empty.m_ResidentLimit = m_ResidentLimit;
        // Names stay unique, and the memory is not back yet.
        empty.m_NextTable = m_NextTable;
        empty.m_TableGeneration = m_TableGeneration + 1u;
        empty.m_RetryFrame = m_RetryFrame;
        empty.m_PeakResident = m_PeakResident;
        empty.m_Dying = MoveTemp(m_Dying);
        if (m_Buffer)
            empty.m_Dying.Add({ m_Serial, m_Buffer->GetSize() });
        *this = MoveTemp(empty);
    }

    u64 CrowdStoreBuffer::ResidentBytes() const
    {
        u64 bytes = m_Buffer ? m_Buffer->GetSize() : 0u;
        for (const Replaced& buffer : m_Dying)
            bytes += buffer.Bytes;
        return bytes;
    }

    bool CrowdStoreBuffer::GrowDraws(u32 lists, u32 poses)
    {
        if (m_Serial < m_RetryFrame)
            return false;
        lists = std::max({ lists, m_ListCapacity, kFirstLists });
        poses = std::max({ poses, m_Poses.Capacity(), kFirstPoses });
        const auto fits = [&]
        { return ResidentBytes() + Bytes(lists, poses, m_Tables.Capacity()) <= m_ResidentLimit; };
        // The tables can be made again, and until then the bones give the same
        // picture. The lists and poses have no such stand-in.
        if (m_Tables.Capacity() != 0u && !fits())
            DropAllTables();
        if (!fits() && !m_WarnedLimit)
        {
            m_WarnedLimit = true;
            OLO_CORE_WARN("CrowdStoreBuffer: the lists and poses alone take the store over its {} MiB while it grows", m_ResidentLimit >> 20u);
        }
        bool grown = Resize(lists, poses, m_Tables.Capacity());
        if (!grown && m_Tables.Capacity() != 0u)
        {
            DropAllTables();
            grown = Resize(lists, poses, 0u);
        }
        if (grown)
            m_DrawsGrew = m_Serial;
        else
            m_RetryFrame = m_Serial + kRetryFrames;
        return grown;
    }

    bool CrowdStoreBuffer::Resize(u32 lists, u32 poses, u32 tables)
    {
        const u64 bytes = Bytes(lists, poses, tables);
        if (bytes > std::numeric_limits<u32>::max())
        {
            OLO_CORE_ERROR("CrowdStoreBuffer: {} MiB of lists and poses do not fit one buffer", bytes >> 20u);
            return false;
        }
        const RendererMemoryOwnerScope allocationOwner("Crowd pose store", MemoryLifetime::Pooled);
        // GPU-written, and rewritten by recorded transfers: the persistent
        // address must reach the draws on Vulkan, not a frame snapshot. Checked,
        // because the old buffer still holds every pose the clips point at.
        auto buffer = StorageBuffer::TryCreate(static_cast<u32>(bytes), StorageBuffer::kNoBinding, StorageBufferUsage::DynamicCopy);
        if (!buffer)
            return false;
        if (m_Buffer)
        {
            const auto move = [&](u32 from, u32 to, u32 records)
            {
                if (records != 0u)
                    RenderCommand::CopyBufferSubData(m_Buffer->GetRHIHandle(), buffer->GetRHIHandle(), from * kRecordBytes, to * kRecordBytes, records * kRecordBytes);
            };
            RenderCommand::MemoryBarrier(MemoryBarrierFlags::BufferUpdate);
            move(PoseBase(), lists, m_Poses.End());
            move(TableBase(), lists + poses, m_Tables.End());
            m_Dying.Add({ m_Serial, m_Buffer->GetSize() });
            m_ReplacedNow.Add(MoveTemp(m_Buffer));
        }
        m_Buffer = MoveTemp(buffer);
        m_PeakResident = std::max(m_PeakResident, ResidentBytes());
        m_ListCapacity = lists;
        m_ListCursor = 0; // a new buffer: no draw reads its lists yet
        m_Poses.Grow(poses);
        m_Tables.Grow(tables);
        return true;
    }

    std::optional<u32> CrowdStoreBuffer::AllocateLists(u32 records)
    {
        const u64 aligned = (static_cast<u64>(records) + kListAlignment - 1u) / kListAlignment * kListAlignment;
        if (aligned == 0u || aligned > std::numeric_limits<u32>::max() / 2u)
            return std::nullopt;
        if (!m_Buffer || m_ListCursor + aligned > m_ListCapacity)
        {
            const u32 lists = Doubled(m_ListCapacity, aligned, kListAlignment) / kListAlignment * kListAlignment;
            if (!GrowDraws(lists, m_Poses.Capacity()))
                return std::nullopt;
        }
        const u32 first = m_ListCursor;
        m_ListCursor += static_cast<u32>(aligned);
        return first;
    }

    std::optional<u32> CrowdStoreBuffer::StorePoses(std::span<const InstanceData> records)
    {
        if (records.empty() || records.size() > std::numeric_limits<u32>::max() / 2u)
            return std::nullopt;
        const u32 count = static_cast<u32>(records.size());
        auto first = m_Poses.Allocate(count);
        if (!first)
        {
            const u32 poses = Doubled(m_Poses.Capacity(), static_cast<u64>(m_Poses.Capacity()) + count, kFirstPoses);
            if (!GrowDraws(m_ListCapacity, poses))
                return std::nullopt;
            first = m_Poses.Allocate(count);
        }
        if (!first)
            return std::nullopt;
        if (!RenderCommand::TryUploadBufferSubData(m_Buffer->GetRHIHandle(), (PoseBase() + *first) * kRecordBytes, records.size_bytes(), records.data()))
        {
            m_Poses.Free(*first, count);
            return std::nullopt;
        }
        return first;
    }

    void CrowdStoreBuffer::FreePoses(u32 first, u32 count)
    {
        if (count != 0u)
            m_Released.Add({ false, first, count });
    }

    void CrowdStoreBuffer::DropTable(std::unordered_map<u64, TableSlot>::iterator table)
    {
        m_Released.Add({ true, table->second.First, table->second.Count });
        m_TableSlots.erase(table);
    }

    void CrowdStoreBuffer::DropAllTables()
    {
        // Earlier draws of the frame keep the buffer their tables lie in, so
        // the region need not wait for the next frame.
        m_Evictions += m_TableSlots.size();
        m_TableSlots.clear();
        m_Tables = CrowdRecordRanges{};
        for (i32 i = m_Released.Num() - 1; i >= 0; --i)
            if (m_Released[i].IsTable)
                m_Released.RemoveAt(i);
        ++m_TableGeneration;
    }

    CrowdStoreBuffer::Room CrowdStoreBuffer::GrowTables(u32 records)
    {
        if (m_Serial < m_RetryFrame)
            return Room::Full;
        // A scene that has just opened grows its lists and poses several times.
        // Tables in the buffer by then would be copied, and held, each time.
        if (m_Serial <= m_DrawsGrew + 1u || m_Serial == m_TablesGrew)
            return Room::Later;
        const u32 capacity = m_Tables.Capacity();
        const u64 needed = static_cast<u64>(capacity) + std::max<u64>(records, m_TablesWanted);
        const u64 taken = ResidentBytes() + Bytes(m_ListCapacity, m_Poses.Capacity(), 0u);
        const u64 left = taken < m_ResidentLimit ? (m_ResidentLimit - taken) / kRecordBytes : 0u;
        const u32 tables = static_cast<u32>(std::min<u64>({ Doubled(capacity, needed, kFirstTables), m_TableLimit, left }));
        if (tables < capacity + records)
            return m_Dying.IsEmpty() ? Room::Full : Room::Later;
        if (!Resize(m_ListCapacity, m_Poses.Capacity(), tables))
        {
            m_RetryFrame = m_Serial + kRetryFrames;
            return Room::Full;
        }
        m_TablesGrew = m_Serial;
        return Room::Now;
    }

    CrowdStoreBuffer::Room CrowdStoreBuffer::FindTableRoom(u32 records)
    {
        if (records == 0u || records > m_TableLimit)
            return Room::Full;
        if (m_Tables.Fits(records))
            return Room::Now;
        m_TablesAsked += records;
        if (m_Buffer && static_cast<u64>(m_Tables.Capacity()) + records <= m_TableLimit)
        {
            if (const Room room = GrowTables(records); room != Room::Full)
                return room;
        }
        // Full: the tables undrawn for the longest time go first.
        u64 waiting = 0;
        for (const Released& range : m_Released)
            waiting += range.IsTable ? range.Count : 0u;
        while (waiting < records)
        {
            auto oldest = m_TableSlots.end();
            for (auto it = m_TableSlots.begin(); it != m_TableSlots.end(); ++it)
                if (it->second.LastUsed + kTableIdleFrames <= m_Serial && (oldest == m_TableSlots.end() || it->second.LastUsed < oldest->second.LastUsed))
                    oldest = it;
            if (oldest == m_TableSlots.end())
                return Room::Full;
            waiting += oldest->second.Count;
            DropTable(oldest);
            ++m_Evictions;
        }
        return Room::Later;
    }

    u64 CrowdStoreBuffer::StoreTable(std::span<const InstanceData> records, u32 stride)
    {
        if (stride < 2u || records.empty() || records.size() > m_TableLimit || records.size() % stride != 0u || FindTableRoom(static_cast<u32>(records.size())) != Room::Now)
            return 0u;
        const u32 count = static_cast<u32>(records.size());
        const auto first = m_Tables.Allocate(count);
        if (!first)
            return 0u;
        if (!RenderCommand::TryUploadBufferSubData(m_Buffer->GetRHIHandle(), (TableBase() + *first) * kRecordBytes, records.size_bytes(), records.data()))
        {
            m_Tables.Free(*first, count);
            return 0u;
        }
        const u64 name = m_NextTable++;
        m_TableSlots.emplace(name, TableSlot{ *first, count, stride, m_Serial });
        return name;
    }

    CrowdStoreBuffer::Table CrowdStoreBuffer::UseTable(u64 table)
    {
        const auto it = m_TableSlots.find(table);
        if (it == m_TableSlots.end())
            return {};
        it->second.LastUsed = m_Serial;
        return { it->second.First, it->second.Stride };
    }

    CrowdStoreBuffer::Table CrowdStoreBuffer::PeekTable(u64 table) const
    {
        const auto it = m_TableSlots.find(table);
        return it != m_TableSlots.end() ? Table{ it->second.First, it->second.Stride } : Table{};
    }

    void CrowdStoreBuffer::FreeTable(u64 table)
    {
        if (const auto it = m_TableSlots.find(table); it != m_TableSlots.end())
            DropTable(it);
    }

    CrowdStoreBuffer::Stats CrowdStoreBuffer::GetStats() const
    {
        return { m_ListCapacity * kRecordBytes, m_Poses.Used() * kRecordBytes, m_Tables.Used() * kRecordBytes,
                 Records() * kRecordBytes, ResidentBytes(), m_PeakResident, static_cast<u32>(m_TableSlots.size()), m_Evictions };
    }
} // namespace OloEngine
