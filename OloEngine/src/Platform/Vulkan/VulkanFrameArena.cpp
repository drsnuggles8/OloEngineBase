#include "OloEnginePCH.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanTrackedAllocation.h"
#include "Platform/Vulkan/VulkanQueueSelection.h"
#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanRecordingContext.h"
#include "Platform/Vulkan/VulkanTransientResources.h"
#include "OloEngine/Memory/AlignmentTemplates.h"

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <cstring>

namespace OloEngine
{
    VulkanFrameArena& VulkanFrameArena::Get()
    {
        static auto* s_Instance = new VulkanFrameArena(); // deliberately leaked
        return *s_Instance;
    }

    bool VulkanFrameArena::Backing::Create(VulkanDevice& device, u64 size, u64 alignment)
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = size;
        // The one buffer serves every root-data consumer: UBO-shaped and
        // SSBO-shaped block mappings (INDIRECT_ADDRESS reads), GPU-written
        // indirect args (§4.2), and plain device-address dereferences.
        bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                           VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                           VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        // #808: a buffer both queues can reach must be CONCURRENT — the set a
        // compute dispatch touches is not statically known on a bindless
        // backend, so no ownership transfer can cover it. No-op without an
        // async compute queue. See VulkanQueueSelection.h.
        const VulkanQueueSelection::CrossQueueBufferSharing crossQueueSharing;
        crossQueueSharing.ApplyTo(bufferInfo);

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        // Persistently mapped, sequential-write: the CPU writes root
        // structs directly into GPU-visible memory. DEVICE_LOCAL is
        // preferred (ReBAR/UMA — the ADR 0010 driver floor makes this the
        // expected placement); VMA falls back to plain host-visible when
        // the BAR window can't take it, which is slower but correct.
        allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT |
                          VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
        allocInfo.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        VmaAllocationInfo resultInfo{};
        const VkResult result = TrackedVmaCreateBufferWithAlignment(device.GetAllocator(), &bufferInfo, &allocInfo, alignment,
                                                                    &Buffer, &Allocation, &resultInfo);
        if (result != VK_SUCCESS)
        {
            OLO_CORE_ERROR("VulkanFrameArena: vmaCreateBuffer failed (VkResult {})",
                           static_cast<int>(result));
            return false;
        }
        Mapped = resultInfo.pMappedData;

        VkBufferDeviceAddressInfo addressInfo{};
        addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        addressInfo.buffer = Buffer;
        BaseAddress = vkGetBufferDeviceAddress(device.GetDevice(), &addressInfo);

        // Real failure checks, not assert-only: a null mapping or a zero
        // device address in a release build would otherwise flow into
        // pointer arithmetic and root structs (asserts compile out).
        if (Mapped == nullptr || BaseAddress == 0 || !IsAligned(BaseAddress, alignment))
        {
            OLO_CORE_ERROR("VulkanFrameArena: slot came up unusable (mapped={}, address={:#x}) — releasing",
                           Mapped != nullptr, BaseAddress);
            TrackedVmaDestroyBuffer(device.GetAllocator(), Buffer, Allocation);
            *this = {};
            return false;
        }

        // AUTO + SEQUENTIAL_WRITE may land on non-coherent host-visible
        // memory (not on the desktop ReBAR floor, but correctness must not
        // depend on that): record whether writes need an explicit flush.
        VkMemoryPropertyFlags memoryFlags = 0;
        vmaGetAllocationMemoryProperties(device.GetAllocator(), Allocation, &memoryFlags);
        NeedsFlush = (memoryFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0;
        return true;
    }

    VulkanFrameArenaAllocation VulkanFrameArena::Backing::Range(u64 offset) const
    {
        return {
            .Cpu = static_cast<u8*>(Mapped) + offset,
            .Gpu = BaseAddress + offset,
            .Offset = offset,
            .Buffer = Buffer,
            .FlushAllocation = NeedsFlush ? Allocation : VK_NULL_HANDLE,
        };
    }

    bool VulkanFrameArena::EnsureBuffers()
    {
        if (m_Slots[0].Buffer != VK_NULL_HANDLE)
        {
            return true;
        }

        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            static bool s_Warned = false;
            if (!s_Warned)
            {
                s_Warned = true;
                OLO_CORE_WARN("VulkanFrameArena: no live VulkanDevice — root-data "
                              "allocations will fail until a device is up");
            }
            return false;
        }

