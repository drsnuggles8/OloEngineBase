#pragma once

#include "OloEngine/Core/Base.h"

#include <algorithm>
#include <array>
#include <cmath>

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
    } // namespace CascadeLayout
} // namespace OloEngine
