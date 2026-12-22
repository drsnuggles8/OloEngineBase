#pragma once

// VulkanResourceHeap — the VK_EXT_descriptor_heap resource-heap buffer.
// Issue #691 (ADR 0011 §1.2's heap, realised on the backend it was
// designed for).
//
// The heap is a plain BDA-addressable buffer (VK_BUFFER_USAGE_DESCRIPTOR_
// HEAP_BIT_EXT), host-visible and persistently mapped: descriptors are
// produced by vkWriteResourceDescriptorsEXT straight into the mapped slot
// region, and vkCmdBindResourceHeapEXT makes the range shader-reachable. A
// slot is GetDescriptorStride() bytes (the device's image-descriptor size,
// alignment-rounded); the pipeline builder's HEAP_WITH_INDIRECT_INDEX
// mappings convert a root-struct u32 slot index into a byte offset with that
// same stride, so the two cannot drift.
//
// SCOPE (recorded deliberately): this is the BACKEND primitive, not yet the
// engine's RHI::DescriptorHeap backend. The engine-side heap singleton (slot
// lifetime, generations, poisoning, the offset-table seam) runs only where
// the GL renderer initialises it; under --rhi=vulkan the renderer is not up
// yet (amendment 49 — the frame loop owns that). A
// VulkanDescriptorHeapBackend : RHI::IDescriptorHeapBackend composes over
// this class when the render graph starts executing on Vulkan —
// the interface was audited for fit (AcquireDescriptor → write here,
// UploadSlots → memcpy into the slot region, BindHeap → CmdBind).
//
// Thread-safety: NONE, deliberately — render thread only.

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanDevice.h"

#include <filesystem>

namespace OloEngine
{
    class VulkanResourceHeap
    {
      public:
        [[nodiscard]] static VulkanResourceHeap& Get();

        // Lazily creates the heap buffer (requires a live VulkanDevice).
        // False when no device is up or creation failed.
        [[nodiscard]] bool EnsureCreated();

        // Bump-allocate the next free slot. Returns InvalidSlot when the heap
        // is full or absent. Free-listing of DYNAMIC slots lives in
        // VulkanDescriptorSlotCache; the engine RHI::DescriptorHeap manages
        // its own reserved range below.
        [[nodiscard]] u32 AllocateSlot();
        static constexpr u32 InvalidSlot = 0xFFFFFFFFu;
        // Total slots in the heap; the engine heap reserves a prefix and the slot
        // cache bump-allocates the rest (kept public so that split can be asserted).
        static constexpr u32 kSlotCapacity = 8192;

        // Reserve slots [0, count) for an EXTERNAL slot manager (the engine
        // RHI::DescriptorHeap, #691): bump allocation then starts at
        // `count`, so the two spaces cannot collide. Idempotent; false when
        // the heap is absent, count exceeds capacity, or dynamic allocation
        // already handed out a slot below `count` (install the engine heap
        // FIRST — a retroactive reservation would alias live slots).
        [[nodiscard]] bool ReserveSlotRange(u32 count);
        [[nodiscard]] u32 GetReservedSlots() const
        {
            return m_ReservedSlots;
        }
        // The heap's buffer exists (EnsureCreated succeeded and no Release since).
        [[nodiscard]] bool IsCreated() const
        {
            return m_Buffer != VK_NULL_HANDLE;
        }

        // Write a SAMPLED_IMAGE descriptor into `slot` from a view
        // DESCRIPTION (no VkImageView object — the extension writes
        // descriptors from VkImageViewCreateInfo directly). `layout` is the
        // layout the image will be in when sampled. The sampler half is
        // embedded per pipeline (VulkanPipelineBuilder). Returns false on
        // failure.
        [[nodiscard]] bool WriteSampledImage(u32 slot, const VkImageViewCreateInfo& viewInfo, VkImageLayout layout);
        // The STORAGE_IMAGE sibling (#691 — compute/imageStore
        // bindings). `layout` is GENERAL in every current use (the barrier
        // lowering puts storage accesses there).
        [[nodiscard]] bool WriteStorageImage(u32 slot, const VkImageViewCreateInfo& viewInfo, VkImageLayout layout);