        const RendererMemoryOwnerScope memoryOwner("VulkanFrameArena", MemoryLifetime::PerFrame); // #1342
        VkPhysicalDeviceMaintenance4Properties limits{};
        limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &limits;
        vkGetPhysicalDeviceProperties2(device->GetPhysicalDevice(), &properties);
        m_MaxBufferSize = limits.maxBufferSize;
        for (Slot& slot : m_Slots)
        {
            if (!slot.Create(*device, kSlotCapacityBytes, 256))
            {
                ReleaseBuffers();
                return false;
            }
        }
        // Capacity: every slot (one per frame in flight). Demand: what the current slot
        // has claimed — between frames, the last frame's high-water mark.
        m_MemoryReporter = RendererMemoryReporterHandle([this](TArray<MemoryCapacityRow>& rows)
                                                        {
            MemoryCapacityRow row;
            row.Owner = "VulkanFrameArena";
            row.Category = "Per-frame root-data arena (one slot per frame in flight)";
            row.Lifetime = MemoryLifetime::PerFrame;
            row.Source = MemorySizeSource::Committed;
            row.CapacityBytes = static_cast<u64>(kFramesInFlight) * kSlotCapacityBytes;
            row.ActiveDemandBytes = GetCurrentSlotUsedBytes();
            rows.Add(std::move(row)); });
        return true;
    }

    bool VulkanFrameArena::EnsureNullBlock()
    {
        if (m_NullBlockAddress != 0)
        {
            return true;
        }
        auto* device = VulkanDevice::Get();
        if (device == nullptr)
        {
            return false;
        }

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = kNullBlockBytes;
        bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        // #808: a buffer both queues can reach must be CONCURRENT — the set a
        // compute dispatch touches is not statically known on a bindless
        // backend, so no ownership transfer can cover it. No-op without an
        // async compute queue. See VulkanQueueSelection.h.
        const VulkanQueueSelection::CrossQueueBufferSharing crossQueueSharing;
        crossQueueSharing.ApplyTo(bufferInfo);

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
        allocInfo.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        VmaAllocationInfo resultInfo{};
        if (TrackedVmaCreateBuffer(device->GetAllocator(), &bufferInfo, &allocInfo, &m_NullBlockBuffer,
                                   &m_NullBlockAllocation, &resultInfo) != VK_SUCCESS ||
            resultInfo.pMappedData == nullptr)
        {
            OLO_CORE_ERROR("VulkanFrameArena: null-block creation failed — unfed bindings stay at address 0");
            if (m_NullBlockBuffer != VK_NULL_HANDLE || m_NullBlockAllocation != VK_NULL_HANDLE)
            {
                TrackedVmaDestroyBuffer(device->GetAllocator(), m_NullBlockBuffer, m_NullBlockAllocation);
                m_NullBlockBuffer = VK_NULL_HANDLE;
                m_NullBlockAllocation = VK_NULL_HANDLE;
            }
            return false;
        }
        std::memset(resultInfo.pMappedData, 0, kNullBlockBytes);
        vmaFlushAllocation(device->GetAllocator(), m_NullBlockAllocation, 0, kNullBlockBytes);

        VkBufferDeviceAddressInfo addressInfo{};
        addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        addressInfo.buffer = m_NullBlockBuffer;
        m_NullBlockAddress = vkGetBufferDeviceAddress(device->GetDevice(), &addressInfo);
        if (m_NullBlockAddress == 0)
        {
            // A zero address is the failure this block exists to prevent —
            // release the orphaned buffer so a later call can retry cleanly.
            OLO_CORE_ERROR("VulkanFrameArena: null-block device address is 0 — releasing and leaving unfed "
                           "bindings at address 0");
            TrackedVmaDestroyBuffer(device->GetAllocator(), m_NullBlockBuffer, m_NullBlockAllocation);
            m_NullBlockBuffer = VK_NULL_HANDLE;
            m_NullBlockAllocation = VK_NULL_HANDLE;
            return false;
        }
        return true;
    }

    void VulkanFrameArena::BeginFrame(u32 frameSlot)
    {
        OLO_CORE_ASSERT(frameSlot < kFramesInFlight, "VulkanFrameArena: frame slot out of range");
        OLO_CORE_ASSERT(CurrentVulkanWorkerContext() == nullptr,
                        "VulkanFrameArena: BeginFrame from a worker context — render thread only");
        if (!EnsureBuffers() || !EnsureNullBlock())
            AllocationFailed(0);
        const u64 priorUsed = m_Slots[m_CurrentSlot].Cursor.load(std::memory_order_relaxed);
        // Report only a new fixed-slot peak. The consumer totals include
        // writes to additional buffers, booked separately by the tracker.
        if (priorUsed != 0 && priorUsed > m_ReportedPeakBytes + m_ReportedPeakBytes / 8u)
        {
            m_ReportedPeakBytes = priorUsed;
            OLO_CORE_INFO("VulkanFrameArena: new frame high-water {}/{} B; requested root={} uniform={} vertex={} storage={} rt={} dispatch={}",
                          priorUsed, kSlotCapacityBytes,
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::RootData),
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::UniformSnapshot),
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::VertexSnapshot),
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::StorageSnapshot),
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::RayTracingStaging),
                          GetConsumerBytesThisFrame(VulkanFrameArenaConsumer::DispatchStaging));
        }
        for (auto& bytes : m_ConsumerBytes)
            bytes.store(0, std::memory_order_relaxed);
        m_CurrentSlot = frameSlot % kFramesInFlight;
        auto& slot = m_Slots[m_CurrentSlot];
        slot.Cursor.store(0, std::memory_order_relaxed);
        // The fence covers the additional buffers too. Free them here so a
        // single large frame does not permanently resize every slot.
        for (const auto& extra : slot.Extra)
            TrackedVmaDestroyBuffer(VulkanDevice::Get()->GetAllocator(), extra.Buffer, extra.Allocation);
        slot.Extra.Reset();
        ++m_FrameGeneration;
        m_AllocationsThisFrame.store(0, std::memory_order_relaxed);
    }

    [[noreturn]] void VulkanFrameArena::AllocationFailed(u64 sizeBytes)
    {
        m_OverflowCount.fetch_add(1, std::memory_order_relaxed);
        OLO_CORE_ERROR("VulkanFrameArena: could not back {} bytes in slot {}. Aborting recording to avoid unbound root data.",
                       sizeBytes, m_CurrentSlot);
        throw std::runtime_error("VulkanFrameArena allocation failed");
    }

    VulkanFrameArenaAllocation VulkanFrameArena::AllocateExtra(u64 sizeBytes, u64 alignment, VulkanFrameArenaConsumer consumer)
    {
        // A whole upload needs one contiguous GPU address. Amortise small
        // claims after the fixed cursor fills, including worker refills, so
        // a long draw list never allocates one VkBuffer per draw. No worker
        // publishes an RHI object or touches the reclaim queue here.
        constexpr u64 pageBytes = 1024u * 1024u;
        if (sizeBytes > m_MaxBufferSize || alignment > m_MaxBufferSize)
            AllocationFailed(sizeBytes);

        const std::scoped_lock lock(m_ExtraMutex);
        auto& buffers = m_Slots[m_CurrentSlot].Extra;
        u64 offset = buffers.IsEmpty() ? 0u : Align(buffers.Last().Used, alignment);
        if (buffers.IsEmpty() || offset < buffers.Last().Used || offset > buffers.Last().Capacity ||
            sizeBytes > buffers.Last().Capacity - offset || !IsAligned(buffers.Last().BaseAddress, alignment))
        {
            const RendererMemoryOwnerScope memoryOwner("VulkanFrameArena", MemoryLifetime::PerFrame);
            auto& extra = buffers.Emplace_GetRef();
            extra.Capacity = std::max(pageBytes, sizeBytes);
            if (!extra.Create(*VulkanDevice::Get(), extra.Capacity, std::max<u64>(alignment, 256u)))
            {
                buffers.Pop();
                AllocationFailed(sizeBytes);
            }
            offset = 0;
        }
        buffers.Last().Used = offset + sizeBytes;
        m_AllocationsThisFrame.fetch_add(1, std::memory_order_relaxed);
        m_ConsumerBytes[static_cast<sizet>(consumer)].fetch_add(sizeBytes, std::memory_order_relaxed);
        return buffers.Last().Range(offset);
    }

    VulkanFrameArenaAllocation VulkanFrameArena::Allocate(u64 sizeBytes, u64 alignment, VulkanFrameArenaConsumer consumer)
    {
        // Runtime checks, not assert-only: alignment == 0 wraps the mask and
        // aligned becomes 0, silently overwriting root data already handed
        // out this frame. Overflow test by subtraction so a huge sizeBytes
        // cannot wrap aligned + sizeBytes past the capacity.
        OLO_CORE_ASSERT(alignment != 0 && IsPowerOfTwo(alignment), "VulkanFrameArena: alignment must be a power of two");
        if (alignment == 0 || !IsPowerOfTwo(alignment))
            AllocationFailed(sizeBytes);
        if (m_Slots[0].Buffer == VK_NULL_HANDLE)
        {
            // Lazy fallback for callers that never BeginFrame (tests). Never
            // legal on a worker: creation is render-thread-only (header), and
            // BeginFrame has already created the buffers before any region
            // can fork — a worker landing here means a draw ran before the
            // frame began.
            OLO_CORE_ASSERT(CurrentVulkanWorkerContext() == nullptr,
                            "VulkanFrameArena: lazy buffer creation from a worker context — BeginFrame must run first");
            if (CurrentVulkanWorkerContext() != nullptr || !EnsureBuffers())
                AllocationFailed(sizeBytes);
        }
        if (sizeBytes == 0)
        {
            return {};
        }

        Slot& slot = m_Slots[m_CurrentSlot];

        if (sizeBytes > kSlotCapacityBytes || !IsAligned(slot.BaseAddress, alignment))
            return AllocateExtra(sizeBytes, alignment, consumer);

        // The shared claim (#806): one compare-exchange over the slot's
        // cursor. Two threads that read the same cursor compute the same
        // [aligned, end) range, but only one CAS succeeds; the loser gets the
        // cursor the winner advanced to and retries past the winner's range,
        // so claimed ranges are disjoint by construction. Relaxed ordering
        // is enough: a claimed range is written only by the thread that
        // claimed it, and the GPU's read of it is ordered by the submit that
        // follows the region's join, not by this cursor.
        const auto claimShared = [&](const u64 bytes, const u64 align, u64& outOffset) -> bool
        {
            u64 cursor = slot.Cursor.load(std::memory_order_relaxed);
            for (;;)
            {
                const u64 aligned = Align(cursor, align);
                if (aligned > kSlotCapacityBytes || bytes > kSlotCapacityBytes - aligned)
                {
                    return false;
                }
                if (slot.Cursor.compare_exchange_weak(cursor, aligned + bytes, std::memory_order_relaxed))
                {
                    outOffset = aligned;
                    return true;
                }
                // A failed CAS reloaded `cursor` with the value another
                // thread advanced it to; recompute against that.
            }
        };

        // A RecordParallel item bumps inside its own block and refills it from
        // the shared cursor one block at a time, so the per-draw push touches
        // no shared cache line (the measured hot spot: every draw on every
        // worker claimed through one CAS).
        if (auto* worker = CurrentVulkanWorkerContext(); worker != nullptr && sizeBytes <= kWorkerBlockBytes / 2u)
        {
            auto& block = worker->Arena;
            // A block claimed in an earlier frame points into a slot that
            // BeginFrame has since rewound to 0, so reusing it would hand out
            // memory another allocation already owns. Anything from THIS frame
            // is still ours, whichever command buffer claimed it.
            if (worker->ArenaFrameGeneration != m_FrameGeneration)
            {
                block = {};
                worker->ArenaFrameGeneration = m_FrameGeneration;
            }
            u64 aligned = Align(block.Cursor, alignment);
            if (aligned > block.End || sizeBytes > block.End - aligned)
            {
                u64 blockOffset = 0;
                if (!claimShared(kWorkerBlockBytes, std::max<u64>(alignment, 256u), blockOffset))
                {
                    return AllocateExtra(sizeBytes, alignment, consumer);
                }
                block.Cursor = blockOffset;
                block.End = blockOffset + kWorkerBlockBytes;
                aligned = Align(block.Cursor, alignment);
            }
            block.Cursor = aligned + sizeBytes;
            ++worker->ArenaAllocations;
            m_ConsumerBytes[static_cast<sizet>(consumer)].fetch_add(sizeBytes, std::memory_order_relaxed);
            return slot.Range(aligned);
        }

        u64 aligned = 0;
        if (!claimShared(sizeBytes, alignment, aligned))
        {
            return AllocateExtra(sizeBytes, alignment, consumer);
        }
        m_AllocationsThisFrame.fetch_add(1, std::memory_order_relaxed);
        m_ConsumerBytes[static_cast<sizet>(consumer)].fetch_add(sizeBytes, std::memory_order_relaxed);
        return slot.Range(aligned);
    }

    void VulkanFrameArena::AddWorkerAllocations(const u64 count)
    {
        m_AllocationsThisFrame.fetch_add(count, std::memory_order_relaxed);
    }

    VulkanFrameArenaAllocation VulkanFrameArena::Push(const void* data, u64 sizeBytes, u64 alignment,
                                                      VulkanFrameArenaConsumer consumer)
    {
        VulkanFrameArenaAllocation allocation = Allocate(sizeBytes, alignment, consumer);
        if (allocation.IsValid() && data != nullptr)
        {
            std::memcpy(allocation.Cpu, data, sizeBytes);
            FlushWrite(allocation, sizeBytes);
        }
        return allocation;
    }

    void VulkanFrameArena::FlushWrite(const VulkanFrameArenaAllocation& allocation, u64 sizeBytes)
    {
        // No-op on coherent memory (the desktop ReBAR expectation). On a
        // non-coherent placement, host writes are invisible to the GPU until
        // flushed — Push() calls this itself; direct writers through
        // Allocate() own the call. Safe to call concurrently: every caller
        // flushes only the range it claimed, and the slot fields read here
        // are creation-time constants.
        if (allocation.FlushAllocation != VK_NULL_HANDLE &&
            vmaFlushAllocation(VulkanDevice::Get()->GetAllocator(), allocation.FlushAllocation,
                               allocation.Offset, sizeBytes) != VK_SUCCESS)
            AllocationFailed(sizeBytes);
    }

    VkDeviceAddress VulkanFrameArena::GetNullBlockAddress()
    {
        if (m_NullBlockAddress != 0)
        {
            return m_NullBlockAddress;
        }
        // Lazy fallback for callers that never BeginFrame (tests). BeginFrame
        // creates the block before any region can fork, so a worker reaching
        // this line means a draw ran before the frame began.
        OLO_CORE_ASSERT(CurrentVulkanWorkerContext() == nullptr,
                        "VulkanFrameArena: lazy null-block creation from a worker context — BeginFrame must run first");
        (void)EnsureNullBlock();
        return m_NullBlockAddress;
    }

    void VulkanFrameArena::ReleaseBuffers()
    {
        m_MemoryReporter.Reset();
        for (Slot& slot : m_Slots)
        {
            if (slot.Buffer != VK_NULL_HANDLE || slot.Allocation != VK_NULL_HANDLE)
            {
                VulkanDeferredReclaim::Get().Enqueue(slot.Buffer, slot.Allocation);
            }
            for (const auto& extra : slot.Extra)
                VulkanDeferredReclaim::Get().Enqueue(extra.Buffer, extra.Allocation);
            slot.Extra.Reset();
            static_cast<Backing&>(slot) = {};
            slot.Cursor.store(0, std::memory_order_relaxed);
        }
        if (m_NullBlockBuffer != VK_NULL_HANDLE || m_NullBlockAllocation != VK_NULL_HANDLE)
        {
            VulkanDeferredReclaim::Get().Enqueue(m_NullBlockBuffer, m_NullBlockAllocation);
            m_NullBlockBuffer = VK_NULL_HANDLE;
            m_NullBlockAllocation = VK_NULL_HANDLE;
            m_NullBlockAddress = 0;
        }
        m_CurrentSlot = 0;
        m_AllocationsThisFrame.store(0, std::memory_order_relaxed);
    }

    u64 VulkanFrameArena::GetCurrentSlotUsedBytes() const
    {
        return m_Slots[m_CurrentSlot].Cursor.load(std::memory_order_relaxed);
    }

    bool VulkanFrameArena::ResolveAddress(VkDeviceAddress address, VkBuffer& buffer, u64& offset) const
    {
        const auto resolve = [&](const Backing& backing, u64 bytes)
        {
            if (backing.Buffer == VK_NULL_HANDLE || address < backing.BaseAddress || address - backing.BaseAddress >= bytes)
                return false;
            buffer = backing.Buffer;
            offset = address - backing.BaseAddress;
            return true;
        };
        const std::scoped_lock lock(m_ExtraMutex);
        for (const Slot& slot : m_Slots)
        {
            if (resolve(slot, kSlotCapacityBytes))
                return true;
            for (const auto& extra : slot.Extra)
                if (resolve(extra, extra.Used))
                    return true;
        }
        return false;
    }
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
