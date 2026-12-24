#pragma once

#include "OloEngine/Core/Base.h"

#if OLO_WITH_VULKAN

#include "Platform/Vulkan/VulkanDevice.h"

namespace OloEngine
{
    // Where the slots of a VK_EXT_descriptor_heap heap lie, and the index a
    // shader reads each one at. Both heaps use it, and it needs no device, so
    // any vendor's sizes can be checked.
    struct VulkanDescriptorHeapLayout
    {
        // Bytes per slot. The spec gives `OpConstantSizeOfEXT`, the stride of a
        // `layout(descriptor_heap)` array, as this same value: the descriptor
        // size aligned to the descriptor alignment.
        VkDeviceSize DescriptorStride = 0;
        // Bytes from the heap's start to slot 0, past the driver's reserved range.
        VkDeviceSize SlotRegionOffset = 0;

        [[nodiscard]] static constexpr VulkanDescriptorHeapLayout Compute(VkDeviceSize descriptorSize,
                                                                          VkDeviceSize descriptorAlignment,
                                                                          VkDeviceSize reservedRangeSize)
        {
            const VkDeviceSize alignment = descriptorAlignment > 0 ? descriptorAlignment : 1;
            const VkDeviceSize stride = RoundUp(descriptorSize, alignment);
            // A multiple of the stride, not only of the alignment: a shader indexes
            // the heap in whole descriptors from its start (GetShaderIndex).
            return { stride, RoundUp(reservedRangeSize, stride) };
        }

        // The index a `layout(descriptor_heap)` array reads `slot` at.
        [[nodiscard]] constexpr u32 GetShaderIndex(u32 slot) const
        {
            return static_cast<u32>(SlotRegionOffset / DescriptorStride) + slot;
        }

      private:
        [[nodiscard]] static constexpr VkDeviceSize RoundUp(VkDeviceSize value, VkDeviceSize multiple)
        {
            return ((value + multiple - 1) / multiple) * multiple;
        }
    };
} // namespace OloEngine

#endif // OLO_WITH_VULKAN
