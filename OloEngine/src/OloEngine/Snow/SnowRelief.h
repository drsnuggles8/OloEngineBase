#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"

#include <array>

namespace OloEngine
{
    // The fine shape of snow: four tileable reliefs, computed once on first use
    // (issue #2165). A texel stores the slope (red, green), the height (blue)
    // and the squared slope (alpha). Averaged down a mip chain the first pair
    // stays a correct normal, and alpha minus its square is the roughness that
    // the lost detail turns into, so snow does not go smooth with distance.
    namespace SnowRelief
    {
        enum class Layer : u32
        {
            Soft,   // powder: low swells and small lumps
            Wind,   // sastrugi along +x with ripples across them
            Tracks, // ski tracks and chop, running along +y
            Pits,   // melt cups
            Count
        };

        inline constexpr u32 kSize = 512;
        // Metres per tile, and the slope that a channel value of 1 stands for.
        // GLSL twins in include/SnowSurface.glsl (pinned by SnowSurfaceTest).
        inline constexpr std::array<f32, 4> kTileMetres{ 24.0f, 16.0f, 32.0f, 8.0f };
        inline constexpr f32 kMaxSlope = 0.8f;

        // Half-float RGBA texels of one layer, row-major, `size` across. Eight bits
        // are too few: a low sun shows each step of the slope as a patch.
        [[nodiscard]] TArray<u16> Bake(Layer layer, u32 size = kSize);

        // Render thread. An invalid handle when the texture could not be created.
        [[nodiscard]] RHI::ResourceHandle GetTexture();
        void Shutdown();
    } // namespace SnowRelief
} // namespace OloEngine
