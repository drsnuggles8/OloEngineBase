#include "OloEnginePCH.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"

#include "OloEngine/Renderer/CameraRelative.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"
#include "OloEngine/Renderer/Commands/FrameResourceManager.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Math/Math.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <functional>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace OloEngine
{
    static_assert(GPUSceneAllocationPolicy::RetirementFrameCount ==
                  FrameResourceManager::NUM_BUFFERED_FRAMES);

    namespace
    {
        [[nodiscard]] bool AdvanceGeneration(u32& generation)
        {
            const u32 next = GPUSceneAllocationPolicy::NextGeneration(generation);
            if (next == 0)
            {
                return false;
            }
            generation = next;
            return true;
        }

        [[nodiscard]] GPUSceneTransform EncodeTransform(const glm::mat4& worldTransform,
                                                        const glm::vec3& renderOrigin)
        {
            const glm::mat4 relative = MakeModelRelative(worldTransform, renderOrigin);
            return GPUSceneTransform{
                .Row0 = { relative[0][0], relative[1][0], relative[2][0], relative[3][0] },
                .Row1 = { relative[0][1], relative[1][1], relative[2][1], relative[3][1] },
                .Row2 = { relative[0][2], relative[1][2], relative[2][2], relative[3][2] },
            };
        }

        template<typename T>
        [[nodiscard]] bool RecordsEqual(const T& lhs, const T& rhs)
        {
            return Math::BitwiseEqual(lhs, rhs);
        }

        // A moving crowd dirties hundreds of thousands of slots at once.
        // Keep one bit per allocated slot, with no tree allocation per edit.
        class DirtySlots
        {
          public:
            void Mark(u32 index)
            {
                const auto word = static_cast<i32>(index / 64u);
                if (word >= m_Words.Num())
                    m_Words.SetNumZeroed(word + 1);
                m_Words[word] |= u64{ 1 } << (index % 64u);
            }

            [[nodiscard]] TArray<GPUSceneDirtyRange> Ranges() const
            {
                TArray<GPUSceneDirtyRange> ranges;
                for (i32 i = 0; i < m_Words.Num(); ++i)
                {
                    for (u64 bits = m_Words[i]; bits; bits &= bits - 1u)
                    {
                        const u32 index = static_cast<u32>(i) * 64u + static_cast<u32>(std::countr_zero(bits));
                        if (!ranges.IsEmpty() && ranges.Last().m_FirstIndex + ranges.Last().m_Count == index)
                            ++ranges.Last().m_Count;
                        else
                            ranges.Add(GPUSceneDirtyRange{ index, 1 });
                    }
                }
                return ranges;
            }

            void Clear()
            {
                m_Words.Empty();
            }

          private:
            TArray<u64> m_Words;
        };

        template<typename T>
        [[nodiscard]] u32 BytesForRecords(u32 count)
        {
            if (count > std::numeric_limits<u32>::max() / sizeof(T))
                throw std::length_error("GPUScene record buffer exceeds the 32-bit StorageBuffer size contract");
            return count * static_cast<u32>(sizeof(T));
        }

        [[nodiscard]] TArray<GPUSceneDirtyRange> FullRange(u32 count)
        {
            return count > 0 ? TArray<GPUSceneDirtyRange>{ GPUSceneDirtyRange{ 0, count } }
                             : TArray<GPUSceneDirtyRange>{};
        }

        struct RetiredSlot
        {
            u32 m_Index = 0;
            u64 m_ReadyFrame = 0;
        };

        // A dead slot's record: default bytes, the slot's own index where the
        // record carries one, and the generation the slot advanced to, so a
        // consumer holding the old handle reads a mismatch rather than stale data.
        template<typename Record>
        void MakeTombstone(Record& record, u32 index, u32 generation)
        {
            record = Record{};
            if constexpr (requires { record.StableIndex; })
            {
                record.StableIndex = index;
            }
            record.Generation = generation;
        }

        // The compatibility rule of the kinds whose identity never changes in
        // place (geometries, lights, instances): every edit keeps the slot.
        struct AlwaysCompatible
        {
            template<typename Record>
            [[nodiscard]] bool operator()(const Record&, const Record&) const
            {
                return true;
            }
        };

        // One registry per record kind. Every kind shares the allocation,
        // retirement, dirty-tracking, upload and reset machinery; only the
        // per-kind encoding differs and is passed into CommitStaged. The table
        // owns its dirty set: every path that changes a record writes
        // m_PendingDirtySlots, and EndExtraction takes the coalesced ranges.
        template<typename Key, typename Input, typename Record>
        class RecordTable
        {
          public:
            struct Slot
            {
                Input m_Input{};
                u32 m_Generation = 1;
                bool m_Live = false;
            };

            u32 m_Binding = 0;
            // Scalar tables keep staging alongside the committed handle.
            // Instance ranges join the two by stable member ID at commit.
            struct Entry
            {
                GPUSceneHandle m_Handle{};
                Input m_Pending{};
                bool m_Staged = false;

                void Stage(const Input& input)
                {
                    m_Pending = input;
                    m_Staged = true;
                }
            };
            // The instance key orders owner, geometry, then member. Group
            // that last dimension into persistent arrays. Ray proxies retain
            // per-member TLAS handles without allocating a node per body part.
            struct InstanceRange
            {
                struct Pending
                {
                    u64 m_ID;
                    Entry m_Entry;
                };
                struct Live
                {
                    u64 m_ID;
                    GPUSceneHandle m_Handle;
                    // This frame keeps the row as committed (GPUScene::RetainStaticGroup).
                    bool m_Kept = false;
                };
                TArray<Pending> m_Pending;
                TArray<Live> m_Live;
                i32 m_KeptRows = 0; // m_Live rows with m_Kept set
                bool m_Ordered = true;
                // Every live row is kept and nothing is pending, so the commit
                // leaves m_Live as it is. Decided by RemoveUnstaged, once every
                // submission of the frame is in.
                bool m_Retained = false;
                // Every record was last encoded from an unchanged input, so its
                // previous transform equals its current one and encoding it again
                // gives the same bytes.
                bool m_Settled = false;

                void Stage(u64 id, const Input& input)
                {
                    if (!m_Pending.IsEmpty() && m_Pending.Last().m_ID > id)
                        m_Ordered = false;
                    m_Pending.Add(Pending{ id, Entry{ {}, input, true } });
                }

                [[nodiscard]] const Live* FindLive(u64 id) const
                {
                    if (m_Live.IsEmpty())
                        return nullptr;
                    const auto* end = m_Live.GetData() + m_Live.Num();
                    const auto* it = std::lower_bound(m_Live.GetData(), end, id,
                                                      [](const Live& row, u64 value)
                                                      { return row.m_ID < value; });
                    return it != end && it->m_ID == id ? it : nullptr;
                }

                [[nodiscard]] GPUSceneHandle Find(u64 id) const
                {
                    const Live* row = FindLive(id);
                    return row ? row->m_Handle : GPUSceneHandle{};
                }

                // Keep one member. The others of the range are not the caller's.
                void Keep(u64 id)
                {
                    if (auto* row = const_cast<Live*>(FindLive(id)); row && !row->m_Kept)
                    {
                        row->m_Kept = true;
                        ++m_KeptRows;
                    }
                }

                [[nodiscard]] bool KeepsEveryRow() const
                {
                    return m_KeptRows > 0 && m_KeptRows == m_Live.Num() && m_Pending.IsEmpty();
                }

                // Reconcile in one ordered walk. A duplicate keeps the last
                // submission, including when scalar and bulk staging mix.
                void Prepare(const auto& retire)
                {
                    if (!m_Ordered)
                        std::stable_sort(m_Pending.GetData(), m_Pending.GetData() + m_Pending.Num(),
                                         [](const Pending& a, const Pending& b)
                                         { return a.m_ID < b.m_ID; });
                    m_Ordered = true;
                    i32 old = 0;
                    i32 out = 0;
                    for (i32 row = 0; row < m_Pending.Num(); ++row)
                    {
                        const u64 id = m_Pending[row].m_ID;
                        if (row + 1 < m_Pending.Num() && m_Pending[row + 1].m_ID == id)
                            continue;
                        while (old < m_Live.Num() && m_Live[old].m_ID < id)
                            retire(m_Live[old++].m_Handle.m_Index);
                        if (out != row)
                            m_Pending[out] = m_Pending[row];
                        if (old < m_Live.Num() && m_Live[old].m_ID == id)
                            m_Pending[out].m_Entry.m_Handle = m_Live[old++].m_Handle;
                        ++out;
                    }
                    while (old < m_Live.Num())
                        retire(m_Live[old++].m_Handle.m_Index);
                    m_Pending.SetNum(out, EAllowShrinking::No);
                    m_Live.Empty(out);
                }
            };
            static constexpr bool kInstances = std::is_same_v<Record, GPUSceneInstance>;
            std::map<Key, std::conditional_t<kInstances, InstanceRange, Entry>> m_Entries;
            u32 m_LiveCount = 0;

            // Returns the entry, whose address is stable until it is erased.
            auto& Stage(Key key, const Input& input)
            {
                if constexpr (kInstances)
                {
                    const u64 id = std::exchange(key.m_InstanceId, 0u);
                    InstanceRange& range = m_Entries[key];
                    range.Stage(id, input);
                    return range;
                }
                else
                {
                    Entry& entry = m_Entries[key];
                    entry.Stage(input);
                    return entry;
                }
            }

            void Retain(Entry& entry)
            {
                // m_Pending still holds the committed input, or what another
                // submission staged over it this frame.
                entry.m_Staged = true;
            }

            // A range that keeps some of its rows and not others, or that also has
            // pending rows, is reconciled like a staged one. The kept rows go in
            // FRONT: Prepare takes the last of two rows with one ID, and a key that
            // was staged this frame wins whichever call came first.
            void StageKeptRows(InstanceRange& range)
            {
                if (std::exchange(range.m_KeptRows, 0) == 0)
                    return;
                auto staged = MoveTemp(range.m_Pending);
                range.m_Pending.Reset();
                range.m_Ordered = true;
                for (const auto& row : range.m_Live)
                {
                    if (row.m_Kept)
                        range.Stage(row.m_ID, m_Slots[row.m_Handle.m_Index].m_Input);
                }
                for (const auto& row : staged)
                    range.Stage(row.m_ID, row.m_Entry.m_Pending);
            }

            [[nodiscard]] bool IsStaged(const Key& key) const
            {
                const auto it = m_Entries.find(key);
                return it != m_Entries.end() && it->second.m_Staged;
            }

            std::vector<Slot> m_Slots;
            std::vector<Record> m_Records;
            std::set<u32> m_FreeSlots;
            std::vector<RetiredSlot> m_RetiredSlots;
            DirtySlots m_PendingDirtySlots;
            bool m_RayInstancesChanged = false;
            // A key of this table may resolve to another handle than at the last
            // commit: a slot was acquired, killed or changed generation.
            bool m_HandlesChanged = false;
            Ref<StorageBuffer> m_Buffer;
            u32 m_BufferCapacity = 0;
            u32 m_LiveEnd = 0;
            u32 m_InitialGeneration = 1;

            // Vulkan publishes a fresh instance buffer per edit. Its bounds
            // must include holes below live indices, but never the trailing
            // tombstones from a larger, previously extracted world (#2041).
            // Keep the CPU slots and generations for frame-safe reuse.
            [[nodiscard]] u32 PublishedCount() const
            {
                if constexpr (std::is_same_v<Record, GPUSceneInstance>)
                {
                    if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan)
                        return m_LiveEnd;
                }
                return static_cast<u32>(m_Records.size());
            }

            // Frame start: retired slots whose buffered frames completed return
            // to the free set. Commit consumes each staging flag.
            void BeginFrame(u64 frameNumber)
            {
                std::erase_if(m_RetiredSlots,
                              [this, frameNumber](const RetiredSlot& retired)
                              {
                                  if (retired.m_ReadyFrame > frameNumber)
                                  {
                                      return false;
                                  }
                                  m_FreeSlots.insert(retired.m_Index);
                                  return true;
                              });
            }

            // Kills a slot: tombstone, generation advance, and frame-safe
            // retirement while the generation is representable. A slot whose
            // generation is exhausted is never reused, and its tombstone keeps
            // the exhausted generation: a consumer must test the record's
            // Active flag as well as its generation.
            void Kill(u32 index, u64 frameNumber)
            {
                auto& slot = m_Slots[index];
                m_HandlesChanged = true;
                if constexpr (std::is_same_v<Record, GPUSceneInstance>)
                    m_RayInstancesChanged |= (m_Records[index].Flags & GPUSceneInstanceFlagTransformOnly) == 0u;
                slot.m_Live = false;
                if (AdvanceGeneration(slot.m_Generation))
                {
                    m_RetiredSlots.push_back(RetiredSlot{
                        .m_Index = index,
                        .m_ReadyFrame = GPUSceneAllocationPolicy::RetirementReadyFrame(frameNumber),
                    });
                }
                MakeTombstone(m_Records[index], index, slot.m_Generation);
                m_PendingDirtySlots.Mark(index);
            }

            void RemoveUnstaged(u64 frameNumber)
            {
                auto it = m_Entries.begin();
                while (it != m_Entries.end())
                {
                    if constexpr (kInstances)
                    {
                        it->second.m_Retained = it->second.KeepsEveryRow();
                        if (it->second.m_Retained)
                        {
                            ++it;
                            continue;
                        }
                        StageKeptRows(it->second);
                        it->second.Prepare([&](u32 index)
                                           { Kill(index, frameNumber); });
                        if (it->second.m_Pending.IsEmpty())
                            it = m_Entries.erase(it);
                        else
                            ++it;
                    }
                    else if (it->second.m_Staged)
                        ++it;
                    else
                    {
                        Kill(it->second.m_Handle.m_Index, frameNumber);
                        it = m_Entries.erase(it);
                    }
                }
            }

            // New key: lowest free slot, else append.
            [[nodiscard]] u32 Acquire()
            {
                m_HandlesChanged = true;
                if (!m_FreeSlots.empty())
                {
                    const auto freeIt = m_FreeSlots.begin();
                    const u32 index = *freeIt;
                    m_FreeSlots.erase(freeIt);
                    return index;
                }
                const auto index = static_cast<u32>(m_Slots.size());
                m_Slots.emplace_back();
                m_Slots.back().m_Generation = m_InitialGeneration;
                m_Records.emplace_back();
                return index;
            }

            // A different world can introduce entirely new keys. Appending
            // them after the old slots would pin the entire dead prefix in
            // every subsequent Vulkan version (#2041). Retire the TABLE as
            // one unit instead. The old VkBuffer stays alive through deferred
            // reclaim and no buffered frame sees a recycled physical slot.
            // True when the table was replaced, so m_Buffer is now only the
            // held previous version.
            bool BeginNewInstanceTable()
            {
                if (!m_Buffer || m_Slots.empty())
                    return false;

                // Start above every previously issued generation, including
                // indices the new world will only grow back into later. On
                // saturation keep the usual never-reuse rule in ResetLive.
                u32 highest = m_InitialGeneration;
                for (const auto& slot : m_Slots)
                    highest = std::max(highest, slot.m_Generation);
                if (!AdvanceGeneration(highest))
                    return false;

                RecordTable next;
                // Replacing a world's table retires the old instances without Kill.
                next.m_RayInstancesChanged = true;
                next.m_InitialGeneration = highest;
                next.m_Binding = m_Binding;
                // Hold the previous version until Upload publishes the new
                // one. Capacity zero forces replacement even for an empty save.
                next.m_Buffer = std::move(m_Buffer);
                *this = std::move(next);
                return true;
            }

            // Swap the held previous version for one tombstone record (#2130).
            // Nothing says an Upload follows a world reset, and until one does
            // the held version is a whole world's records. Capacity stays zero,
            // so the next Upload still publishes its own version.
            //
            // A failure keeps the held version and never escapes: a Vulkan
            // buffer that cannot be allocated throws, and Reset (and Shutdown
            // through it) still has every other table to retire.
            void ReleaseHeldVersion()
            {
                const RendererMemoryOwnerScope memoryOwner("GPUScene", MemoryLifetime::Persistent); // #1342
                try
                {
                    auto empty = StorageBuffer::Create(BytesForRecords<Record>(1u), m_Binding,
                                                       StorageBufferUsage::DynamicDrawExactUpload);
                    if (!empty)
                        throw std::runtime_error("no storage buffer was created");
                    const Record tombstone{};
                    empty->SetData(&tombstone, BytesForRecords<Record>(1u));
                    empty->Unbind();
                    m_Buffer = std::move(empty);
                }
                catch (const std::exception& e)
                {
                    OLO_CORE_ERROR("GPUScene: no empty instance table could be published ({}); the previous world's stays "
                                   "resident until the next upload",
                                   e.what());
                }
            }

            void Commit(u32 index, Entry& entry, const Record& record)
            {
                auto& slot = m_Slots[index];
                if (!slot.m_Live || !RecordsEqual(m_Records[index], record))
                {
                    m_PendingDirtySlots.Mark(index);
                    if constexpr (std::is_same_v<Record, GPUSceneInstance>)
                    {
                        // Check both endpoints before overwriting the old record.
                        // A traceable instance becoming a parent also removes geometry.
                        m_RayInstancesChanged |= (record.Flags & GPUSceneInstanceFlagTransformOnly) == 0u ||
                                                 (slot.m_Live && (m_Records[index].Flags & GPUSceneInstanceFlagTransformOnly) == 0u);
                    }
                }
                slot.m_Input = entry.m_Pending;
                slot.m_Live = true;
                m_Records[index] = record;
                entry.m_Handle = GPUSceneHandle{ index, slot.m_Generation };
                entry.m_Staged = false;
            }

            // Commit every staged key in key order. `encode(key, input, index,
            // slot)` builds the record for the slot the key acquired; `compatible`
            // decides whether a live slot keeps its generation. A staged edit
            // the rule rejects advances the generation in place before the
            // record is stored.
            //
            // `reuseSettled` lets a retained range whose records would encode to
            // the bytes they already hold skip encoding; `onReused` is told how
            // many records did.
            template<typename Encode, typename Compatible>
            void CommitStaged(u64 frameNumber, const Encode& encode, const Compatible& compatible, bool reuseSettled = false,
                              const std::function<void(u32)>& onReused = {})
            {
                m_LiveEnd = 0;
                m_LiveCount = 0;
                const auto commit = [&](const Key& key, Entry& entry)
                {
                    ++m_LiveCount;
                    const auto& input = entry.m_Pending;
                    u32 index = entry.m_Handle.IsValid() ? entry.m_Handle.m_Index : Acquire();
                    Record record = encode(key, input, index, m_Slots[index]);
                    if (m_Slots[index].m_Live && !compatible(m_Records[index], record))
                    {
                        m_HandlesChanged = true;
                        if (AdvanceGeneration(m_Slots[index].m_Generation))
                        {
                            record.Generation = m_Slots[index].m_Generation;
                        }
                        else
                        {
                            // Generation exhausted: the slot dies for good and
                            // the key moves to a fresh slot in this same commit.
                            Kill(index, frameNumber);
                            index = Acquire();
                            record = encode(key, input, index, m_Slots[index]);
                        }
                    }
                    Commit(index, entry, record);
                    if constexpr (std::is_same_v<Record, GPUSceneInstance>)
                        m_LiveEnd = std::max(m_LiveEnd, index + 1u);
                };
                for (auto& [key, entry] : m_Entries)
                {
                    if constexpr (kInstances)
                    {
                        Key member = key;
                        if (std::exchange(entry.m_Retained, false))
                        {
                            const auto rows = static_cast<u32>(entry.m_Live.Num());
                            entry.m_KeptRows = 0;
                            if (reuseSettled && entry.m_Settled)
                            {
                                m_LiveCount += rows;
                                for (auto& row : entry.m_Live)
                                {
                                    row.m_Kept = false;
                                    m_LiveEnd = std::max(m_LiveEnd, row.m_Handle.m_Index + 1u);
                                }
                                if (onReused)
                                    onReused(rows);
                                continue;
                            }
                            for (auto& row : entry.m_Live)
                            {
                                member.m_InstanceId = row.m_ID;
                                Entry kept{ row.m_Handle, m_Slots[row.m_Handle.m_Index].m_Input, true };
                                commit(member, kept);
                                row.m_Handle = kept.m_Handle;
                                row.m_Kept = false;
                            }
                            entry.m_Settled = true;
                            continue;
                        }
                        entry.m_Settled = false;
                        for (auto& row : entry.m_Pending)
                        {
                            member.m_InstanceId = row.m_ID;
                            commit(member, row.m_Entry);
                            entry.m_Live.Add(typename InstanceRange::Live{ row.m_ID, row.m_Entry.m_Handle });
                        }
                        entry.m_Pending.Empty();
                    }
                    else
                        commit(key, entry);
                }
            }

            [[nodiscard]] TArray<GPUSceneDirtyRange> TakeDirtyRanges()
            {
                auto ranges = m_PendingDirtySlots.Ranges();
                m_PendingDirtySlots.Clear();
                return ranges;
            }

            [[nodiscard]] TArray<GPUSceneDirtyRange> PendingDirtyRanges() const
            {
                return m_PendingDirtySlots.Ranges();
            }

            [[nodiscard]] GPUSceneHandle Find(Key key) const
            {
                if constexpr (kInstances)
                {
                    const u64 id = std::exchange(key.m_InstanceId, 0u);
                    const auto found = m_Entries.find(key);
                    return found != m_Entries.end() ? found->second.Find(id) : GPUSceneHandle{};
                }
                else
                {
                    const auto found = m_Entries.find(key);
                    return found != m_Entries.end() ? found->second.m_Handle : GPUSceneHandle{};
                }
            }

            [[nodiscard]] bool IsLive(GPUSceneHandle handle) const
            {
                if (!handle.IsValid() || handle.m_Index >= m_Slots.size())
                {
                    return false;
                }
                const auto& slot = m_Slots[handle.m_Index];
                return slot.m_Live && slot.m_Generation == handle.m_Generation;
            }

            [[nodiscard]] const Record* Get(GPUSceneHandle handle) const
            {
                return IsLive(handle) ? &m_Records[handle.m_Index] : nullptr;
            }

            void InitializeGPU(u32 capacity)
            {
                const RendererMemoryOwnerScope memoryOwner("GPUScene", MemoryLifetime::Persistent); // #1342
                m_BufferCapacity = std::max(capacity, 1u);
                // Exact upload (#1533): every consumer indexes below the record
                // count, so the capacity past it is never read, and Vulkan's
                // draw snapshot copies the written prefix alone. As DynamicDraw
                // the snapshot filled that unused capacity by READING the mapped
                // allocation -- write-combined memory, a few tens of MB/s -- and
                // a thousand-instance scene spent 4.7 ms a frame on it.
                m_Buffer = StorageBuffer::Create(BytesForRecords<Record>(m_BufferCapacity), m_Binding,
                                                 StorageBufferUsage::DynamicDrawExactUpload);
                m_Buffer->Unbind();

                // Fresh storage has undefined contents, including after a
                // renderer restart. Seed every allocated CPU slot, including
                // free tombstones, and keep that intent pending if extraction
                // happens before Upload().
                const auto recordCount = static_cast<u32>(m_Records.size());
                for (u32 index = 0; index < recordCount; ++index)
                {
                    m_PendingDirtySlots.Mark(index);
                }
            }

            // GL growth resizes in place; Vulkan publishes a new complete
            // version on any edit. Both paths require consumers to bind per pass.
            [[nodiscard]] u64 Upload(const TArray<GPUSceneDirtyRange>& ranges, u32& growthEvents)
            {
                // Growth and Vulkan's per-edit replacement allocate here (#1342).
                const RendererMemoryOwnerScope memoryOwner("GPUScene", MemoryLifetime::Persistent);
                // Vulkan compute and ray-query consumers resolve persistent
                // device addresses, not draw snapshots. Never write a table
                // that an earlier submitted frame can still read. Publish a
                // fresh allocation with the complete addressable range and let the
                // backend defer the previous allocation's destruction.
                if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan)
                {
                    const u32 required = PublishedCount();
                    if (ranges.IsEmpty() && m_BufferCapacity != 0 && required <= m_BufferCapacity)
                        return 0;

                    // Replacement storage is never grown in place. Keeping
                    // the high-water capacity would still allocate a crowd's
                    // worth of memory on every edit after a Quick Load.
                    const u32 newCapacity = std::is_same_v<Record, GPUSceneInstance>
                                                ? std::max(1u, required)
                                                : GPUSceneAllocationPolicy::GrowCapacity(m_BufferCapacity, required);
                    auto replacement = StorageBuffer::Create(BytesForRecords<Record>(newCapacity), m_Binding,
                                                             StorageBufferUsage::DynamicDrawExactUpload);
                    if (!replacement)
                    {
                        throw std::runtime_error("GPUScene replacement allocation failed");
                    }
                    const u32 uploadBytes = BytesForRecords<Record>(required);
                    if (uploadBytes > 0)
                        replacement->SetData(m_Records.data(), uploadBytes);
                    replacement->Unbind();
                    m_Buffer = std::move(replacement);
                    if (newCapacity > m_BufferCapacity)
                        ++growthEvents;
                    m_BufferCapacity = newCapacity;
                    return uploadBytes;
                }

                TArray<GPUSceneDirtyRange> grown;
                const TArray<GPUSceneDirtyRange>* toUpload = &ranges;
                if (const auto required = static_cast<u32>(m_Records.size()); required > m_BufferCapacity)
                {
                    m_BufferCapacity = GPUSceneAllocationPolicy::GrowCapacity(m_BufferCapacity, required);
                    m_Buffer->Resize(BytesForRecords<Record>(m_BufferCapacity));
                    m_Buffer->Unbind();
                    grown = FullRange(required);
                    toUpload = &grown;
                    ++growthEvents;
                }

                u64 uploadBytes = 0;
                for (const GPUSceneDirtyRange& range : *toUpload)
                {
                    OLO_CORE_ASSERT(static_cast<u64>(range.m_FirstIndex) + range.m_Count <= m_Records.size(),
                                    "GPUScene dirty range exceeds allocated slots");
                    const u32 sizeBytes = BytesForRecords<Record>(range.m_Count);
                    const u32 offsetBytes = BytesForRecords<Record>(range.m_FirstIndex);
                    m_Buffer->SetData(m_Records.data() + range.m_FirstIndex, sizeBytes, offsetBytes);
                    uploadBytes += sizeBytes;
                }
                return uploadBytes;
            }

            void Shutdown()
            {
                if (m_Buffer)
                {
                    m_Buffer->Unbind();
                }
                m_Buffer.Reset();
                m_BufferCapacity = 0;
            }

            void ResetLive(u64 frameNumber)
            {
                m_LiveEnd = 0;
                m_LiveCount = 0;
                for (u32 index = 0; index < m_Slots.size(); ++index)
                    if (m_Slots[index].m_Live)
                        Kill(index, frameNumber);
                m_Entries.clear();
            }

            [[nodiscard]] RHI::ResourceHandle BufferHandle() const
            {
                return m_Buffer ? m_Buffer->GetRHIHandle() : RHI::ResourceHandle{};
            }
            [[nodiscard]] u64 CommandOrderedAddress()
            {
                return m_Buffer ? m_Buffer->GetCommandOrderedDeviceAddress() : 0u;
            }

            // Registry counters only; Upload() fills m_UploadBytes afterwards.
            [[nodiscard]] GPUSceneKindStats Stats() const
            {
                return GPUSceneKindStats{
                    .m_Live = m_LiveCount,
                    .m_SlotCount = static_cast<u32>(m_Slots.size()),
                    .m_BufferCapacity = m_BufferCapacity,
                    .m_FreeSlots = static_cast<u32>(m_FreeSlots.size()),
                    .m_RetiredSlots = static_cast<u32>(m_RetiredSlots.size()),
                    .m_UnpublishedTailSlots = static_cast<u32>(m_Slots.size()) - PublishedCount(),
                };
            }
        };
    } // namespace

    class GPUScene::Impl
    {
      public:
        u64 m_OwnerToken = 0;
        u64 m_FrameNumber = 0;
        bool m_HasOwner = false;
        glm::vec3 m_RenderOrigin{ 0.0f };
        bool m_Extracting = false;
        bool m_ForgetMotionHistory = false;
        struct Crowd
        {
            GPUSceneCrowdRange m_Range;
            u64 m_LastFrame = 0;
        };
        std::unordered_map<u64, Crowd> m_Crowds;

        // What the instance records were last encoded against.
        glm::vec3 m_EncodedOrigin{ 0.0f };
        std::chrono::steady_clock::time_point m_ExtractionStart;

        RecordTable<GPUSceneGeometryKey, GPUSceneGeometryInput, GPUSceneGeometry> m_Geometries;
        RecordTable<GPUSceneInstanceKey, GPUSceneInstanceInput, GPUSceneInstance> m_Instances;
        RecordTable<GPUSceneMaterialKey, GPUSceneMaterialInput, GPUSceneMaterial> m_Materials;
        RecordTable<GPUSceneLightKey, GPUSceneLightInput, GPUSceneLight> m_Lights;
        RecordTable<GPUSceneEnvironmentKey, GPUSceneEnvironmentInput, GPUSceneEnvironment> m_Environments;

        // See GPUScene::BeginStaticGroup. The pointers are map nodes, which live
        // until RemoveUnstaged erases them: a group that was staged or retained
        // in frame N has all of its nodes until frame N + 1 ends, and one that
        // was not is dropped by EndExtraction before the erase.
        struct StaticGroup
        {
            TArray<decltype(Impl::m_Geometries)::Entry*> m_Geometries;
            // A range holds every member of one (entity, geometry); the group owns
            // the ones it staged, not the range.
            struct Member
            {
                decltype(Impl::m_Instances)::InstanceRange* m_Range;
                u64 m_ID;
            };
            TArray<Member> m_Instances;
            u64 m_LastFrame = 0;
        };
        std::unordered_map<u64, StaticGroup> m_StaticGroups;
        StaticGroup* m_OpenGroup = nullptr;

        std::array<u32, GPUSceneUnsupportedCategoryCount> m_UnsupportedCounts{};
        u32 m_CrowdRayRecords = 0;
        GPUSceneFoliageStats m_FoliageCensus;
        GPUSceneAnimatedStats m_AnimatedCensus;

        bool m_UploadPending = false;
        GPUSceneFrameUpdate m_LastFrameUpdate;

        // GPUScene::GetLiveLightSlots (issue #1897): the live light slots,
        // ascending, and their by-address copy. Dirty when the list changed
        // since the last Upload.
        TArray<u32> m_LiveLightSlots;
        Ref<StorageBuffer> m_LiveLightListBuffer;
        u32 m_PublishedLiveLightCount = 0;
        bool m_LiveLightListDirty = false;

        // After every commit or kill of the light table.
        void RefreshLiveLightSlots()
        {
            TArray<u32> live;
            live.Reserve(static_cast<i32>(m_Lights.m_Entries.size()));
            const auto slotCount = static_cast<u32>(m_Lights.m_Slots.size());
            for (u32 slot = 0; slot < slotCount; ++slot)
            {
                if (m_Lights.m_Slots[slot].m_Live)
                    live.Add(slot);
            }
            const bool same = live.Num() == m_LiveLightSlots.Num() &&
                              std::equal(live.GetData(), live.GetData() + live.Num(), m_LiveLightSlots.GetData());
            if (!same)
            {
                m_LiveLightSlots = MoveTemp(live);
                m_LiveLightListDirty = true;
            }
        }

        // A changed list goes into a FRESH allocation, never an in-place
        // write: a submitted frame may still read the previous one by address.
        // The emissive and material texture tables keep the same discipline.
        void UploadLiveLightList()
        {
            if (!m_LiveLightListDirty)
                return;
            // Cleared only once a list is published: a failed allocation keeps
            // it pending, so the next Upload retries instead of leaving the new
            // lights unreachable until the light set changes again.
            const u32 count = static_cast<u32>(m_LiveLightSlots.Num());
            if (count == 0u && RendererAPI::GetAPI() != RendererAPI::API::Vulkan)
            {
                m_LiveLightListBuffer.Reset();
                m_PublishedLiveLightCount = 0u;
                m_LiveLightListDirty = false;
                return;
            }
            // lavapipe can issue the slot load with no active lanes during a
            // ray-query draw (#1939). Keep a readable slot zero in an empty
            // list and publish zero reachable lights independently of its size.
            const u32 emptySlot = 0u;
            const RendererMemoryOwnerScope memoryOwner("GPUScene", MemoryLifetime::Persistent);
            const auto bytes = static_cast<u32>(std::max(count, 1u) * sizeof(u32));
            auto buffer = StorageBuffer::Create(bytes, StorageBuffer::kNoBinding, StorageBufferUsage::DynamicDraw);
            if (!buffer)
            {
                throw std::runtime_error("GPUScene live light list allocation failed");
            }
            buffer->SetData(count > 0u ? m_LiveLightSlots.GetData() : &emptySlot, bytes);
            m_LiveLightListBuffer = std::move(buffer);
            m_PublishedLiveLightCount = count;
            m_LiveLightListDirty = false;
        }

        Impl()
        {
            m_Geometries.m_Binding = GPUSceneBindingLayout::Geometries;
            m_Instances.m_Binding = GPUSceneBindingLayout::Instances;
            m_Materials.m_Binding = GPUSceneBindingLayout::Materials;
            m_Lights.m_Binding = GPUSceneBindingLayout::Lights;
            m_Environments.m_Binding = GPUSceneBindingLayout::Environments;
        }

        // Every per-kind fan-out goes through here so a sixth kind cannot be
        // missed by one of them. Only EndExtraction's commit order (materials
        // before the instances that reference them) is spelled out by hand.
        template<typename Function>
        void ForEachTable(const Function& function)
        {
            function(m_Geometries);
            function(m_Instances);
            function(m_Materials);
            function(m_Lights);
            function(m_Environments);
        }

        template<typename Function>
        void ForEachTable(const Function& function) const
        {
            function(m_Geometries);
            function(m_Instances);
            function(m_Materials);
            function(m_Lights);
            function(m_Environments);
        }

        [[nodiscard]] bool HasGPUResources() const
        {
            bool all = true;
            ForEachTable([&all](const auto& table)
                         { all = all && table.m_Buffer; });
            return all;
        }

        // Registry counters. Upload bytes, timing and the unsupported counts
        // are filled by the caller that knows them.
        [[nodiscard]] GPUSceneFrameStats BuildStats() const
        {
            GPUSceneFrameStats stats{};
            stats.m_Instances = m_Instances.Stats();
            stats.m_Geometries = m_Geometries.Stats();
            stats.m_Materials = m_Materials.Stats();
            stats.m_Lights = m_Lights.Stats();
            stats.m_Environments = m_Environments.Stats();
            return stats;
        }

        void RefreshCapacityStats()
        {
            auto& stats = m_LastFrameUpdate.m_Stats;
            stats.m_Instances.m_BufferCapacity = m_Instances.m_BufferCapacity;
            stats.m_Geometries.m_BufferCapacity = m_Geometries.m_BufferCapacity;
            stats.m_Materials.m_BufferCapacity = m_Materials.m_BufferCapacity;
            stats.m_Lights.m_BufferCapacity = m_Lights.m_BufferCapacity;
            stats.m_Environments.m_BufferCapacity = m_Environments.m_BufferCapacity;
        }

        // Outside a frame (InitializeGPU, Reset) the pending dirty slots are
        // published as the last frame update without being consumed; the next
        // EndExtraction takes them together with that frame's edits.
        void PublishPendingDirtyRanges()
        {
            m_LastFrameUpdate.m_InstanceDirtyRanges = m_Instances.PendingDirtyRanges();
            m_LastFrameUpdate.m_RayInstancesChanged = m_Instances.m_RayInstancesChanged;
            m_LastFrameUpdate.m_GeometryDirtyRanges = m_Geometries.PendingDirtyRanges();
            m_LastFrameUpdate.m_MaterialDirtyRanges = m_Materials.PendingDirtyRanges();
            m_LastFrameUpdate.m_LightDirtyRanges = m_Lights.PendingDirtyRanges();
            m_LastFrameUpdate.m_EnvironmentDirtyRanges = m_Environments.PendingDirtyRanges();
        }
    };

    std::span<const InstanceData> GPUSceneCrowdRange::Commit(u64 serial, std::span<const InstanceData> placements,
                                                             sizet inlineCount, u64 assetNamespace, i32 pickingID)
    {
        if (serial != m_Serial)
        {
            const auto id = [&](sizet row)
            { return placements[row].StableID | (row < inlineCount ? 0u : assetNamespace); };
            const bool continuous = !m_Records.IsEmpty() && serial == m_Serial + 1u;
            const auto oldCount = static_cast<sizet>(m_Records.Num());
            // The common case is a linear in-place update. Snapshot by ID
            // only if rows moved, before overwriting or truncating any row.
            std::unordered_map<u64, glm::mat4> moved;
            if (continuous)
            {
                for (sizet row = 0; row < std::min(oldCount, placements.size()); ++row)
                {
                    if (m_Records[static_cast<i32>(row)].StableID == id(row))
                        continue;
                    moved.reserve(oldCount);
                    for (const auto& record : m_Records)
                        moved.emplace(record.StableID, record.Transform);
                    break;
                }
            }
            m_Records.SetNum(static_cast<i32>(placements.size()), EAllowShrinking::No);
            for (i32 row = 0; row < m_Records.Num(); ++row)
            {
                auto& record = m_Records[row];
                const u64 stableID = id(row);
                const auto old = moved.empty() ? moved.end() : moved.find(stableID);
                const bool aligned = continuous && moved.empty() && static_cast<sizet>(row) < oldCount;
                const bool known = aligned || old != moved.end();
                const glm::mat4 previous = aligned ? record.Transform : (known ? old->second : placements[row].Transform);
                record = placements[row];
                record.StableID = stableID;
                record.Normal = glm::transpose(glm::inverse(record.Transform));
                record.PrevTransform = previous;
                // An owner-local row plus one. Generation zero keeps this
                // distinct from a ray instance or material in global storage.
                record.GPUSceneRef = glm::uvec4(static_cast<u32>(row) + 1u, 0u, 0u, 0u);
                record.CrowdPose.y = known ? 1u : 0u;
                if (record.EntityID < 0)
                    record.EntityID = pickingID;
            }
            m_Serial = serial;
        }
        return { m_Records.GetData(), static_cast<sizet>(m_Records.Num()) };
    }

    std::span<const InstanceData> GPUScene::CommitCrowdRaster(u64 owner, u64 serial, std::span<const InstanceData> placements,
                                                              sizet inlineCount, u64 assetNamespace, i32 pickingID, bool reset)
    {
        auto& crowd = m_Impl->m_Crowds[owner];
        if (reset)
            crowd.m_Range = {};
        crowd.m_LastFrame = m_Impl->m_FrameNumber;
        return crowd.m_Range.Commit(serial, placements, inlineCount, assetNamespace, pickingID);
    }

    const InstanceData* GPUScene::FindCrowdRaster(u64 owner, u64 stableID, u32 rowPlusOne) const
    {
        const auto it = m_Impl->m_Crowds.find(owner);
        if (it == m_Impl->m_Crowds.end() || it->second.m_LastFrame != m_Impl->m_FrameNumber)
            return nullptr;
        const auto& records = it->second.m_Range.m_Records;
        if (!rowPlusOne || rowPlusOne > static_cast<u32>(records.Num()))
            return nullptr;
        const auto& record = records[static_cast<i32>(rowPlusOne - 1u)];
        return record.StableID == stableID ? &record : nullptr;
    }

    GPUScene::GPUScene()
        : m_Impl(std::make_unique<Impl>())
    {
    }

    GPUScene::~GPUScene() = default;
    GPUScene::GPUScene(GPUScene&&) noexcept = default;
    auto GPUScene::operator=(GPUScene&&) noexcept -> GPUScene& = default;

    void GPUScene::BeginExtraction(u64 ownerToken, const glm::vec3& renderOrigin)
    {
        auto& impl = *m_Impl;
        OLO_CORE_ASSERT(!impl.m_Extracting, "GPUScene::BeginExtraction called twice before EndExtraction");
        if (impl.m_HasOwner && impl.m_OwnerToken != ownerToken)
        {
            Reset();
        }

        ++impl.m_FrameNumber;
        impl.ForEachTable([frameNumber = impl.m_FrameNumber](auto& table)
                          { table.BeginFrame(frameNumber); });

        impl.m_OwnerToken = ownerToken;
        impl.m_HasOwner = true;
        impl.m_RenderOrigin = renderOrigin;
        impl.m_UnsupportedCounts.fill(0);
        impl.m_CrowdRayRecords = 0;
        impl.m_FoliageCensus = GPUSceneFoliageStats{};
        impl.m_AnimatedCensus = GPUSceneAnimatedStats{};
        impl.m_ExtractionStart = std::chrono::steady_clock::now();
        impl.m_Extracting = true;
    }

    void GPUScene::ExtractGeometry(const GPUSceneGeometryKey& key, const GPUSceneGeometryInput& input)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractGeometry requires BeginExtraction");
        auto& entry = m_Impl->m_Geometries.Stage(key, input);
        if (m_Impl->m_OpenGroup)
            m_Impl->m_OpenGroup->m_Geometries.Add(&entry);
    }

    void GPUScene::ExtractInstance(const GPUSceneInstanceKey& key, const GPUSceneInstanceInput& input)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractInstance requires BeginExtraction");
        auto& range = m_Impl->m_Instances.Stage(key, input);
        if (m_Impl->m_OpenGroup)
            m_Impl->m_OpenGroup->m_Instances.Add({ &range, key.m_InstanceId });
    }

    void GPUScene::BeginStaticGroup(u64 group)
    {
        auto& impl = *m_Impl;
        OLO_CORE_ASSERT(impl.m_Extracting, "GPUScene::BeginStaticGroup requires BeginExtraction");
        OLO_CORE_ASSERT(!impl.m_OpenGroup, "GPUScene::BeginStaticGroup: another group is open");
        Impl::StaticGroup& open = impl.m_StaticGroups[group];
        open.m_Geometries.Reset();
        open.m_Instances.Reset();
        open.m_LastFrame = impl.m_FrameNumber;
        impl.m_OpenGroup = &open;
    }

    void GPUScene::EndStaticGroup()
    {
        m_Impl->m_OpenGroup = nullptr;
    }

    bool GPUScene::RetainStaticGroup(u64 group)
    {
        auto& impl = *m_Impl;
        OLO_CORE_ASSERT(impl.m_Extracting, "GPUScene::RetainStaticGroup requires BeginExtraction");
        const auto it = impl.m_StaticGroups.find(group);
        if (it == impl.m_StaticGroups.end() || it->second.m_LastFrame + 1u != impl.m_FrameNumber)
            return false;
        for (auto* geometry : it->second.m_Geometries)
            impl.m_Geometries.Retain(*geometry);
        for (const auto& member : it->second.m_Instances)
            member.m_Range->Keep(member.m_ID);
        it->second.m_LastFrame = impl.m_FrameNumber;
        return true;
    }

    void GPUScene::ExtractRigidInstances(u64 owner, const GPUSceneMaterialKey& material, u32 visibilityMask,
                                         std::span<const InstanceData> members, std::span<const u32> proxyIndices,
                                         std::span<const std::optional<GPUSceneGeometryKey>> geometry)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractRigidInstances requires BeginExtraction");
        // Cache one range per occupied proxy. Map insertions preserve
        // iterators. A larger palette still uses the same range storage.
        auto& entries = m_Impl->m_Instances.m_Entries;
        std::array<decltype(entries.begin()), 32> next;
        next.fill(entries.end());
        for (sizet row = 0; row < members.size(); ++row)
        {
            if (row >= proxyIndices.size() || proxyIndices[row] >= geometry.size() ||
                !geometry[proxyIndices[row]])
            {
                ReportUnsupported(GPUSceneUnsupportedCategory::NotExtractable);
                continue;
            }
            const auto& member = members[row];
            const u32 proxy = proxyIndices[row];
            const GPUSceneInstanceKey key{ owner, *geometry[proxy], 0u };
            auto cursor = proxy < next.size() ? next[proxy] : entries.end();
            if (cursor == entries.end())
                cursor = entries.try_emplace(key).first;
            cursor->second.Stage(member.StableID, { .m_WorldTransform = member.Transform,
                                                    .m_Material = material,
                                                    .m_VisibilityMask = visibilityMask,
                                                    .m_Tint = InstanceTint(member.Color) });
            ++m_Impl->m_CrowdRayRecords;
            if (proxy < next.size())
                next[proxy] = cursor;
        }
    }

    void GPUScene::ExtractMaterial(const GPUSceneMaterialKey& key, const GPUSceneMaterialInput& input)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractMaterial requires BeginExtraction");
        m_Impl->m_Materials.Stage(key, input);
    }

    void GPUScene::ExtractLight(const GPUSceneLightKey& key, const GPUSceneLightInput& input)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractLight requires BeginExtraction");
        m_Impl->m_Lights.Stage(key, input);
    }

    void GPUScene::ExtractEnvironment(const GPUSceneEnvironmentKey& key, const GPUSceneEnvironmentInput& input)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ExtractEnvironment requires BeginExtraction");
        m_Impl->m_Environments.Stage(key, input);
    }

    bool GPUScene::IsMaterialStaged(const GPUSceneMaterialKey& key) const
    {
        return m_Impl->m_Extracting && m_Impl->m_Materials.IsStaged(key);
    }

    void GPUScene::ReportUnsupported(GPUSceneUnsupportedCategory category, u32 count)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ReportUnsupported requires BeginExtraction");
        const auto index = static_cast<sizet>(category);
        OLO_CORE_ASSERT(index < m_Impl->m_UnsupportedCounts.size(), "Invalid GPUScene unsupported category");
        m_Impl->m_UnsupportedCounts[index] += count;
    }

    void GPUScene::ForgetMotionHistory()
    {
        m_Impl->m_ForgetMotionHistory = true;
        m_Impl->m_Crowds.clear();
    }

    bool GPUScene::HasOwner(u64 ownerToken) const
    {
        return m_Impl->m_HasOwner && m_Impl->m_OwnerToken == ownerToken;
    }

    void GPUScene::ShiftOrigin(const glm::vec3& shift)
    {
        const glm::vec4 offset(shift, 0.0f);
        for (auto& [owner, crowd] : m_Impl->m_Crowds)
            for (auto& record : crowd.m_Range.m_Records)
                record.Transform[3] += offset;
        for (auto& slot : m_Impl->m_Instances.m_Slots)
        {
            if (slot.m_Live)
            {
                slot.m_Input.m_WorldTransform[3] += offset;
            }
        }
        for (auto& [key, range] : m_Impl->m_Instances.m_Entries)
            range.m_Settled = false;
    }

    void GPUScene::ReportFoliageCensus(const GPUSceneFoliageStats& census)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ReportFoliageCensus requires BeginExtraction");
        auto& total = m_Impl->m_FoliageCensus;
        total.m_CanonicalInstances += census.m_CanonicalInstances;
        total.m_MeshCardInstances += census.m_MeshCardInstances;
        total.m_ImpostorInstances += census.m_ImpostorInstances;
        total.m_AuthoredMeshInstances += census.m_AuthoredMeshInstances;
        total.m_UnsupportedInstances += census.m_UnsupportedInstances;
        total.m_UnsupportedVariants += census.m_UnsupportedVariants;
        total.m_SpatialGroups += census.m_SpatialGroups;
    }

    void GPUScene::ReportAnimatedCensus(const GPUSceneAnimatedStats& census)
    {
        OLO_CORE_ASSERT(m_Impl->m_Extracting, "GPUScene::ReportAnimatedCensus requires BeginExtraction");
        auto& total = m_Impl->m_AnimatedCensus;
        total.m_CanonicalInstances += census.m_CanonicalInstances;
        total.m_SurfacesWithHistory += census.m_SurfacesWithHistory;
        total.m_SurfacesWithoutHistory += census.m_SurfacesWithoutHistory;
        total.m_CanonicalEntities += census.m_CanonicalEntities;
        total.m_UnsupportedInstances += census.m_UnsupportedInstances;
        total.m_UnsupportedVariants += census.m_UnsupportedVariants;
    }

    GPUSceneFrameUpdate GPUScene::EndExtraction()
    {
        OLO_PERF_SCOPE_AUTO("GPUScene::EndExtraction");
        auto& impl = *m_Impl;
        OLO_CORE_ASSERT(impl.m_Extracting, "GPUScene::EndExtraction requires BeginExtraction");

        const u64 frameNumber = impl.m_FrameNumber;
        auto prune = ScopedHeadlessProfiler::Zone("GPUScene::RemoveUnstaged");
        // Another view may still submit last frame's owner for the first
        // time this frame. Retain its storage without publishing stale rows.
        std::erase_if(impl.m_Crowds, [frameNumber](const auto& pair)
                      { return frameNumber - pair.second.m_LastFrame > 1u; });
        impl.m_OpenGroup = nullptr;
        std::erase_if(impl.m_StaticGroups, [frameNumber](const auto& pair)
                      { return pair.second.m_LastFrame != frameNumber; });
        impl.ForEachTable([frameNumber](auto& table)
                          { table.RemoveUnstaged(frameNumber); });
        prune.reset();

        impl.m_Geometries.CommitStaged(
            frameNumber,
            [](const GPUSceneGeometryKey&, const GPUSceneGeometryInput& input, u32, const auto& slot)
            {
                GPUSceneGeometry record{};
                record.VertexBufferIndex = input.m_VertexBuffer.Index;
                record.VertexBufferGeneration = input.m_VertexBuffer.Generation;
                record.IndexBufferIndex = input.m_IndexBuffer.Index;
                record.IndexBufferGeneration = input.m_IndexBuffer.Generation;
                record.VertexAddress = input.m_VertexAddress;
                record.IndexAddress = input.m_IndexAddress;
                record.VertexFormat = input.m_VertexFormat;
                record.IndexFormat = input.m_IndexFormat;
                record.FirstIndex = input.m_FirstIndex;
                record.IndexCount = input.m_IndexCount;
                record.BaseVertex = input.m_BaseVertex;
                record.VertexCount = input.m_VertexCount;
                record.Generation = slot.m_Generation;
                record.Flags = input.m_Flags | GPUSceneGeometryFlagActive;
                return record;
            },
            AlwaysCompatible{});

        // Materials and environments before instances: an instance resolves
        // its material slot and generation from this frame's commit.
        impl.m_Materials.CommitStaged(
            frameNumber,
            [](const GPUSceneMaterialKey&, const GPUSceneMaterialInput& input, u32 index, const auto& slot)
            { return EncodeGPUSceneMaterial(input, index, slot.m_Generation); },
            [](const GPUSceneMaterial& previous, const GPUSceneMaterial& next)
            { return IsCompatibleGPUSceneMaterialEdit(previous, next); });

        impl.m_Lights.CommitStaged(
            frameNumber,
            [origin = impl.m_RenderOrigin](const GPUSceneLightKey&, const GPUSceneLightInput& input, u32 index,
                                           const auto& slot)
            { return EncodeGPUSceneLight(input, origin, index, slot.m_Generation); },
            AlwaysCompatible{});
        impl.RefreshLiveLightSlots();

        impl.m_Environments.CommitStaged(
            frameNumber,
            [](const GPUSceneEnvironmentKey&, const GPUSceneEnvironmentInput& input, u32 index, const auto& slot)
            { return EncodeGPUSceneEnvironment(input, index, slot.m_Generation); },
            [](const GPUSceneEnvironment& previous, const GPUSceneEnvironment& next)
            { return IsCompatibleGPUSceneEnvironmentEdit(previous, next); });

        u32 instancesWithHistory = 0;
        // A settled record names its geometry and material by handle and holds
        // render-relative transforms, so it keeps its bytes only while none of
        // those moved.
        const bool geometriesChanged = std::exchange(impl.m_Geometries.m_HandlesChanged, false);
        const bool materialsChanged = std::exchange(impl.m_Materials.m_HandlesChanged, false);
        const bool reuseSettled = !geometriesChanged && !materialsChanged && !impl.m_ForgetMotionHistory &&
                                  Math::BitwiseEqual(impl.m_EncodedOrigin, impl.m_RenderOrigin);
        impl.m_EncodedOrigin = impl.m_RenderOrigin;
        auto commitInstances = ScopedHeadlessProfiler::Zone("GPUScene::CommitInstances");
        // Instance ranges are contiguous by geometry. Adjacent members
        // normally share their material too, even when their tints differ.
        std::optional<GPUSceneGeometryKey> lastGeometry;
        std::optional<GPUSceneMaterialKey> lastMaterial;
        GPUSceneHandle geometryHandle, materialHandle;
        impl.m_Instances.CommitStaged(
            frameNumber,
            [&](const GPUSceneInstanceKey& key, const GPUSceneInstanceInput& input, u32 index, const auto& slot)
            {
                // A live slot's stored input is last frame's transform; a fresh
                // or reused slot, or any slot after ForgetMotionHistory, has no
                // history and starts static.
                const bool hasHistory = slot.m_Live && !impl.m_ForgetMotionHistory;
                if (hasHistory)
                    ++instancesWithHistory;
                const glm::mat4& previousWorldTransform = hasHistory
                                                              ? slot.m_Input.m_WorldTransform
                                                              : input.m_WorldTransform;
                if (lastGeometry != key.m_Geometry)
                {
                    lastGeometry = key.m_Geometry;
                    geometryHandle = impl.m_Geometries.Find(key.m_Geometry);
                }
                if (lastMaterial != input.m_Material)
                {
                    lastMaterial = input.m_Material;
                    materialHandle = impl.m_Materials.Find(input.m_Material);
                }

                GPUSceneInstance record{};
                record.CurrentTransform = EncodeTransform(input.m_WorldTransform, impl.m_RenderOrigin);
                record.PreviousTransform = EncodeTransform(previousWorldTransform, impl.m_RenderOrigin);
                record.GeometryIndex = geometryHandle.m_Index;
                record.GeometryGeneration = geometryHandle.m_Generation;
                record.MaterialIndex = materialHandle.m_Index;
                record.MaterialGeneration = materialHandle.m_Generation;
                record.StableIndex = index;
                record.VisibilityMask = input.m_VisibilityMask;
                record.Flags = input.m_Flags | GPUSceneInstanceFlagActive;
                record.Generation = slot.m_Generation;
                // Verbatim from the input, NOT slot-derived like the transform
                // above — GPUSceneTypes.h states why the two rules differ
                // (issue #1228).
                record.DeformationRevision = input.m_DeformationRevision;
                record.PreviousDeformationRevision = input.m_PrevDeformationRevision;
                record.DeformationResetCause = input.m_DeformationResetCause;
                record.DeformedContentRevision = input.m_DeformedContentRevision;
                record.Tint = glm::vec4(input.m_Tint, 1.0f);
                return record;
            },
            AlwaysCompatible{}, reuseSettled,
            [&instancesWithHistory](u32 records)
            { instancesWithHistory += records; });
        commitInstances.reset();
        impl.m_ForgetMotionHistory = false; // one commit, see ForgetMotionHistory

        impl.m_Extracting = false;
        const auto extractionEnd = std::chrono::steady_clock::now();
        const f64 extractionTimeMs =
            std::chrono::duration<f64, std::milli>(extractionEnd - impl.m_ExtractionStart).count();
        const u32 unsupportedTotal =
            std::accumulate(impl.m_UnsupportedCounts.begin(), impl.m_UnsupportedCounts.end(), 0u);

        GPUSceneFrameStats stats = impl.BuildStats();
        stats.m_InstancesWithHistory = instancesWithHistory;
        stats.m_CrowdRayRecords = impl.m_CrowdRayRecords;
        stats.m_UnsupportedTotal = unsupportedTotal;
        stats.m_ExtractionTimeMs = extractionTimeMs;
        stats.m_UnsupportedCounts = impl.m_UnsupportedCounts;
        stats.m_Foliage = impl.m_FoliageCensus;
        stats.m_Animated = impl.m_AnimatedCensus;
        impl.m_LastFrameUpdate = GPUSceneFrameUpdate{
            .m_InstanceDirtyRanges = impl.m_Instances.TakeDirtyRanges(),
            .m_GeometryDirtyRanges = impl.m_Geometries.TakeDirtyRanges(),
            .m_MaterialDirtyRanges = impl.m_Materials.TakeDirtyRanges(),
            .m_LightDirtyRanges = impl.m_Lights.TakeDirtyRanges(),
            .m_EnvironmentDirtyRanges = impl.m_Environments.TakeDirtyRanges(),
            .m_Stats = stats,
            .m_RayInstancesChanged = std::exchange(impl.m_Instances.m_RayInstancesChanged, false),
        };
        impl.m_UploadPending = true;
        return impl.m_LastFrameUpdate;
    }

    void GPUScene::InitializeGPU(const GPUSceneCapacities& capacities)
    {
        if (HasGPUResources())
        {
            return;
        }

        m_Impl->m_Instances.InitializeGPU(capacities.m_Instances);
        m_Impl->m_Geometries.InitializeGPU(capacities.m_Geometries);
        m_Impl->m_Materials.InitializeGPU(capacities.m_Materials);
        m_Impl->m_Lights.InitializeGPU(capacities.m_Lights);
        m_Impl->m_Environments.InitializeGPU(capacities.m_Environments);
        // The first Vulkan upload needs a backing slot even if extraction
        // has always published an empty CPU list.
        if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan)
            m_Impl->m_LiveLightListDirty = true;

        m_Impl->PublishPendingDirtyRanges();
        m_Impl->RefreshCapacityStats();
        m_Impl->m_UploadPending = true;
    }

    void GPUScene::Upload()
    {
        OLO_PERF_SCOPE_AUTO("GPUScene::Upload");
        auto& impl = *m_Impl;
        OLO_CORE_ASSERT(HasGPUResources(), "GPUScene::Upload requires InitializeGPU");
        OLO_CORE_ASSERT(!impl.m_Extracting, "GPUScene::Upload cannot run during extraction");
        if (!HasGPUResources() || !impl.m_UploadPending)
        {
            return;
        }

        auto& update = impl.m_LastFrameUpdate;
        auto& stats = update.m_Stats;
        u32 growthEvents = 0;
        {
            OLO_PERF_SCOPE_AUTO("GPUScene::UploadGeometries");
            stats.m_Geometries.m_UploadBytes = impl.m_Geometries.Upload(update.m_GeometryDirtyRanges, growthEvents);
        }
        {
            OLO_PERF_SCOPE_AUTO("GPUScene::UploadMaterials");
            stats.m_Materials.m_UploadBytes = impl.m_Materials.Upload(update.m_MaterialDirtyRanges, growthEvents);
        }
        stats.m_Lights.m_UploadBytes = impl.m_Lights.Upload(update.m_LightDirtyRanges, growthEvents);
        impl.UploadLiveLightList();
        stats.m_Environments.m_UploadBytes =
            impl.m_Environments.Upload(update.m_EnvironmentDirtyRanges, growthEvents);
        {
            OLO_PERF_SCOPE_AUTO("GPUScene::UploadInstances");
            stats.m_Instances.m_UploadBytes = impl.m_Instances.Upload(update.m_InstanceDirtyRanges, growthEvents);
        }
        stats.m_UploadBytes = stats.m_Instances.m_UploadBytes + stats.m_Geometries.m_UploadBytes +
                              stats.m_Materials.m_UploadBytes + stats.m_Lights.m_UploadBytes +
                              stats.m_Environments.m_UploadBytes;
        stats.m_BufferGrowthEvents = growthEvents;
        impl.RefreshCapacityStats();
        impl.m_UploadPending = false;
    }

    void GPUScene::Bind() const
    {
        OLO_CORE_ASSERT(HasGPUResources(), "GPUScene::Bind requires InitializeGPU");
        if (HasGPUResources())
        {
            m_Impl->ForEachTable([](const auto& table)
                                 { table.m_Buffer->Bind(); });
        }
    }

    bool GPUScene::BindMaterials() const
    {
        if (!m_Impl->m_Materials.m_Buffer)
        {
            return false;
        }
        m_Impl->m_Materials.m_Buffer->Bind();
        return true;
    }

    void GPUScene::Shutdown()
    {
        Reset();
        m_Impl->ForEachTable([](auto& table)
                             { table.Shutdown(); });
        m_Impl->m_LiveLightListBuffer.Reset();
        m_Impl->m_PublishedLiveLightCount = 0;
        // A later InitializeGPU starts with no buffer: republish whatever list
        // the CPU side still holds.
        m_Impl->m_LiveLightListDirty = !m_Impl->m_LiveLightSlots.IsEmpty();
        m_Impl->RefreshCapacityStats();
        m_Impl->m_UploadPending = false;
    }

    bool GPUScene::HasGPUResources() const
    {
        return m_Impl->HasGPUResources();
    }

    RHI::ResourceHandle GPUScene::GetInstanceBufferHandle() const
    {
        return m_Impl->m_Instances.BufferHandle();
    }

    RHI::ResourceHandle GPUScene::GetGeometryBufferHandle() const
    {
        return m_Impl->m_Geometries.BufferHandle();
    }

    RHI::ResourceHandle GPUScene::GetMaterialBufferHandle() const
    {
        return m_Impl->m_Materials.BufferHandle();
    }

    std::array<u64, 3> GPUScene::GetRayTracingReadAddresses() const
    {
        return { m_Impl->m_Instances.CommandOrderedAddress(), m_Impl->m_Geometries.CommandOrderedAddress(),
                 m_Impl->m_Materials.CommandOrderedAddress() };
    }

    RHI::ResourceHandle GPUScene::GetLightBufferHandle() const
    {
        return m_Impl->m_Lights.BufferHandle();
    }

    RHI::ResourceHandle GPUScene::GetEnvironmentBufferHandle() const
    {
        return m_Impl->m_Environments.BufferHandle();
    }

    GPUSceneHandle GPUScene::FindGeometry(const GPUSceneGeometryKey& key) const
    {
        return m_Impl->m_Geometries.Find(key);
    }

    GPUSceneHandle GPUScene::FindInstance(const GPUSceneInstanceKey& key) const
    {
        return m_Impl->m_Instances.Find(key);
    }

    GPUSceneHandle GPUScene::FindMaterial(const GPUSceneMaterialKey& key) const
    {
        return m_Impl->m_Materials.Find(key);
    }

    GPUSceneHandle GPUScene::FindLight(const GPUSceneLightKey& key) const
    {
        return m_Impl->m_Lights.Find(key);
    }

    GPUSceneHandle GPUScene::FindEnvironment(const GPUSceneEnvironmentKey& key) const
    {
        return m_Impl->m_Environments.Find(key);
    }

    bool GPUScene::IsGeometryHandleLive(GPUSceneHandle handle) const
    {
        return m_Impl->m_Geometries.IsLive(handle);
    }

    bool GPUScene::IsInstanceHandleLive(GPUSceneHandle handle) const
    {
        return m_Impl->m_Instances.IsLive(handle);
    }

    bool GPUScene::IsMaterialHandleLive(GPUSceneHandle handle) const
    {
        return m_Impl->m_Materials.IsLive(handle);
    }

    bool GPUScene::IsLightHandleLive(GPUSceneHandle handle) const
    {
        return m_Impl->m_Lights.IsLive(handle);
    }

    bool GPUScene::IsEnvironmentHandleLive(GPUSceneHandle handle) const
    {
        return m_Impl->m_Environments.IsLive(handle);
    }

    const GPUSceneGeometry* GPUScene::GetGeometryRecord(GPUSceneHandle handle) const
    {
        return m_Impl->m_Geometries.Get(handle);
    }

    const GPUSceneInstance* GPUScene::GetInstanceRecord(GPUSceneHandle handle) const
    {
        return m_Impl->m_Instances.Get(handle);
    }

    const GPUSceneMaterial* GPUScene::GetMaterialRecord(GPUSceneHandle handle) const
    {
        return m_Impl->m_Materials.Get(handle);
    }

    const GPUSceneLight* GPUScene::GetLightRecord(GPUSceneHandle handle) const
    {
        return m_Impl->m_Lights.Get(handle);
    }

    const GPUSceneEnvironment* GPUScene::GetEnvironmentRecord(GPUSceneHandle handle) const
    {
        return m_Impl->m_Environments.Get(handle);
    }

    const GPUSceneFrameUpdate& GPUScene::GetLastFrameUpdate() const
    {
        return m_Impl->m_LastFrameUpdate;
    }

    u32 GPUScene::GetInstanceSlotCount() const
    {
        return m_Impl->m_Instances.PublishedCount();
    }

    u32 GPUScene::GetGeometrySlotCount() const
    {
        return static_cast<u32>(m_Impl->m_Geometries.m_Slots.size());
    }

    u32 GPUScene::GetMaterialSlotCount() const
    {
        return static_cast<u32>(m_Impl->m_Materials.m_Slots.size());
    }

    const GPUSceneInstance* GPUScene::GetLiveInstanceRecordBySlot(u32 slot) const
    {
        const auto& table = m_Impl->m_Instances;
        if (slot >= table.m_Slots.size() || !table.m_Slots[slot].m_Live)
        {
            return nullptr;
        }
        const GPUSceneInstance& record = table.m_Records[slot];
        // Belt AND braces, deliberately: m_Live is the CPU-side truth and the
        // Active flag is what the record itself claims. A tombstone clears the
        // flag, and a saturated generation counter can leave m_Live's twin —
        // the handle generation — indistinguishable from a live one, so the
        // flag is the check that still holds at u32 max.
        return (record.Flags & GPUSceneInstanceFlagActive) != 0u ? &record : nullptr;
    }

    const GPUSceneGeometry* GPUScene::GetLiveGeometryRecordBySlot(u32 slot, u32 generation) const
    {
        const auto& table = m_Impl->m_Geometries;
        if (slot >= table.m_Slots.size() || !table.m_Slots[slot].m_Live ||
            table.m_Slots[slot].m_Generation != generation)
        {
            return nullptr;
        }
        const GPUSceneGeometry& record = table.m_Records[slot];
        return (record.Flags & GPUSceneGeometryFlagActive) != 0u ? &record : nullptr;
    }

    const GPUSceneMaterial* GPUScene::GetLiveMaterialRecordBySlot(u32 slot, u32 generation) const
    {
        const auto& table = m_Impl->m_Materials;
        if (slot >= table.m_Slots.size() || !table.m_Slots[slot].m_Live ||
            table.m_Slots[slot].m_Generation != generation)
        {
            return nullptr;
        }
        const GPUSceneMaterial& record = table.m_Records[slot];
        return (record.Flags & GPUSceneMaterialFlagActive) != 0u ? &record : nullptr;
    }

    u32 GPUScene::GetLightSlotCount() const
    {
        return static_cast<u32>(m_Impl->m_Lights.m_Slots.size());
    }

    const GPUSceneLight* GPUScene::GetLiveLightRecordBySlot(u32 slot) const
    {
        const auto& table = m_Impl->m_Lights;
        if (slot >= table.m_Slots.size() || !table.m_Slots[slot].m_Live)
        {
            return nullptr;
        }
        const GPUSceneLight& record = table.m_Records[slot];
        return (record.Flags & GPUSceneLightFlagActive) != 0u ? &record : nullptr;
    }

    std::span<const u32> GPUScene::GetLiveLightSlots() const
    {
        const auto& live = m_Impl->m_LiveLightSlots;
        return { live.GetData(), static_cast<sizet>(live.Num()) };
    }

    u64 GPUScene::GetLiveLightListDeviceAddress() const
    {
        const auto& buffer = m_Impl->m_LiveLightListBuffer;
        return buffer ? buffer->GetDeviceAddress() : 0u;
    }

    glm::uvec4 GPUScene::GetLiveLightListLane(u32 maxLights) const
    {
        const u64 address = GetLiveLightListDeviceAddress();
        // The buffer is published by Upload(); between an EndExtraction that
        // changed the list and that Upload, the address names the previous
        // list, so the count must come from the same publication. An absent
        // buffer is zero reachable lights, never a count with no list.
        const u32 published = address != 0u ? m_Impl->m_PublishedLiveLightCount : 0u;
        const u32 reachable = std::min(published, maxLights);
        return { static_cast<u32>(address & 0xFFFFFFFFull), static_cast<u32>(address >> 32u), reachable,
                 published - reachable };
    }

    const glm::vec3& GPUScene::GetRenderOrigin() const
    {
        return m_Impl->m_RenderOrigin;
    }

    void GPUScene::Reset()
    {
        m_Impl->m_StaticGroups.clear();
        m_Impl->m_OpenGroup = nullptr;
        auto& impl = *m_Impl;
        // Every reset retires the Vulkan instance table as one unit (#2041),
        // not only a change of owner: Reset forgets the owner, so after a
        // world reset (Renderer3D::ResetSceneState, #2108) or an asset reload
        // the next owner is not a change, and a large world's dead slots would
        // otherwise stay below the small next world's live ones.
        if (RendererAPI::GetAPI() == RendererAPI::API::Vulkan && impl.m_Instances.BeginNewInstanceTable())
            impl.m_Instances.ReleaseHeldVersion();
        impl.ForEachTable([frameNumber = impl.m_FrameNumber](auto& table)
                          { table.ResetLive(frameNumber); });
        impl.RefreshLiveLightSlots();

        impl.m_Crowds.clear();
        impl.m_OwnerToken = 0;
        impl.m_HasOwner = false;
        impl.m_Extracting = false;
        impl.m_UnsupportedCounts.fill(0);
        impl.m_CrowdRayRecords = 0;
        impl.m_FoliageCensus = GPUSceneFoliageStats{};
        impl.m_AnimatedCensus = GPUSceneAnimatedStats{};
        impl.m_LastFrameUpdate = GPUSceneFrameUpdate{};
        impl.m_LastFrameUpdate.m_Stats = impl.BuildStats();
        impl.PublishPendingDirtyRanges();
        impl.m_UploadPending = true;
    }
} // namespace OloEngine
