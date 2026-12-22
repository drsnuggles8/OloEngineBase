#pragma once

#include "OloEngine/Core/Base.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>

namespace OloEngine
{
    // Zero weights keep the linear blade bend. Stiffness progressively replaces
    // it with an anchored quadratic bend.
    inline glm::vec4 SanitizeFoliageWind(f32 stiffness, f32 branch, f32 leaf, bool debug = false)
    {
        const auto weight = [](f32 value)
        { return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f; };
        return { weight(stiffness), weight(branch), weight(leaf), debug ? 1.0f : 0.0f };
    }

    inline f32 FoliageWindPhase(u64 id)
    {
        id ^= id >> 30;
        id *= 0xbf58476d1ce4e5b9ull;
        id ^= id >> 27;
        id *= 0x94d049bb133111ebull;
        id ^= id >> 31;
        return static_cast<f32>(id & 0xffffffu) * (6.2831853f / 16777216.0f);
    }

    // foliageBendMask at the top of the plant, where it is largest: how much of
    // the trunk's displacement a plant this stiff takes.
    inline f32 FoliageWindTipBend(f32 stiffness)
    {
        return glm::mix(1.0f, 1.0f / (1.0f + 4.0f * stiffness), stiffness);
    }

    // The trunk's displacement per unit of strength at the plant's top. The
    // field's velocity is capped to length 20, so it is at most 2; the still-air
    // sway peaks at 1.118. The per-plant modulation never exceeds 1.
    inline constexpr f32 kFoliageWindVelocityCap = 20.0f;
    inline constexpr f32 kFoliageWindMetresPerVelocity = 0.1f;
    inline constexpr f32 kFoliageStillAirExtent = 1.118034f;

    // Shared with FoliageWind.glsl, one model for every layer (#1502). The bound
    // over every wind: branch <= .35*strength, leaf <= .15*strength.
    inline f32 FoliageWindMaximumDisplacement(f32 strength, const glm::vec4& weights)
    {
        constexpr f32 trunk = kFoliageWindVelocityCap * kFoliageWindMetresPerVelocity;
        return std::abs(std::isfinite(strength) ? strength : 0.0f) *
               (trunk * FoliageWindTipBend(weights.x) + 0.35f * weights.y + 0.15f * weights.z);
    }

    // The same bound for the wind that blows now. `peakSpeed` is
    // WindField::PeakSpeed(); without a field the plants sway in still air.
    inline f32 FoliageWindCurrentDisplacement(f32 strength, const glm::vec4& weights, bool fieldEnabled, f32 peakSpeed)
    {
        const f32 trunk = fieldEnabled ? std::min(peakSpeed, kFoliageWindVelocityCap) * kFoliageWindMetresPerVelocity
                                       : kFoliageStillAirExtent;
        return std::abs(std::isfinite(strength) ? strength : 0.0f) *
               (trunk * FoliageWindTipBend(weights.x) + 0.35f * weights.y + 0.15f * weights.z);
    }

    // Where a plant stops evaluating the wind (issue #2094): at End metres from
    // the main eye its largest displacement covers kFoliageWindInvisiblePixels,
    // and it fades out from FadeStart on, so nothing is seen to stop. Derived,
    // not authored: it follows the wind, the zoom and the resolution.
    // End 0 means the wind never stops.
    struct FoliageWindReach
    {
        f32 FadeStart = 0.0f;
        f32 End = 0.0f;
    };

    inline constexpr f32 kFoliageWindInvisiblePixels = 0.5f;

    // `displacement` is in world metres, `pixelsPerMetre` is
    // Renderer3D::GetViewPixelsPerMetre(): 0 for an orthographic view, in which
    // no distance makes a plant smaller.
    inline FoliageWindReach ComputeFoliageWindReach(f32 displacement, f32 pixelsPerMetre)
    {
        if (!std::isfinite(displacement) || !std::isfinite(pixelsPerMetre) || pixelsPerMetre <= 0.0f)
            return {};
        // Never 0: a layer that does not move at all stops everywhere.
        const f32 end = std::max(displacement * pixelsPerMetre / kFoliageWindInvisiblePixels, 1e-3f);
        return { 0.75f * end, end };
    }

    inline f32 FoliageImpostorBoundsRadius(f32 cardRadius)
    {
        return cardRadius * 1.41421356237f;
    }

    struct FoliageWindHistory
    {
        f32 Time = 0.0f;
        f32 PreviousTime = 0.0f;
        bool ResetPending = true;

        void Advance(f32 time, f32 previousTime)
        {
            Time = std::isfinite(time) ? time : 0.0f;
            PreviousTime = ResetPending || !std::isfinite(previousTime) || previousTime > Time ? Time : previousTime;
            ResetPending = false;
        }

        void Reset()
        {
            ResetPending = true;
        }
    };
} // namespace OloEngine
