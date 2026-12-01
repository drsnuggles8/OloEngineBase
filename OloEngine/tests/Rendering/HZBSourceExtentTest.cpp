// OLO_TEST_LAYER: L1
// =============================================================================
// HZBSourceExtentTest — the occlusion pyramid's source extent is the rendered
// corner to the texel (#1822).
//
// Under a dynamic render scale the occlusion HZB is built from the [0, render)
// corner of a storage-sized depth (HZBGenerator::SetSourceExtent). The extent
// comes back from the render scale's bounds, render / storage as a float, so
// it has to round-trip the integer extent the render graph floored the scale
// to, or the pyramid's corner and the G-Buffer's active viewport disagree by a
// texel at some sizes. Odd storage sizes are where a truncation would show.
// =============================================================================

#include "OloEnginePCH.h"

#include "OloEngine/Renderer/HZBGenerator.h"

#include <glm/glm.hpp>
#include <gtest/gtest.h>

namespace OloEngine::Tests
{
    namespace
    {
        // RenderGraph::GetRenderWidth/Height and GetRenderScaleBounds.
        [[nodiscard]] u32 RenderExtent(u32 storage, f32 scale)
        {
            return static_cast<u32>(glm::floor(static_cast<f32>(storage) * scale));
        }
        [[nodiscard]] f32 Bound(u32 render, u32 storage)
        {
            return static_cast<f32>(render) / static_cast<f32>(storage);
        }
    } // namespace

    TEST(HZBSourceExtent, RoundTripsTheRenderExtentForEveryStorageSizeAndScale)
    {
        u32 checked = 0;
        u32 mismatches = 0;
        for (u32 storage = 1; storage <= 4096; ++storage)
        {
            for (u32 percent = 25; percent <= 100; ++percent)
            {
                const f32 scale = static_cast<f32>(percent) / 100.0f;
                const u32 render = RenderExtent(storage, scale);
                if (render == 0u)
                    continue;
                const glm::uvec2 extent =
                    HZBGenerator::RenderedSourceExtent(storage, storage, glm::vec2(Bound(render, storage)));
                ++checked;
                if (extent.x != render || extent.y != render)
                {
                    ADD_FAILURE() << storage << " px at scale " << scale << ": render " << render << ", extent " << extent.x;
                    if (++mismatches > 10u)
                        return;
                }
            }
        }
        EXPECT_GT(checked, 300000u);
    }

    TEST(HZBSourceExtent, AnOddGBufferAtTwoThirdsKeepsEachAxisOwnCorner)
    {
        // 941 x 627 at 0.67: 630 x 420 rendered, each axis floored on its own.
        const u32 width = 941;
        const u32 height = 627;
        const u32 renderWidth = RenderExtent(width, 0.67f);
        const u32 renderHeight = RenderExtent(height, 0.67f);
        ASSERT_EQ(renderWidth, 630u);
        ASSERT_EQ(renderHeight, 420u);
        const glm::uvec2 extent = HZBGenerator::RenderedSourceExtent(
            width, height, glm::vec2(Bound(renderWidth, width), Bound(renderHeight, height)));
        EXPECT_EQ(extent.x, renderWidth);
        EXPECT_EQ(extent.y, renderHeight);
    }

    TEST(HZBSourceExtent, NativeScaleIsTheWholeSource)
    {
        const glm::uvec2 extent = HZBGenerator::RenderedSourceExtent(1920, 1080, glm::vec2(1.0f));
        EXPECT_EQ(extent.x, 1920u);
        EXPECT_EQ(extent.y, 1080u);
    }
} // namespace OloEngine::Tests
