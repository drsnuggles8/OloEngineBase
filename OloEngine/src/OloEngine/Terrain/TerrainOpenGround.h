#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Texture2DArray.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <filesystem>

namespace OloEngine
{
    // The CPU side of include/TerrainOpenGround.glsl (issue #2173): the tile its grain
    // comes from, and the parts of its arithmetic that a test pins.
    namespace TerrainOpenGround
    {
        // Twins: OPEN_GROUND_TILE and OPEN_GROUND_SLOPE_RANGE in the GLSL, PIXEL * SIZE and
        // SLOPE_RANGE in tools/kestrel-terrain/build_ground_detail.py.
        inline constexpr f32 kTileMetres = 204.8f;
        inline constexpr f32 kSlopeRange = 1.5f;

        // Two square images of one size, as the layers of one repeating texture with mips.
        // Render thread. Null, with a logged reason, when one does not load.
        [[nodiscard]] Ref<Texture2DArray> LoadDetail(const std::filesystem::path& fields, const std::filesystem::path& slopes);

        // The part of a ranked field that a share asks for: over a field whose values are
        // spread evenly over 0..1 the mean of the result is the share. GLSL twin:
        // oloOpenGroundCut.
        [[nodiscard]] inline f32 Cut(f32 share, f32 field, f32 soft, f32 crisp)
        {
            const f32 width = std::max(std::min({ soft, share, 1.0f - share }), 0.0001f);
            const f32 edge = std::clamp((0.001f + 0.998f * field - 1.0f + share) / (2.0f * width) + 0.5f, 0.0f, 1.0f);
            return share + (edge - share) * crisp;
        }

        // The rank of the mean of two evenly spread, independent fields, evenly spread again,
        // so that Cut still delivers its share of it. GLSL twin: oloOpenGroundEven.
        [[nodiscard]] inline f32 Even(f32 mean)
        {
            return mean < 0.5f ? 2.0f * mean * mean : 1.0f - 2.0f * (1.0f - mean) * (1.0f - mean);
        }

        // u_TerrainOpenGround. Without its turf layer (-1) open ground is not drawn.
        [[nodiscard]] inline glm::vec4 PackParams(i32 turfLayer, f32 nearMetres, f32 farMetres)
        {
            return turfLayer >= 0 ? glm::vec4(1.0f, nearMetres, farMetres, static_cast<f32>(turfLayer)) : glm::vec4(0.0f);
        }
    } // namespace TerrainOpenGround
} // namespace OloEngine
