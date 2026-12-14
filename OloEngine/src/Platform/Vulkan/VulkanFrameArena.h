#pragma once

// VulkanFrameArena — the per-frame GPU-visible bump allocator behind the
// root-data pointer model. Issue #691, ADR 0011 §4.
//
// WHAT THIS IS FOR. Every draw/dispatch packs its per-object data (transforms,
// material scalars, texture-heap indices, buffer device addresses) into one
// POD struct allocated HERE, and reaches the shader as a single 8-byte GPU
// pointer. The arena hands out ranges in persistently mapped buffers.
// The CPU writes root structs (and per-draw block payloads) straight
// into GPU-visible memory, no staging buffer, no copy command.
//
// WHAT THIS IS NOT. Not a TransientPool reuse (ADR 0011 §4 is explicit):
// TransientPool pools whole physical resources; this allocator suballocates
// scratch bytes. It is the Vulkan sibling of Commands/CommandAllocator (CPU
// packet memory) and Commands/FrameDataBuffer (CPU frame staging), one level
// down: the memory is GPU-visible and the reset is gated on the GPU having
// finished the frame slot.
//
// LIFETIME. kFramesInFlight (2) independent slots, matching
// VulkanContextData::kFramesInFlight and VulkanDeferredReclaim — §1.2's "do
// not invent a third lifetime class" rule. BeginFrame(slot) resets a slot's
// cursor and may only be called after the frame loop's vkWaitForFences proves
// the GPU is done with that slot (VulkanContext::SwapBuffers calls it right
// after the wait; the headless test fixture waits idle per submit). Data
// written into slot N stays valid until BeginFrame(N) comes around again —
// two full frames, the §4 contract.
//
// LARGE UPLOADS (#2040). A request that cannot fit goes to an additional
// mapped buffer owned by this frame slot. A transfer uses the allocation's
// Buffer and Offset together. Only the slot fence permits releasing it.
//
// THREAD-SAFETY (issue #806, ADR 0011 amendment (92) rule 8):
//   - BeginFrame and ReleaseBuffers run outside all recording regions.
//   - Ordinary claims use an atomic cursor or the worker's own block.
//     Only the slow path serializes adding backing memory. It creates no
//     RHI object or descriptor, and never modifies a published range.
//     FlushWrite uses the allocation's own immutable backing information.
//   - Reads of the slot index, the generation and the used-bytes stat are
//     valid only OUTSIDE BeginFrame: BeginFrame rewrites them with plain
//     stores. A region forks after BeginFrame and joins before the next one,
//     so the fork/join is what orders those stores against a worker's reads.

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

// VulkanDevice.h provides <volk.h> and <vk_mem_alloc.h> in the one legal
// order (volk first — see the comment there and ADR 0011 amendment 41a).
#include "Platform/Vulkan/VulkanDevice.h"
#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"

#include "OloEngine/Containers/Array.h"

#include <array>
#include <atomic>
#include <mutex>

namespace OloEngine
{
    enum class VulkanFrameArenaConsumer : u8
    {
        RootData,
        UniformSnapshot,
        VertexSnapshot,
        StorageSnapshot,
        RayTracingStaging,
        // Per-dispatch compute input, RenderCommand::BindTransientStorage (#1543).
        DispatchStaging,
        Count,
    };

    struct VulkanFrameArenaAllocation
    {
        void* Cpu = nullptr;
        VkDeviceAddress Gpu = 0;
        u64 Offset = 0;
        VkBuffer Buffer = VK_NULL_HANDLE;
        VmaAllocation FlushAllocation = VK_NULL_HANDLE; // Null on coherent memory.

        [[nodiscard]] bool IsValid() const
        {
            return Cpu != nullptr;
        }
    };

    class VulkanFrameArena
    {
      public:
        // Process-wide instance, deliberately leaked (see
        // VulkanImageInfoRegistry::Get for the rationale). BeginFrame creates
        // the buffers; a caller that never begins a frame gets them lazily on
        // its first Allocate (a live VulkanDevice is required then, not at
        // static init). The atomic members make the class non-copyable, which
        // a leaked singleton never needed to be.
        [[nodiscard]] static VulkanFrameArena& Get();

        // Reset the cursor and retire this slot's additional buffers. Render
        // thread only, after the frame fence (or device idle in tests).
        void BeginFrame(u32 frameSlot);

