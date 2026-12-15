#pragma once

#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace OloEngine::Tests::MountainEvidence
{
    inline const char* PathName(RenderingPath path)
    {
        switch (path)
        {
            case RenderingPath::Forward:
                return "Forward";
            case RenderingPath::ForwardPlus:
                return "ForwardPlus";
            case RenderingPath::Deferred:
                return "Deferred";
            default:
                return "Unknown";
        }
    }

    inline u32 ChangedPixels(const std::vector<u8>& before, const std::vector<u8>& after)
    {
        u32 changed = 0;
        for (sizet i = 0; i < before.size(); i += 4)
            for (u32 c = 0; c < 3; ++c)
                if (std::abs(static_cast<int>(before[i + c]) - after[i + c]) > 12)
                {
                    ++changed;
                    break;
                }
        return changed;
    }

    // DRS keeps the full allocation and renders in the corner at texel
    // (0,0). ReadbackRgba8 returns GL row order even on Vulkan, so the
    // rendered region starts at opposite ends of the readback buffer.
    inline void WriteFrame(const std::string& name, const std::vector<u8>& image, u32 width, u32 height, f32 scale)
    {
        ASSERT_GT(scale, 0.0f);
        ASSERT_LE(scale, 1.0f);
        ASSERT_EQ(image.size(), static_cast<sizet>(width) * height * 4);
        const u32 w = static_cast<u32>(std::floor(static_cast<f32>(width) * scale));
        const u32 h = static_cast<u32>(std::floor(static_cast<f32>(height) * scale));
        ASSERT_GT(w, 0u);
        ASSERT_GT(h, 0u);
        const u32 top = RHI::RenderTargetRowsAreBottomUp() ? h - 1 : height - 1;
        const i32 stride = static_cast<i32>(width * 4);
        const auto dir = std::filesystem::path("assets/tests/visual");
        std::filesystem::create_directories(dir);
        ::stbi_flip_vertically_on_write(0);
        ASSERT_NE(::stbi_write_png((dir / (name + ".png")).string().c_str(), w, h, 4,
                                   image.data() + static_cast<sizet>(top) * stride, -stride),
                  0);
    }
} // namespace OloEngine::Tests::MountainEvidence
