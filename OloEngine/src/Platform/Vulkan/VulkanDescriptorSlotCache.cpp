#include "OloEnginePCH.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanDescriptorSlotCache.h"

#include "Platform/Vulkan/VulkanDescriptorHeapBackend.h"
#include "Platform/Vulkan/VulkanImageInfoRegistry.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"

#include <shared_mutex>

#include <mutex>

namespace OloEngine
{
    VulkanDescriptorSlotCache& VulkanDescriptorSlotCache::Get()
    {
        static auto* s_Instance = new VulkanDescriptorSlotCache(); // deliberately leaked
        return *s_Instance;
    }

    u64 VulkanDescriptorSlotCache::HashKey(VkImage image, const VkImageViewCreateInfo& viewInfo, VkDescriptorType type,
                                           VkImageLayout layout)
    {
        // FNV-1a over the fields that make two views distinct descriptors.
        // A missed field folds two DIFFERENT views into one slot, which renders
        // wrong, so the field list is the contract. The swizzle is in it since
        // BC4 textures sample through an (R, R, R, 1) view (#1453).
        constexpr u64 kOffset = 1469598103934665603ull;
        constexpr u64 kPrime = 1099511628211ull;
        u64 hash = kOffset;
        const auto mix = [&hash](u64 value)
        {
            hash ^= value;
            hash *= kPrime;
        };
        mix(reinterpret_cast<std::uintptr_t>(image));
        mix(static_cast<u64>(viewInfo.viewType));
        mix(static_cast<u64>(viewInfo.format));
        mix(static_cast<u64>(viewInfo.components.r));
        mix(static_cast<u64>(viewInfo.components.g));
        mix(static_cast<u64>(viewInfo.components.b));
        mix(static_cast<u64>(viewInfo.components.a));
        mix(static_cast<u64>(viewInfo.subresourceRange.aspectMask));
        mix(static_cast<u64>(viewInfo.subresourceRange.baseMipLevel));
        mix(static_cast<u64>(viewInfo.subresourceRange.levelCount));
        mix(static_cast<u64>(viewInfo.subresourceRange.baseArrayLayer));
        mix(static_cast<u64>(viewInfo.subresourceRange.layerCount));
        mix(static_cast<u64>(type));
        mix(static_cast<u64>(layout));
        return hash;
    }

    u32 VulkanDescriptorSlotCache::AcquireSlot(VkImage image, const VkImageViewCreateInfo& viewInfo,
                                               VkDescriptorType type, VkImageLayout layout)
    {
        auto& heap = VulkanResourceHeap::Get();
        if (image == VK_NULL_HANDLE)
        {
            return VulkanResourceHeap::InvalidSlot;
        }

        // Hash outside any lock; the hit path (every BindTexture on every
        // item, #806) only shares the lock. A miss takes it exclusively and
        // re-checks, so the free-list pop / heap bump / descriptor write stay
        // one step and two threads missing on one key cannot both allocate.
        const u64 key = HashKey(image, viewInfo, type, layout);
        {
            std::shared_lock readLock(m_Mutex);
            if (const auto it = m_SlotByKey.find(key); it != m_SlotByKey.end())
            {
                return it->second.Slot;
            }
        }
        std::lock_guard<std::shared_mutex> lock(m_Mutex);
        if (const auto it = m_SlotByKey.find(key); it != m_SlotByKey.end())
        {
            return it->second.Slot;
        }

        u32 slot = VulkanResourceHeap::InvalidSlot;
        if (!m_FreeSlots.empty())
        {
            slot = m_FreeSlots.back();
            m_FreeSlots.pop_back();
        }
        else
        {
            slot = heap.AllocateSlot();
        }
        if (slot == VulkanResourceHeap::InvalidSlot)
        {
            return VulkanResourceHeap::InvalidSlot;
        }

        const bool written = (type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
                                 ? heap.WriteStorageImage(slot, viewInfo, layout)
                                 : heap.WriteSampledImage(slot, viewInfo, layout);
        if (!written)
        {
            m_FreeSlots.push_back(slot);
            return VulkanResourceHeap::InvalidSlot;
        }

        m_SlotByKey[key] = SlotEntry{ .Slot = slot, .Type = type };
        m_ImagesBySlot[slot] = ImageBinding{ image, viewInfo.subresourceRange, layout, type };
        m_KeysByImage[image].push_back(key);
        return slot;
    }

    std::optional<VulkanDescriptorSlotCache::ImageBinding> VulkanDescriptorSlotCache::LookupImage(u32 slot) const
    {
        const std::shared_lock lock(m_Mutex);
        const auto entry = m_ImagesBySlot.find(slot);
        if (entry == m_ImagesBySlot.end())
            return std::nullopt;
        return entry->second;
    }

    sizet VulkanDescriptorSlotCache::CountSlotsOfUnregisteredImages() const
    {
        // Copied out first: the registry has its own lock, and nothing else
        // takes it under this one.
        std::vector<VkImage> images;
        {
            const std::shared_lock lock(m_Mutex);
            images.reserve(m_ImagesBySlot.size());
            for (const auto& [slot, binding] : m_ImagesBySlot)
            {
                images.push_back(binding.Image);
            }
        }
        sizet unregistered = 0;
        for (const VkImage image : images)
        {
            unregistered += VulkanImageInfoRegistry::Get().Lookup(image) == nullptr ? 1u : 0u;
        }
        return unregistered;
    }

    void VulkanDescriptorSlotCache::ReleaseSlotsForImage(VkImage image)
    {
        std::lock_guard<std::shared_mutex> lock(m_Mutex);

        const auto it = m_KeysByImage.find(image);
        if (it == m_KeysByImage.end())
        {
            return;
        }
        // Bumped BEFORE the slots move, and only when something actually moves —
        // the early return above leaves it alone, so an image that was never
        // cached does not invalidate anyone's memoised offset. Every freed slot
        // below re-enters m_FreeSlots and will be handed to a different image, so
        // any offset a caller stored for this image is now a lie (see the header).
        m_Generation.fetch_add(1, std::memory_order_release);
        for (const u64 key : it->second)
        {
            if (const auto slotIt = m_SlotByKey.find(key); slotIt != m_SlotByKey.end())
            {
                // Poison-on-free (§1.2's discipline, realised with the
                // backend's 1x1 black null image): a stale root-data index
                // into this slot now reads deterministic black instead of the
                // dead image's descriptor — never a driver hang.
                // Runs under m_Mutex; WriteNullAt takes no lock of its own
                // (the lock-order note in the header).
                (void)VulkanDescriptorHeapBackend::Get().WriteNullAt(slotIt->second.Slot, slotIt->second.Type);
                m_FreeSlots.push_back(slotIt->second.Slot);
                m_ImagesBySlot.erase(slotIt->second.Slot);
                m_SlotByKey.erase(slotIt);
            }
        }
        m_KeysByImage.erase(it);
    }

    void VulkanDescriptorSlotCache::Reset()
    {
        std::lock_guard<std::shared_mutex> lock(m_Mutex);
        // Unconditional here, unlike ReleaseSlotsForImage: a reset is a heap
        // teardown, so every offset anyone holds is stale whether or not this
        // cache happened to be populated.
        m_Generation.fetch_add(1, std::memory_order_release);
        m_SlotByKey.clear();
        m_KeysByImage.clear();
        m_ImagesBySlot.clear();
        m_FreeSlots.clear();
    }
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
