// OLO_TEST_LAYER: plumbing
// CPU-only. The factory fixture verifies actual fence retirement and GPU bytes.
#include "OloEngine/Core/Base.h"

#include <gtest/gtest.h>

#if OLO_WITH_VULKAN

#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"
#include "Platform/Vulkan/VulkanBufferHeap.h"

#include <cstdint>
#include <limits>

namespace
{
    using namespace OloEngine;

    TEST(VulkanBufferHeap, AlignmentIsolatesFlushAtomsAndStorageOffsets)
    {
        VkPhysicalDeviceLimits limits{};
        limits.nonCoherentAtomSize = 64;
        limits.minStorageBufferOffsetAlignment = 256;
        const auto vertex = VulkanBufferRanges::Alignment(limits, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        const auto index = VulkanBufferRanges::Alignment(limits, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        EXPECT_EQ(vertex, 256u);
        EXPECT_EQ(index, 64u);
        VulkanBufferRanges page(512);
        const auto first = page.Allocate(3, index);
        const auto second = page.Allocate(1, index);
        const auto storage = page.Allocate(129, vertex);
        EXPECT_NE(first.Token, VK_NULL_HANDLE);
        EXPECT_NE(second.Token, VK_NULL_HANDLE);
        EXPECT_NE(storage.Token, VK_NULL_HANDLE);
        EXPECT_EQ(first.Offset, 0u);
        EXPECT_EQ(second.Offset, 64u);
        EXPECT_EQ(storage.Offset, 256u);
        page.Free(first.Token);
        page.Free(second.Token);
        page.Free(storage.Token);
        EXPECT_TRUE(page.Empty());
    }

    TEST(VulkanBufferHeap, FragmentedFreeBytesCoalesceWithoutRelocatingLiveRanges)
    {
        VulkanBufferRanges page(1024);
        const auto first = page.Allocate(256, 16);
        const auto middle = page.Allocate(256, 16);
        const auto third = page.Allocate(256, 16);
        const auto last = page.Allocate(256, 16);
        EXPECT_NE(last.Token, VK_NULL_HANDLE);
        EXPECT_EQ(page.Allocate(1, 16).Token, VK_NULL_HANDLE);
        page.Free(first.Token);
        page.Free(third.Token);
        EXPECT_EQ(page.Allocate(512, 16).Token, VK_NULL_HANDLE);
        page.Free(middle.Token);
        const auto joined = page.Allocate(768, 16);
        EXPECT_NE(joined.Token, VK_NULL_HANDLE);
        EXPECT_EQ(joined.Offset, 0u);
        EXPECT_EQ(joined.Offset + 768, last.Offset);
        page.Free(last.Token);
        page.Free(joined.Token);
        EXPECT_TRUE(page.Empty());
    }

    TEST(VulkanBufferHeap, InvalidOrOversizedRequestsCannotWrapIntoThePage)
    {
        constexpr auto half = VulkanBufferRanges::PageBytes / 2;
        EXPECT_TRUE(VulkanBufferRanges::CanPool(half, 16));
        EXPECT_FALSE(VulkanBufferRanges::CanPool(half + 1, 16));
        EXPECT_FALSE(VulkanBufferRanges::CanPool(0, 16));
        VulkanBufferRanges page(63);
        EXPECT_EQ(page.Allocate(0, 16).Token, VK_NULL_HANDLE);
        EXPECT_EQ(page.Allocate(1, 0).Token, VK_NULL_HANDLE);
        EXPECT_EQ(page.Allocate(1, 3).Token, VK_NULL_HANDLE);
        EXPECT_EQ(page.Allocate(63, 16).Token, VK_NULL_HANDLE);
        EXPECT_EQ(page.Allocate(std::numeric_limits<VkDeviceSize>::max(), 16).Token, VK_NULL_HANDLE);
        EXPECT_TRUE(page.Empty());
    }

    TEST(VulkanBufferHeap, StreamingBudgetsRequireIndividualBacking)
    {
        constexpr VkDeviceSize bytes = 64 * 1024;
        constexpr VkDeviceSize alignment = 256;
        const RendererMemoryOwnerScope ordinary("OtherPass", MemoryLifetime::PassOwned);
        EXPECT_TRUE(VulkanBufferRanges::CanPool(bytes, alignment));
        {
            const RendererMemoryOwnerScope eager("GroomRenderPass", MemoryLifetime::PassOwned);
            EXPECT_FALSE(VulkanBufferRanges::CanPool(bytes, alignment));
            for (const auto* owner : { "Groom streaming detail", "Groom streaming floor" })
            {
                SCOPED_TRACE(owner);
                const RendererMemoryOwnerScope streaming(owner, MemoryLifetime::Persistent);
                EXPECT_FALSE(VulkanBufferRanges::CanPool(bytes, alignment));
            }
        }
        {
            const RendererMemoryOwnerScope foliage("Foliage streaming detail", MemoryLifetime::Asset);
            EXPECT_FALSE(VulkanBufferRanges::CanPool(bytes, alignment));
        }
        EXPECT_TRUE(VulkanBufferRanges::CanPool(bytes, alignment));
    }

    TEST(VulkanBufferHeap, WholeAndRangedFillsStopBeforeTheNextSlice)
    {
        const VulkanBufferView view{ reinterpret_cast<VkBuffer>(static_cast<std::uintptr_t>(1)), 256, 19, 4096 };
        EXPECT_EQ(view.FillSize(0, VK_WHOLE_SIZE), 16u);
        EXPECT_EQ(view.FillSize(4, VK_WHOLE_SIZE), 12u);
        EXPECT_EQ(view.FillSize(4, 8), 8u);
        EXPECT_EQ(view.FillSize(1, 4), 0u);
        EXPECT_EQ(view.FillSize(4, 7), 0u);
        EXPECT_EQ(view.FillSize(16, 4), 0u);
        EXPECT_EQ(view.FillSize(20, VK_WHOLE_SIZE), 0u);
        EXPECT_TRUE(view.Contains(16, 3));
        EXPECT_FALSE(view.Contains(16, VK_WHOLE_SIZE));
        EXPECT_FALSE(view.Contains(VK_WHOLE_SIZE, 2));
    }
} // namespace

#else
TEST(VulkanBufferHeap, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built without Vulkan";
}
#endif
