#pragma once

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanDevice.h"

namespace OloEngine
{
    // VMA's virtual TLSF works entirely on byte offsets. No Vulkan instance or
    // device is needed to exercise fragmentation, alignment and exhaustion.
    class VulkanBufferRanges
    {
      public:
        static constexpr VkDeviceSize PageBytes = 4ull * 1024 * 1024;

        explicit VulkanBufferRanges(VkDeviceSize capacity);
        ~VulkanBufferRanges();
        VulkanBufferRanges(const VulkanBufferRanges&) = delete;
        VulkanBufferRanges& operator=(const VulkanBufferRanges&) = delete;

        struct Range
        {
            VmaVirtualAllocation Token = VK_NULL_HANDLE;
            VkDeviceSize Offset = 0;
        };

        [[nodiscard]] static VkDeviceSize Alignment(const VkPhysicalDeviceLimits& limits, VkBufferUsageFlags usage);
        [[nodiscard]] static bool CanPool(VkDeviceSize size, VkDeviceSize alignment);
        [[nodiscard]] Range Allocate(VkDeviceSize size, VkDeviceSize alignment);
        void Free(VmaVirtualAllocation token);
        [[nodiscard]] bool Empty() const;

      private:
        VmaVirtualBlock m_Block = VK_NULL_HANDLE;
        VkDeviceSize m_Capacity;
    };

    struct VulkanBufferPage;
    void ReclaimBufferRange(VulkanBufferPage* page, VmaVirtualAllocation token);

    // A native handle alone names an entire heap. All facade operations must
    // resolve their logical bounds too, including when Offset happens to be 0.
    struct VulkanBufferView
    {
        VkBuffer Buffer = VK_NULL_HANDLE;
        VkDeviceSize Offset = 0;
        VkDeviceSize Size = 0;
        VkDeviceAddress Address = 0;

        [[nodiscard]] bool Contains(VkDeviceSize offset, VkDeviceSize length) const
        {
            return Buffer && offset <= Size && length <= Size - offset;
        }

        // VK_WHOLE_SIZE fills complete words to the end of the logical range.
        [[nodiscard]] VkDeviceSize FillSize(VkDeviceSize offset, VkDeviceSize length) const
        {
            if (offset >= Size || (offset & 3u) != 0)
                return 0;
            if (length == VK_WHOLE_SIZE)
                return (Size - offset) & ~VkDeviceSize{ 3 };
            return Contains(offset, length) && (length & 3u) == 0 ? length : 0;
        }
    };

    // Noncopyable lease. A standalone backing uses the same path with offset
    // zero and no virtual allocation. Mapped and Address already include Offset.
    class VulkanBufferSlice
    {
      public:
        VulkanBufferSlice() = default;
        ~VulkanBufferSlice();
        VulkanBufferSlice(const VulkanBufferSlice&) = delete;
        VulkanBufferSlice& operator=(const VulkanBufferSlice&) = delete;

        void Create(VkDeviceSize size, VkBufferUsageFlags usage, bool hostWrite, const char* name);
        void Reset() noexcept;
        void BindHandle(u64 key) const;

        VulkanBufferView View;
        VmaAllocation Allocation = VK_NULL_HANDLE;
        void* Mapped = nullptr;
        bool NeedsFlush = false;
        bool Cached = false;

      private:
        VulkanBufferPage* m_Page = nullptr;
        VmaVirtualAllocation m_Token = VK_NULL_HANDLE;
    };

    struct VulkanBufferHeapStats
    {
        u64 Requests = 0;
        u64 Pages = 0;
        u64 Dedicated = 0;
        u64 AddressQueries = 0;
    };

    // Cumulative on the render thread. Take deltas around the workload.
    [[nodiscard]] VulkanBufferHeapStats GetVulkanBufferHeapStats();

#ifndef OLO_DIST
    // Fail the next physical buffer creations, including any exact-size retry.
    void FailBufferBackingsForTesting(u32 count);
#endif
} // namespace OloEngine

#endif
