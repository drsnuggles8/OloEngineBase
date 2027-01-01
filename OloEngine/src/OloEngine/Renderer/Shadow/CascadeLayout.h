#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace OloEngine
{
    // Where the sun's shadow cascades end (#2215). Pure functions; ShadowMap::ComputeCSMCascades uses them.
    //
    // The practical split scheme (CascadeSplitLambda) starts from the camera's near plane. In a scene that is
    // kilometres deep that is the wrong end: near 0.5 m, far 1800 m and lambda 0.8 put the first split at 93 m,
    // so a door lamp seen from 5 m gets a shadow texel of 6 cm. A light that authors a FIRST CASCADE instead says
    // how far the finest shadows reach for a viewer on the ground. The other splits then grow by one constant
    // factor up to the shadow distance, which keeps a texel's size on the screen the same behind every split.
    namespace CascadeLayout
    {
        // A viewer above the ground has nothing to shade between itself and the ground, so the first cascade grows
        // with the viewer's height: 1.6 times the height is where a camera looking down at 40 degrees meets it.
        inline constexpr f32 kReachPerMetreOfHeight = 1.6f;
        // It grows in steps of sqrt(2), and gives a step back only below this fraction of it: each change of size
        // moves every shadow edge by up to a texel, so it must not happen while a camera hovers.
        inline constexpr f32 kStepBackFraction = 0.9f;
        inline constexpr i32 kMaxSteps = 32;

        [[nodiscard]] inline f32 ReachOfStep(f32 authoredReach, i32 step)
        {
            return authoredReach * std::exp2(0.5f * static_cast<f32>(step));
        }

        // The step to use this frame, from the one used last. A height that is not finite counts as none.
        [[nodiscard]] inline i32 NextStep(i32 previousStep, f32 authoredReach, f32 heightAboveGround)
        {
            const f32 needed = std::isfinite(heightAboveGround) ? kReachPerMetreOfHeight * std::max(heightAboveGround, 0.0f) : 0.0f;
            i32 step = std::clamp(previousStep, 0, kMaxSteps);
            while (step < kMaxSteps && needed > ReachOfStep(authoredReach, step))
                ++step;
            while (step > 0 && needed < kStepBackFraction * ReachOfStep(authoredReach, step - 1))
                --step;
            return step;
        }

        // The far end of each cascade: `firstReach`, then one constant factor per cascade up to `farDistance`.
        template<sizet Count>
        [[nodiscard]] std::array<f32, Count> FarEnds(f32 firstReach, f32 nearDistance, f32 farDistance)
        {
            static_assert(Count >= 2);
            // Never behind the near plane, and never so far that the others have no room.
            const f32 first = std::min(std::max(firstReach, 2.0f * nearDistance), 0.5f * farDistance);
            std::array<f32, Count> ends{};
            for (sizet i = 0; i + 1 < Count; ++i)
                ends[i] = first * std::pow(farDistance / first, static_cast<f32>(i) / static_cast<f32>(Count - 1));
            ends[Count - 1] = farDistance;
            return ends;
        }

        // The depths a cascade is sampled at, as factors of the split before it
        // and of its own. PBRCommon.glsl cross-fades into the next cascade over
        // the last 10 % before a split, so cascade c+1 is read from 0.9 of
        // cascade c's split on; the rest is slack for rounding.
        inline constexpr f32 kVisibleSliceNear = 0.89f;
        inline constexpr f32 kVisibleSliceFar = 1.02f;

        // How far from a receiver's own texel the shaders sample: the PCSS disk
        // (radius up to 4 * the light's size of 4 * softness texels, else the
        // 3x3 filter), and the receiver's offset along its normal.
        [[nodiscard]] inline f32 ReceiverPadTexels(bool softShadows, f32 softness, f32 normalBiasTexels,
                                                   f32 normalBiasMetres, f32 texelWorldSize)
        {
            constexpr f32 kSlack = 8.0f;
            const f32 filter = softShadows ? 16.0f * std::max(softness, 0.05f) : 2.0f;
            const f32 metres = texelWorldSize > 0.0f ? std::abs(normalBiasMetres) / texelWorldSize : 0.0f;
            const f32 pad = kSlack + filter + std::abs(normalBiasTexels) + metres;
            return std::isfinite(pad) ? std::max(pad, 24.0f) : 24.0f;
        }

        // Tightens an orthographic cascade view-projection to the light-space XY
        // footprint of the main camera's perspective sub-frustum slice
        // `[nearSplit, farSplit]`, padded by `padTexels` shadow-map texels.
        // Light-space Z is kept intact so any caster outside the camera view
        // upstream toward the sun still casts into the visible slice.
        // Never use for a cached static layer (the camera may turn).
        [[nodiscard]] inline glm::mat4 BuildVisibleCascadeCullVP(
            const glm::mat4& lightVP, const glm::mat4& cameraView, const glm::mat4& cameraProjection,
            f32 nearSplit, f32 farSplit, u32 resolution, f32 padTexels = 24.0f)
        {
            if (!std::isfinite(nearSplit) || !std::isfinite(farSplit) || !(farSplit > 0.0f) || resolution == 0u)
                return lightVP;
            // Perspective projection only: orthographic views keep the full cascade.
            if (std::abs(cameraProjection[3][3]) > 1e-5f ||
                std::abs(cameraProjection[0][0]) < 1e-6f || std::abs(cameraProjection[1][1]) < 1e-6f)
            {
                return lightVP;
            }
            const f32 zNear = std::max(nearSplit, 0.0f);
            const f32 zFar = std::max(farSplit, zNear + 1e-3f);
            const glm::mat4 invView = glm::inverse(cameraView);

            f32 minX = std::numeric_limits<f32>::max();
            f32 maxX = std::numeric_limits<f32>::lowest();
            f32 minY = std::numeric_limits<f32>::max();
            f32 maxY = std::numeric_limits<f32>::lowest();

            for (const f32 depth : { zNear, zFar })
            {
                for (const f32 nx : { -1.0f, 1.0f })
                {
                    for (const f32 ny : { -1.0f, 1.0f })
                    {
                        const f32 vx = (nx + cameraProjection[2][0]) * depth / cameraProjection[0][0];
                        const f32 vy = (ny + cameraProjection[2][1]) * depth / cameraProjection[1][1];
                        const glm::vec4 world = invView * glm::vec4(vx, vy, -depth, 1.0f);
                        const glm::vec4 clip = lightVP * world;
                        if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.w) ||
                            std::abs(clip.w) < 1e-6f)
                        {
                            return lightVP;
                        }
                        const f32 lx = clip.x / clip.w;
                        const f32 ly = clip.y / clip.w;
                        minX = std::min(minX, lx);
                        maxX = std::max(maxX, lx);
                        minY = std::min(minY, ly);
                        maxY = std::max(maxY, ly);
                    }
                }
            }

            const f32 padNdc = 2.0f * std::max(padTexels, 0.0f) / static_cast<f32>(resolution);
            minX = std::clamp(minX - padNdc, -1.0f, 1.0f);
            maxX = std::clamp(maxX + padNdc, -1.0f, 1.0f);
            minY = std::clamp(minY - padNdc, -1.0f, 1.0f);
            maxY = std::clamp(maxY + padNdc, -1.0f, 1.0f);

            if ((maxX - minX) < 1e-4f || (maxY - minY) < 1e-4f)
                return lightVP;
            if (minX <= -1.0f && maxX >= 1.0f && minY <= -1.0f && maxY >= 1.0f)
                return lightVP;

            glm::mat4 crop(1.0f);
            crop[0][0] = 2.0f / (maxX - minX);
            crop[3][0] = -(maxX + minX) / (maxX - minX);
            crop[1][1] = 2.0f / (maxY - minY);
            crop[3][1] = -(maxY + minY) / (maxY - minY);
            return crop * lightVP;
        }
    } // namespace CascadeLayout
} // namespace OloEngine
