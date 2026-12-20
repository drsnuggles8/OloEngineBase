#include "OloEnginePCH.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanBufferHeap.h"
#include "Platform/Vulkan/VulkanDeferredReclaim.h"
#include "Platform/Vulkan/VulkanQueueSelection.h"
#include "Platform/Vulkan/VulkanTrackedAllocation.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"

#include <algorithm>
#include <bit>
#include <memory>
#include <stdexcept>
#include <string>

namespace OloEngine
{
    VulkanBufferRanges::VulkanBufferRanges(VkDeviceSize capacity)
        : m_Capacity(capacity)
    {
        VmaVirtualBlockCreateInfo info{};
        info.size = capacity;
        if (vmaCreateVirtualBlock(&info, &m_Block) != VK_SUCCESS)
            throw std::bad_alloc();
    }

    VulkanBufferRanges::~VulkanBufferRanges()
    {
        vmaDestroyVirtualBlock(m_Block);
    }

    VkDeviceSize VulkanBufferRanges::Alignment(const VkPhysicalDeviceLimits& limits, VkBufferUsageFlags usage)
    {
        // Vulkan specifies powers of two. Isolate noncoherent atoms even on
        // devices where VMA can choose either staged or direct placement.
        VkDeviceSize alignment = std::max<VkDeviceSize>(16, limits.nonCoherentAtomSize);
        if ((usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) != 0)
            alignment = std::max(alignment, limits.minStorageBufferOffsetAlignment);
        return alignment;
    }

    bool VulkanBufferRanges::CanPool(VkDeviceSize size, VkDeviceSize alignment)
    {
        if (size == 0 || size > PageBytes / 2 || !std::has_single_bit(alignment) || alignment > PageBytes / 2)
            return false;

        // Streaming charges physical bytes per resource. A shared page would charge
        // its first tenant for every slice and hide pending frees from the budget.
        // Enabling streaming mid-scene also retires eager GroomRenderPass buffers.
        const auto owner = RendererMemoryOwnerScope::Current().Owner;
        return owner != "Foliage streaming detail" && owner != "Groom streaming detail" &&
               owner != "Groom streaming floor" && owner != "GroomRenderPass";
    }

    VulkanBufferRanges::Range VulkanBufferRanges::Allocate(VkDeviceSize size, VkDeviceSize alignment)
    {
        if (!size || !std::has_single_bit(alignment))
            return {};
        // Check the final occupied byte before adding one, even for UINT64_MAX.
        const VkDeviceSize lastByte = (size - 1) | (alignment - 1);
        if (lastByte >= m_Capacity)
            return {};
        VmaVirtualAllocationCreateInfo info{};
        info.size = lastByte + 1;
        info.alignment = alignment;
        Range range;
        if (vmaVirtualAllocate(m_Block, &info, &range.Token, &range.Offset) != VK_SUCCESS)
            return {};
        return range;
    }

    void VulkanBufferRanges::Free(VmaVirtualAllocation token)
    {
        vmaVirtualFree(m_Block, token);
    }

    bool VulkanBufferRanges::Empty() const
    {
        return vmaIsVirtualBlockEmpty(m_Block) == VK_TRUE;
    }

    namespace
    {
        VulkanBufferHeapStats s_BufferHeapStats;
#ifndef OLO_DIST
        u32 s_FailedBackingsRemaining = 0;
#endif

        // Only the render thread creates and retires buffers. Recording
        // workers consume the immutable slice, never this list.
        TArray<VulkanBufferPage*>& BufferPages()
        {
            static auto* pages = new TArray<VulkanBufferPage*>();
            return *pages;
        }

        struct BufferBacking
        {
            VkBuffer Buffer = VK_NULL_HANDLE;
            VmaAllocation Allocation = VK_NULL_HANDLE;
            VkDeviceAddress Base = 0;
            void* Mapped = nullptr;
            VkMemoryPropertyFlags Properties = 0;
        };

