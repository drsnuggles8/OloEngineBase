// OLO_TEST_LAYER: plumbing
// =============================================================================
// VulkanImplicitLayerIsolationTest — issues #2122, #2102.
//
// Capture and overlay tools register implicit Vulkan layers that the loader
// puts into every instance on the machine, the test process included: on the
// owner's PC the OBS capture layer (VK_LAYER_OBS_HOOK, with no enable switch)
// was loaded into every bare device the suites bring up and down, and the
// test process's intermittent crashes (#2122: a worker thread calling a null
// pointer right after a device was created) happened with it loaded. The test
// main sets VK_LOADER_LAYERS_DISABLE=~implicit~ before any loader call; pinned
// here: the loader then offers none of those layers to this process.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/Core/Base.h"

#include <gtest/gtest.h>

#if !OLO_WITH_VULKAN

TEST(VulkanImplicitLayerIsolation, SkipsWhenNotCompiledIn)
{
    GTEST_SKIP() << "Built with OLO_WITH_VULKAN=OFF — the Vulkan backend is not compiled in.";
}

#else

#include <volk.h>

#include <array>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // Vulkan's VK_LOADER_LAYERS_DISABLE is a comma-separated token list
        // whose tokens the loader compares case-insensitively (`~implicit~`,
        // `~all~`, `*`, `**` all disable implicit layers). Any value with none
        // of those tokens is a deliberate runner override to inspect implicit
        // layers.
        [[nodiscard]] bool DisablesImplicitLayers(std::string_view value)
        {
            std::size_t pos = 0;
            while (pos < value.size())
            {
                const std::size_t comma = value.find(',', pos);
                const std::string_view raw =
                    (comma == std::string_view::npos) ? value.substr(pos) : value.substr(pos, comma - pos);
                std::string token;
                token.reserve(raw.size());
                for (const unsigned char c : raw)
                {
                    token.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
                }
                if (token == "~implicit~" || token == "~all~" || token == "*" || token == "**")
                {
                    return true;
                }
                if (comma == std::string_view::npos)
                {
                    break;
                }
                pos = comma + 1;
            }
            return false;
        }
    } // namespace

    TEST(VulkanImplicitLayerIsolation, NoCaptureOrOverlayLayerReachesTheTestProcess)
    {
#ifndef _WIN32
        GTEST_SKIP() << "The test main disables implicit layers on Windows only.";
#else
        const char* disabled = std::getenv("VK_LOADER_LAYERS_DISABLE");
        ASSERT_NE(disabled, nullptr) << "the test main did not set VK_LOADER_LAYERS_DISABLE";
        if (!DisablesImplicitLayers(disabled))
        {
            GTEST_SKIP() << "Runner explicitly overrode VK_LOADER_LAYERS_DISABLE=" << disabled
                         << " without ~implicit~ or ~all~.";
        }
        if (volkInitialize() != VK_SUCCESS)
        {
            GTEST_SKIP() << "No Vulkan loader on this machine.";
        }
        u32 count = 0;
        ASSERT_EQ(vkEnumerateInstanceLayerProperties(&count, nullptr), VK_SUCCESS);
        std::vector<VkLayerProperties> layers(count);
        ASSERT_EQ(vkEnumerateInstanceLayerProperties(&count, layers.data()), VK_SUCCESS);
        layers.resize(count);

        // The implicit layers the Windows capture and overlay tools install.
        constexpr std::array<std::string_view, 5> kImplicit{ "VK_LAYER_OBS_HOOK", "VK_LAYER_VALVE_steam_overlay",
                                                             "VK_LAYER_VALVE_steam_fossilize", "VK_LAYER_EOS_Overlay",
                                                             "VK_LAYER_RENDERDOC_Capture" };
        for (const VkLayerProperties& layer : layers)
        {
            const std::string_view name = layer.layerName;
            for (const std::string_view implicit : kImplicit)
            {
                EXPECT_NE(name, implicit) << "the implicit layer " << name << " is offered to the test process ("
                                          << "VK_LOADER_LAYERS_DISABLE=" << disabled << ")";
            }
        }
#endif
    }
} // namespace OloEngine::Tests

#endif // OLO_WITH_VULKAN
