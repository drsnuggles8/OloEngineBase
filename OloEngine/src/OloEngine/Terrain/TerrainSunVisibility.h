#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>
#include <span>

namespace OloEngine
{
    // Where the mountains around a place take its sun away (issue #2173).
    //
    // A pure function of heights and a direction: no renderer, no clock, no state, and
    // the same answer for the same input wherever it runs. The renderer asks it for the
    // light it draws (Renderer/MountainShadeMap.h). It is also the interface for a
    // simulation that wants to know which slope lies in the shade, for example to melt
    // snow: give it the simulated heights at hours the simulation chooses, and read
    // ShareAt. Nothing simulated does so today, and nothing here depends on a view.
    class TerrainSunVisibility
    {
      public:
        // A square field of heights in metres, `Posts` a side, rows along +z. The first and
        // last post lie on the border.
        struct Ground
        {
            std::span<const f32> Heights;
            u32 Posts = 0;
            f32 ExtentMetres = 0.0f;

            [[nodiscard]] bool IsUsable() const
            {
                return Posts >= 2 && ExtentMetres > 0.0f && Heights.size() == static_cast<sizet>(Posts) * Posts;
            }
        };

        // The sun is a disc: its lower edge leaves a ridge later than its upper edge, and
        // the difference grows with the distance to the ridge. That is the soft border.
        static constexpr f32 kSunRadiusRadians = 0.0047f;
        // A place counts as this much higher than it is. The bumps of a height model cast
        // nothing then; shadows of near things are the shadow maps' work. GLSL twin:
        // MOUNTAIN_SHADE_BIAS in include/AtmosphereShading.glsl.
        static constexpr f32 kReceiverBiasMetres = 8.0f;
        // The narrowest border, so an edge is never sharper than the field can carry.
        // GLSL twin: MOUNTAIN_SHADE_EDGE.
        static constexpr f32 kNarrowestEdgeMetres = 6.0f;
        // What a place without any shadow above it holds.
        static constexpr f32 kNoCeiling = -1.0e4f;

        // `inner` lies in the middle of `wide`, a coarser and larger field that may be
        // empty; both must be usable otherwise. A light below the horizon is treated as one
        // that grazes it. Work grows with the posts, not with the length of the shadows.
        [[nodiscard]] static TerrainSunVisibility Compute(const Ground& inner, const Ground& wide, const glm::vec3& towardSun);

        // The share of the sun's disc seen from a place, 0 to 1. `position` is relative to
        // the common centre of both fields; y is in the heights' own metres. 1 outside them.
        [[nodiscard]] f32 ShareAt(const glm::vec3& position) const;

        // The same from two ceilings: below the first the whole sun is hidden, above the
        // second none of it. GLSL twin: atmosphereMountainShade.
        [[nodiscard]] static f32 Share(const glm::vec2& ceilings, f32 height);

        // One of the two fields as `side` x `side` texels, each the ceilings at its centre,
        // rows along +z. Empty when there is no such field.
        [[nodiscard]] TArray<glm::vec2> Resample(bool wide, u32 side) const;

        [[nodiscard]] bool HasWide() const
        {
            return m_Wide.Posts != 0;
        }

      private:
        struct Field
        {
            TArray<glm::vec2> Ceilings;
            u32 Posts = 0;
            f32 ExtentMetres = 0.0f;

            [[nodiscard]] glm::vec2 At(f32 x, f32 z) const;
        };

        [[nodiscard]] static Field Sweep(const Ground& ground, const glm::vec2& toward, const glm::vec2& fallPerMetre, const Field& around);

        Field m_Near;
        Field m_Wide;
    };
} // namespace OloEngine
