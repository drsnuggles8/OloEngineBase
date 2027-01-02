#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace OloEngine
{
    // Something that stands on the ground and hides part of the sky from the ground round it: a
    // house, a mast, a person (#2359). A scene hands them over (Scene::SetAmbientOccluders);
    // SphereProxyAORenderPass takes their shade out of the light of a CLOSED sky. It needs no
    // depth buffer, so it is smooth, does not move with the camera and reaches as far as the
    // thing is tall, which screen-space AO does not.
    struct AmbientOccluder
    {
        glm::vec3 Center{ 0.0f }; // the scene's own space
        glm::vec3 HalfExtents{ 0.0f };
        glm::vec2 AxisX{ 1.0f, 0.0f }; // where the box's X points, on world X and Z
        f32 Density = 1.0f;            // the share of the sky behind it that it hides: a lattice mast 0.35, a wall 1
        // Who it is, the same from frame to frame; 0 has no name. Where there are more than can be drawn, it decides
        // between things that look alike: by their size alone, a step of the camera would change who is left out.
        u32 Key = 0;
    };

    namespace AmbientOccluders
    {
        // The pass's uniform block holds this many (SphereProxyAOUBO).
        inline constexpr u32 kMaxBoxes = 256u;
        // The smallest of them fade by their place in the order, the last to nearly nothing: one box more
        // takes this fraction of one box's shade from each of these, and nothing from the larger ones.
        inline constexpr u32 kFadingBoxes = 64u;
        // A named box counts for its size times 2^-x in that order, x in [0, this) from its key. People who stand
        // together are then spread over the order, and a small change of size moves each a few places at most.
        inline constexpr f32 kKeySpread = 1.0f;
        // A box works as far as this times its height, measured from its sides.
        inline constexpr f32 kReachPerHeight = 1.25f;
        // Smaller than this (half diagonal over distance) a box fades out, and is gone at half of it.
        inline constexpr f32 kSmallestSize = 0.0075f;
        // Half extents under this are no box: squared in the shader, a tiny one is 0.
        inline constexpr f32 kThinnest = 1e-3f;

        // One box as the shader has it, `view` space.
        struct Packed
        {
            glm::vec4 CenterDensity{ 0.0f };
            glm::vec4 AxisXHeight{ 0.0f }; // xyz = the X axis times half the height, w = half extent on X
            glm::vec4 AxisZ{ 0.0f };       // xyz = the Z axis, w = half extent on Z
        };

        // The integral of one edge of a polygon over the cosine-weighted hemisphere, divided by 2 pi
        // (Heitz et al., "Real-Time Polygonal-Light Shading with Linearly Transformed Cosines", 2016).
        [[nodiscard]] inline f32 EdgeIntegral(const glm::vec3& a, const glm::vec3& b, const glm::vec3& normal)
        {
            const f32 x = glm::dot(a, b);
            const f32 y = std::abs(x);
            const f32 v = (0.8543985f + (0.4965155f + 0.0145206f * y) * y) / (3.4175940f + (4.1616724f + y) * y);
            const f32 k = x > 0.0f ? v : 0.5f / std::sqrt(std::max(1.0f - x * x, 1e-7f)) - v;
            return glm::dot(glm::cross(a, b), normal) * k;
        }

        // The share of the cosine-weighted hemisphere over `normal` that a solid box hides, 0 to 1.
        // `position` and `normal` in the box's own axes, its middle at 0. The same integral as BoxOcclusion in
        // compute/SphereProxyAO.comp, which takes the faces' common outline instead of each face.
        [[nodiscard]] inline f32 BoxOcclusion(const glm::vec3& position, const glm::vec3& normal, const glm::vec3& half)
        {
            f32 hidden = 0.0f;
            for (i32 axis = 0; axis < 3; ++axis)
            {
                if (std::abs(position[axis]) <= half[axis])
                    continue;
                const i32 u = (axis + 1) % 3;
                const i32 w = (axis + 2) % 3;
                std::array<glm::vec3, 4> corner{};
                for (i32 i = 0; i < 4; ++i)
                {
                    glm::vec3 at{ 0.0f };
                    at[axis] = position[axis] > 0.0f ? half[axis] : -half[axis];
                    at[u] = (i == 1 || i == 2) ? half[u] : -half[u];
                    at[w] = i >= 2 ? half[w] : -half[w];
                    at -= position;
                    corner[static_cast<sizet>(i)] = at;
                }
                // Only what stands over the horizon hides sky: the edges are cut there, and the cut is an edge too.
                f32 face = 0.0f;
                glm::vec3 down{ 0.0f };
                glm::vec3 up{ 0.0f };
                for (sizet i = 0; i < 4; ++i)
                {
                    glm::vec3 a = corner[i];
                    glm::vec3 b = corner[(i + 1) % 4];
                    const f32 ha = glm::dot(a, normal);
                    const f32 hb = glm::dot(b, normal);
                    if (ha <= 0.0f && hb <= 0.0f)
                        continue;
                    if (ha <= 0.0f)
                        up = a = glm::normalize(glm::mix(a, b, ha / (ha - hb)));
                    if (hb <= 0.0f)
                        down = b = glm::normalize(glm::mix(a, b, ha / (ha - hb)));
                    face += EdgeIntegral(glm::normalize(a), glm::normalize(b), normal);
                }
                face += EdgeIntegral(down, up, normal);
                hidden += std::abs(face);
            }
            return std::clamp(hidden, 0.0f, 1.0f);
        }

        // How much of a box's shade is left `outside` metres from its sides.
        [[nodiscard]] inline f32 Reach(f32 outside, f32 halfHeight)
        {
            const f32 t = std::clamp((outside / std::max(2.0f * halfHeight * kReachPerHeight, 1e-4f) - 0.3f) / 0.7f, 0.0f, 1.0f);
            return 1.0f - t * t * (3.0f - 2.0f * t);
        }

        // The boxes worth drawing from `eye`, at most `limit`, each fading out before it is left out. One
        // whose shade is out of the picture takes no place from one in it. `viewRelative` is the view of
        // positions minus `renderOrigin`; an orthographic `projection` leaves nothing out.
        void Pack(std::span<const AmbientOccluder> boxes, const glm::vec3& eye, const glm::mat4& viewRelative,
                  const glm::mat4& projection, const glm::vec3& renderOrigin, u32 limit, std::vector<Packed>& out);
    } // namespace AmbientOccluders
} // namespace OloEngine