        VkResult CreateBacking(VulkanDevice& device, VkDeviceSize bytes, VkBufferUsageFlags usage,
                               bool hostWrite, const char* name, BufferBacking& out)
        {
#ifndef OLO_DIST
            if (s_FailedBackingsRemaining)
            {
                --s_FailedBackingsRemaining;
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
#endif
            VkBufferCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            info.size = bytes;
            info.usage = usage;
            const VulkanQueueSelection::CrossQueueBufferSharing sharing;
            sharing.ApplyTo(info);

            VmaAllocationCreateInfo policy{};
            policy.usage = VMA_MEMORY_USAGE_AUTO;
            if (hostWrite)
            {
                policy.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                               VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                               VMA_ALLOCATION_CREATE_MAPPED_BIT;
                if ((usage & (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) != 0)
                    policy.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            }

            const auto allocator = device.GetAllocator();
            VmaAllocationInfo allocationInfo{};
            const VkResult result = TrackedVmaCreateBuffer(allocator, &info, &policy, &out.Buffer,
                                                           &out.Allocation, &allocationInfo);
            if (result != VK_SUCCESS)
                return result;

            VkBufferDeviceAddressInfo address{};
            address.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
            address.buffer = out.Buffer;
            out.Base = vkGetBufferDeviceAddress(device.GetDevice(), &address);
            ++s_BufferHeapStats.AddressQueries;
            if (!out.Base)
            {
                TrackedVmaDestroyBuffer(allocator, out.Buffer, out.Allocation);
                throw std::runtime_error("Vulkan buffer has no device address");
            }
            out.Mapped = allocationInfo.pMappedData;
            vmaGetAllocationMemoryProperties(allocator, out.Allocation, &out.Properties);
            TrackedVmaSetAllocationName(allocator, out.Allocation, name);
            return VK_SUCCESS;
        }

        auto BufferType(VkBufferUsageFlags usage)
        {
            using Type = RendererMemoryTracker::ResourceType;
            if ((usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) != 0)
                return Type::VertexBuffer;
            if ((usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT) != 0)
                return Type::IndexBuffer;
            return Type::StorageBuffer;
        }
    } // namespace

    struct VulkanBufferPage
    {
        VulkanBufferRanges Ranges{ VulkanBufferRanges::PageBytes };
        BufferBacking Backing;
        VmaAllocator Allocator = VK_NULL_HANDLE;
        VkBufferUsageFlags Usage = 0;
        bool HostWrite = false;
    };

    VulkanBufferHeapStats GetVulkanBufferHeapStats()
    {
        return s_BufferHeapStats;
    }

#ifndef OLO_DIST
    void FailBufferBackingsForTesting(u32 count)
    {
        s_FailedBackingsRemaining = count;
    }
#endif

    void ReclaimBufferRange(VulkanBufferPage* page, VmaVirtualAllocation token)
    {
        page->Ranges.Free(token);
        if (page->Ranges.Empty())
        {
            BufferPages().RemoveSingleSwap(page, EAllowShrinking::No);
            TrackedVmaDestroyBuffer(page->Allocator, page->Backing.Buffer, page->Backing.Allocation);
            delete page;
        }
    }

    void VulkanBufferSlice::Create(VkDeviceSize size, VkBufferUsageFlags usage, bool hostWrite, const char* name)
    {
        auto* device = VulkanDevice::Get();
        if (!device)
            throw std::runtime_error("Vulkan buffer slice requires a live device");

        const auto allocator = device->GetAllocator();
        const VkPhysicalDeviceProperties* properties = nullptr;
        vmaGetPhysicalDeviceProperties(allocator, &properties);
        const auto alignment = VulkanBufferRanges::Alignment(properties->limits, usage);
        ++s_BufferHeapStats.Requests;
        BufferBacking backing;
        VulkanBufferPage* selected = nullptr;
        VulkanBufferRanges::Range range;
        if (VulkanBufferRanges::CanPool(size, alignment) && !Levers::VulkanDedicatedBuffers())
        {
            auto& pages = BufferPages();
            for (auto* page : pages)
            {
                if (page->Allocator != allocator || page->Usage != usage || page->HostWrite != hostWrite)
                    continue;
                range = page->Ranges.Allocate(size, alignment);
                if (range.Token)
                {
                    selected = page;
                    break;
                }
            }

            if (!selected)
            {
                auto page = std::make_unique<VulkanBufferPage>();
                page->Allocator = allocator;
                page->Usage = usage;
                page->HostWrite = hostWrite;
                pages.Reserve(pages.Num() + 1);
                const RendererMemoryOwnerScope scope("Vulkan buffer heaps", MemoryLifetime::Pooled);
                const char* label = hostWrite ? "Vulkan buffer heap (CPU uploads)" : "Vulkan buffer heap (GPU)";
                const VkResult result = CreateBacking(*device, VulkanBufferRanges::PageBytes, usage, hostWrite,
                                                      label, page->Backing);
                if (result == VK_SUCCESS)
                {
                    ++s_BufferHeapStats.Pages;
                    range = page->Ranges.Allocate(size, alignment);
                    if (range.Token)
                    {
                        selected = page.release();
                        pages.Add(selected);
                    }
                    else
                        TrackedVmaDestroyBuffer(allocator, page->Backing.Buffer, page->Backing.Allocation);
                }
                else if (result != VK_ERROR_OUT_OF_DEVICE_MEMORY && result != VK_ERROR_OUT_OF_HOST_MEMORY)
                    throw std::runtime_error("Vulkan buffer heap creation failed: " + std::to_string(result));
            }
            if (selected)
                backing = selected->Backing;
        }

        if (!selected)
        {
            const VkResult result = CreateBacking(*device, std::max<VkDeviceSize>(size, 1), usage, hostWrite, name, backing);
            if (result != VK_SUCCESS)
                throw std::runtime_error(std::string(name) + " failed: " + std::to_string(result));
            ++s_BufferHeapStats.Dedicated;
        }

        // A failed resize must leave the registered handle, its size and its
        // old GPU bytes usable. Only retire after acquiring a replacement.
        Reset();
        m_Page = selected;
        m_Token = range.Token;
        View.Offset = range.Offset;
        View.Buffer = backing.Buffer;
        View.Size = std::max<VkDeviceSize>(size, 1);
        Allocation = backing.Allocation;
        View.Address = backing.Base + View.Offset;
        Mapped = backing.Mapped ? static_cast<u8*>(backing.Mapped) + View.Offset : nullptr;
        NeedsFlush = Mapped && !(backing.Properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        Cached = (backing.Properties & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
        if (m_Page)
            RendererMemoryTracker::GetInstance().TrackAlias(this, Allocation, static_cast<sizet>(size),
                                                            BufferType(usage), name, __FILE__, __LINE__);
        if (Levers::VulkanTraceBuffers())
            OLO_CORE_TRACE("[RHI/Vulkan] {} address {:#x} offset {} size {} requests {} pages {} dedicated {} queries {}",
                           name, View.Address, View.Offset, size, s_BufferHeapStats.Requests, s_BufferHeapStats.Pages,
                           s_BufferHeapStats.Dedicated, s_BufferHeapStats.AddressQueries);
    }

    void VulkanBufferSlice::BindHandle(u64 key) const
    {
        if (!m_Page)
            RendererMemory::BindBackingResourceHandle(Allocation, key);
    }

    VulkanBufferSlice::~VulkanBufferSlice()
    {
        Reset();
    }

    void VulkanBufferSlice::Reset() noexcept
    {
        if (!View.Buffer)
            return;
        if (m_Page)
        {
            VulkanDeferredReclaim::Get().Enqueue(m_Page, m_Token);
            OLO_TRACK_DEALLOC(this);
        }
        else
            VulkanDeferredReclaim::Get().Enqueue(View.Buffer, Allocation);

        View = {};
        Allocation = VK_NULL_HANDLE;
        Mapped = nullptr;
        NeedsFlush = false;
        Cached = false;
        m_Page = nullptr;
        m_Token = VK_NULL_HANDLE;
    }
} // namespace OloEngine

#endif
