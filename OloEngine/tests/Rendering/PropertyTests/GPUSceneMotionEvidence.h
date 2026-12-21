#pragma once

#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/Renderer3D.h"

#include <gtest/gtest.h>

#include <cmath>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    // SceneColor RT3 is what TAA sees on all three paths, including the
    // deferred velocity seed followed by the groom's own velocity writes.
    // The camera is fixed and only one subject moves by 0.25 world units
    // at a distance of about five. That is several percent of screen width,
    // well clear of a single pixel of projection jitter.
    inline void CheckGPUSceneMotion(const std::string& cell, bool moved)
    {
        ASSERT_TRUE(Renderer3D::IsEngineTAAWanted());
        EXPECT_EQ(Renderer3D::GetGPUSceneUnlinkedDrawCount(), 0u);
        auto fb = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
        ASSERT_TRUE(fb);
        const auto& spec = fb->GetSpecification();
        const auto velocity = fb->GetColorAttachmentHandle(3);
        ASSERT_TRUE(velocity.IsValid());
        std::vector<f32> pixels;
        ReadbackRgbaFloat(velocity, spec.Width, spec.Height, pixels);
        ASSERT_EQ(pixels.size(), static_cast<sizet>(spec.Width) * spec.Height * 4u);
        u32 moving = 0;
        for (sizet i = 0; i < pixels.size(); i += 4)
        {
            ASSERT_TRUE(std::isfinite(pixels[i]) && std::isfinite(pixels[i + 1]));
            moving += std::abs(pixels[i]) > 0.01f ? 1u : 0u;
        }
        OLO_CORE_INFO("{} moving pixels {}", cell, moving);
        if (moved)
        {
            EXPECT_GT(moving, 500u) << cell;
        }
        else
        {
            EXPECT_LT(moving, 50u) << cell;
        }
    }
} // namespace OloEngine::Tests