        // Record the heap bind into a command buffer. Must run before any draw
        // whose pipeline carries heap mappings; re-recorded per command buffer
        // (binds are command-buffer state).
        // False when the heap could not be created (no device): nothing was bound.
        bool CmdBind(VkCommandBuffer cmd);
        // CmdBind only once the resource heap has been created (#1511). With
        // no resource heap there is no reserved range, so a copy or clear
        // recorded without one cannot read a stale internal descriptor; the
        // recording paths that bind eagerly use this so a process that never
        // draws does not allocate a heap on their account. Once the resource
        // heap exists this IS CmdBind: its companion sampler heap is created on
        // first bind if it is not yet, and a heap left behind by a dead device
        // is replaced, exactly as for a draw.
        bool CmdBindIfCreated(VkCommandBuffer cmd);

        // Byte stride between consecutive slots — also the mapping's
        // heapIndexStride, by construction.
        [[nodiscard]] VkDeviceSize GetDescriptorStride() const
        {
            return m_DescriptorStride;
        }
        // Byte offset of slot 0 within the heap range (past the driver's
        // reserved range) — the mapping's heapOffset base.
        [[nodiscard]] VkDeviceSize GetSlotRegionOffset() const
        {
            return m_SlotRegionOffset;
        }
        // The index a `layout(descriptor_heap)` array reads `slot` at: the array
        // starts at the heap's base, and its stride is the descriptor size.
        [[nodiscard]] u32 GetShaderIndex(u32 slot) const
        {
            return static_cast<u32>(m_SlotRegionOffset / m_DescriptorStride) + slot;
        }

        // Teardown (device idle): enqueue the buffer for reclaim, forget
        // state; lazily re-creatable.
        void Release();

        // Device-loss diagnostic (#1511): write the whole heap, as the CPU
        // sees it, to `path`. Its first GetReservedRangeSize() bytes are the
        // implementation's reserved range — the descriptors the driver writes
        // for its own copy / clear / blit / resolve shaders — and the rest is
        // the engine's slots, starting at GetSlotRegionOffset(). False when
        // there is no heap or the file could not be written.
        [[nodiscard]] bool WriteDiagnosticDump(const std::filesystem::path& path) const;
        [[nodiscard]] VkDeviceSize GetReservedRangeSize() const
        {
            return m_ReservedRangeSize;
        }

      private:
        VulkanResourceHeap() = default;

        [[nodiscard]] bool WriteImageDescriptor(u32 slot, const VkImageViewCreateInfo& viewInfo, VkImageLayout layout,
                                                VkDescriptorType type);

        // 6144 engine-heap slots (persistent 4096 + a 1024-slot transient
        // sub-ring per frame in flight, two here — see
        // VulkanDescriptorHeapBackend::Initialize) + headroom for the draw-path
        // slot cache. 8192 x 32 B stride ≈ 256 KiB — trivial.
        u32 m_ReservedSlots = 0; ///< [0, m_ReservedSlots) belongs to the engine heap.

        VkBuffer m_Buffer = VK_NULL_HANDLE;
        VmaAllocation m_Allocation = VK_NULL_HANDLE;
        void* m_Mapped = nullptr;
        VkDeviceAddress m_BaseAddress = 0;
        VkDeviceSize m_DescriptorStride = 0;
        VkDeviceSize m_SlotRegionOffset = 0;
        VkDeviceSize m_ReservedRangeSize = 0;
        VkDeviceSize m_TotalSize = 0;
        u32 m_NextSlot = 0;
        // The bring-up the cached buffer belongs to (VulkanDevice::GetGeneration),
        // 0 for none. Not the VkDevice: a new device can get the old one's
        // pointer, and the dead heap then passed for its own (#2102).
        u64 m_OwningGeneration = 0;
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