        // Bump-allocate from the current slot. Offset alignment must be a power of
        // two; 16 is std430-safe for any root struct the model produces.
        // A nonempty request returns a usable range or throws. Thread-safe.
        [[nodiscard]] VulkanFrameArenaAllocation Allocate(u64 sizeBytes, u64 alignment = 16,
                                                          VulkanFrameArenaConsumer consumer = VulkanFrameArenaConsumer::RootData);

        // Convenience: allocate + memcpy + return (and flush when the
        // placement is non-coherent). The common "one root struct per draw"
        // shape.
        [[nodiscard]] VulkanFrameArenaAllocation Push(const void* data, u64 sizeBytes, u64 alignment = 16,
                                                      VulkanFrameArenaConsumer consumer = VulkanFrameArenaConsumer::RootData);

        // Fold a worker context's per-block allocation count into the frame
        // tally (the join calls this once per item; the worker path itself
        // touches no shared counter).
        void AddWorkerAllocations(u64 count);

        // Worker contexts claim this much from the shared cursor at a time
        // and bump inside it (VulkanRecordingContext::ArenaBlock). Requests
        // larger than half of it go to the shared cursor directly.
        //
        // SIZED AGAINST THE NUMBER OF BLOCKS A FRAME CLAIMS, not against one
        // item's appetite. The block is per recording ITEM, and a deferred
        // frame records on the order of 255 of them, so the slot pays this
        // much per item whether the item pushes 80 bytes or fills the block.
        // At the original 64 KiB that is 16.7 MiB of a 16.78 MiB slot — the
        // whole budget, spent almost entirely on untouched block tails, after
        // which every root-data push is dropped and the frame renders with
        // unbound material and skybox buffers (issue #1185). Measured on the
        // #1185 repro: 255 claims/frame, 16 719 616 B of cursor, 20 000+
        // dropped allocations.
        //
        // 8 KiB keeps the property the block exists for — one shared CAS per
        // item instead of one per draw, since a typical item's pushes are a
        // few hundred bytes — while bounding a 255-item frame at ~2 MiB.
        static constexpr u64 kWorkerBlockBytes = 8ull * 1024;

        // Make host writes visible to the GPU on a non-coherent placement
        // (no-op on coherent memory). Push() calls it itself; a caller that
        // writes through Allocate()'s Cpu pointer directly owes this call
        // before the range is read on-device.
        void FlushWrite(const VulkanFrameArenaAllocation& allocation, u64 sizeBytes);

        // Enqueue every slot buffer for deferred reclaim and forget them —
        // shutdown / device-teardown path (test TearDown, context shutdown).
        // The arena becomes lazily re-creatable afterwards. Render thread
        // only.
        void ReleaseBuffers();

        // --- Stats (diagnostic/test affordances) -----------------------------
        [[nodiscard]] u64 GetCurrentSlotUsedBytes() const;
        [[nodiscard]] u64 GetSlotCapacityBytes() const
        {
            return kSlotCapacityBytes;
        }
        [[nodiscard]] u64 GetAllocationCountThisFrame() const
        {
            return m_AllocationsThisFrame.load(std::memory_order_relaxed);
        }
        [[nodiscard]] u64 GetOverflowCount() const
        {
            return m_OverflowCount.load(std::memory_order_relaxed);
        }
        [[nodiscard]] u64 GetConsumerBytesThisFrame(VulkanFrameArenaConsumer consumer) const
        {
            return m_ConsumerBytes[static_cast<sizet>(consumer)].load(std::memory_order_relaxed);
        }
        [[nodiscard]] u32 GetCurrentSlot() const
        {
            return m_CurrentSlot;
        }
        // Monotonic BeginFrame counter (never wraps back like the slot index
        // does). Per-object lazy-push caches (VulkanUniformBuffer's
        // "already pushed this frame" check) key on this: the slot index
        // alone would alias frame N with frame N+2 and hand out an address
        // into a REWOUND slot. 0 = no frame has begun yet.
        [[nodiscard]] u64 GetFrameGeneration() const
        {
            return m_FrameGeneration;
        }
        // Fixed buffer for diagnostics. Transfer commands use the actual
        // allocation's Buffer, which can differ even within one frame.
        [[nodiscard]] VkBuffer GetSlotBuffer(u32 frameSlot) const
        {
            return m_Slots[frameSlot % kFramesInFlight].Buffer;
        }
        // The buffer and byte offset an arena address lies in, for a
        // test that copies a bound range out (diagnostic affordance). False
        // for an address outside every slot.
        [[nodiscard]] bool ResolveAddress(VkDeviceAddress address, VkBuffer& buffer, u64& offset) const;

