// OLO_TEST_LAYER: plumbing
// =============================================================================
// VulkanDeviceLifetimeTest — issue #2102.
//
// The Vulkan backend keeps its pipeline cache, pipelines, descriptor heaps,
// frame arena and raw facade registries in deliberately leaked process-wide
// singletons, which outlive every device. Each holds native objects of the
// device that made them. ~VulkanContext released all of them before its device
// went; each test fixture that owns a bare VulkanDevice released a hand-picked
// subset, fourteen different lists. A fixture that skipped one handed the next
// device a dead pipeline cache or heap, and the monolithic OpenGL test run
// crashed a different Vulkan test each time.
//
// VulkanDevice::Shutdown now releases them for every owner. Pinned here: a
// device whose objects reached each singleton, shut down with no release by
// hand, leaves none of them holding anything. And a second bring-up is a new
// generation, because a heap that asked "is this my VkDevice?" could be told
// yes by a new device the driver put at the old one's address.
//
// Device-gated; skips headless and in the --olo-rhi=vulkan process.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/Core/Base.h"

#include <gtest/gtest.h>

#if !OLO_WITH_VULKAN

TEST(VulkanDeviceLifetime, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built with OLO_WITH_VULKAN=OFF — the Vulkan backend is not compiled in.";
}

#else

#include "Platform/Vulkan/VulkanDevice.h"
#include "Platform/Vulkan/VulkanFrameArena.h"
#include "Platform/Vulkan/VulkanPipelineCache.h"
#include "Platform/Vulkan/VulkanResourceHeap.h"
#include "Platform/Vulkan/VulkanSamplerHeap.h"

#include "VulkanTestSupport.h"

#include <exception>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        // Init a bare device the way every device fixture does; the failure
        // text when the machine refuses it.
        [[nodiscard]] std::string BringUp(VulkanDevice& device)
        {
            try
            {
                device.Init([](VkInstance)
                            { return VK_NULL_HANDLE; });
            }
            catch (const std::exception& e)
            {
                return e.what();
            }
            return {};
        }
    } // namespace

    TEST(VulkanDeviceLifetime, ShutdownLeavesNoProcessWideSingletonHoldingTheDevicesObjects)
    {
        OLO_VULKAN_DEVICE_OR_SKIP();

        VulkanDevice first;
        if (const std::string refused = BringUp(first); !refused.empty())
        {
            GTEST_SKIP() << "Vulkan bring-up refused on a contract-satisfying machine: " << refused;
        }
        VulkanDevice::ResetValidationErrorCount();
        const u64 firstGeneration = first.GetGeneration();
        EXPECT_NE(firstGeneration, 0u) << "a live device has a generation";

        // What a fixture's test body leaves behind: each singleton made objects
        // on this device.
        const bool resourceHeap = VulkanResourceHeap::Get().EnsureCreated();
        const bool samplerHeap = VulkanSamplerHeap::Get().EnsureCreated();
        VulkanFrameArena::Get().BeginFrame(0u);
        (void)VulkanPipelineCache::Get().Handle();
        ASSERT_TRUE(VulkanPipelineCache::Get().HasNativeCache()) << "the pipeline cache was not created";
        ASSERT_NE(VulkanFrameArena::Get().GetSlotBuffer(0u), VK_NULL_HANDLE) << "the frame arena made no buffer";
        ASSERT_TRUE(resourceHeap) << "the resource heap was not created";
        ASSERT_TRUE(samplerHeap) << "the sampler heap was not created";
        ASSERT_TRUE(VulkanResourceHeap::Get().IsCreated()) << "the resource heap reports not created";
        ASSERT_TRUE(VulkanSamplerHeap::Get().IsCreated()) << "the sampler heap reports not created";

        // No release by hand: Shutdown alone must leave nothing behind.
        first.Shutdown();

        EXPECT_FALSE(VulkanPipelineCache::Get().HasNativeCache()) << "the pipeline cache outlived its device";
        EXPECT_FALSE(VulkanResourceHeap::Get().IsCreated()) << "the resource heap outlived its device";
        EXPECT_FALSE(VulkanSamplerHeap::Get().IsCreated()) << "the sampler heap outlived its device";
        EXPECT_EQ(VulkanFrameArena::Get().GetSlotBuffer(0u), VK_NULL_HANDLE) << "the frame arena outlived its device";

        // The next bring-up is told apart from the last by its generation,
        // whatever VkDevice the driver hands back.
        VulkanDevice second;
        ASSERT_EQ(BringUp(second), std::string{}) << "the second bring-up was refused";
        EXPECT_GT(second.GetGeneration(), firstGeneration);
        EXPECT_TRUE(VulkanResourceHeap::Get().EnsureCreated()) << "the second device could not make its heap";
        second.Shutdown();
        EXPECT_FALSE(VulkanResourceHeap::Get().IsCreated());
        EXPECT_EQ(VulkanDevice::GetValidationErrorCount(), 0u)
            << "Zero validation errors (device-teardown object-leak reports land here too)";
    }
} // namespace OloEngine::Tests

#endif // OLO_WITH_VULKAN