        // Device address of a persistent ZERO-FILLED block (kNullBlockBytes).
        // Root-data assembly substitutes this for an unfed buffer binding so
        // the shader reads deterministic zeros instead of dereferencing GPU
        // address 0 — the null deref is a page fault that escalates to
        // VK_ERROR_DEVICE_LOST (#691, the IBL-bake incident). Returns
        // 0 when no device is up (the caller's draw is already doomed then).
        // In-bounds contract only: an SSBO runtime array indexed past
        // kNullBlockBytes still faults — shaders guard their counts.
        // The block is created by BeginFrame; the lazy creation left here is
        // for callers that never begin a frame and is render-thread-only
        // (see the thread-safety block).
        [[nodiscard]] VkDeviceAddress GetNullBlockAddress();

        // Matches VulkanContextData::kFramesInFlight / VulkanDeferredReclaim.
        static constexpr u32 kFramesInFlight = 2;
        // Fixed cost for ordinary draws. Larger frames pay only while live.
        static constexpr u64 kSlotCapacityBytes = 16ull * 1024 * 1024;
        // Null-block size: covers any UBO block (the 16 KiB
        // maxUniformBufferRange floor, ×4 for headroom) so an unfed uniform
        // block always reads in-bounds zeros.
        static constexpr u64 kNullBlockBytes = 64ull * 1024;

      private:
        VulkanFrameArena() = default;

        // Creates all slot buffers; requires a live VulkanDevice. Returns
        // false (warn-once) when none is up. No-op once created.
        [[nodiscard]] bool EnsureBuffers();
        // Creates the zero-filled null block (see GetNullBlockAddress);
        // requires a live VulkanDevice. False when none is up or creation
        // failed (logged). No-op once created.
        [[nodiscard]] bool EnsureNullBlock();

        struct Backing
        {
            VkBuffer Buffer = VK_NULL_HANDLE;
            VmaAllocation Allocation = VK_NULL_HANDLE;
            void* Mapped = nullptr;
            VkDeviceAddress BaseAddress = 0;
            bool NeedsFlush = false;

            [[nodiscard]] bool Create(VulkanDevice& device, u64 size, u64 alignment);
            [[nodiscard]] VulkanFrameArenaAllocation Range(u64 offset) const;
        };

        struct ExtraBuffer : Backing
        {
            u64 Capacity = 0;
            u64 Used = 0;
        };

        struct Slot : Backing
        {
            std::atomic<u64> Cursor{ 0 };
            TArray<ExtraBuffer> Extra;
        };

        [[nodiscard]] VulkanFrameArenaAllocation AllocateExtra(u64 sizeBytes, u64 alignment,
                                                               VulkanFrameArenaConsumer consumer);
        [[noreturn]] void AllocationFailed(u64 sizeBytes);
        std::array<Slot, kFramesInFlight> m_Slots{};
        mutable std::mutex m_ExtraMutex;
        // The zero-filled fallback block (see GetNullBlockAddress). Created by
        // BeginFrame (lazily on first ask otherwise), released with the slots.
        VkBuffer m_NullBlockBuffer = VK_NULL_HANDLE;
        VmaAllocation m_NullBlockAllocation = VK_NULL_HANDLE;
        VkDeviceAddress m_NullBlockAddress = 0;
        u64 m_MaxBufferSize = 0;
        u32 m_CurrentSlot = 0;
        u64 m_FrameGeneration = 0;
        // The largest per-frame high-water mark reported so far. The pressure
        // line is written when a frame sets a new peak, not every frame.
        u64 m_ReportedPeakBytes = 0;
        std::atomic<u64> m_AllocationsThisFrame{ 0 };
        std::atomic<u64> m_OverflowCount{ 0 };
        std::array<std::atomic<u64>, static_cast<sizet>(VulkanFrameArenaConsumer::Count)> m_ConsumerBytes{};
        // Capacity versus demand in the memory report (#1342), registered while the slot
        // buffers exist.
        RendererMemoryReporterHandle m_MemoryReporter;
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
