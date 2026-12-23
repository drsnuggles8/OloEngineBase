#include "OloEnginePCH.h"
#include "OloEngine/Atmosphere/SkyRepaint.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        constexpr u32 kFaces = 6;

        [[nodiscard]] f32 Luma(const glm::vec3& c)
        {
            return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        [[nodiscard]] f32 AngleBetween(const glm::vec3& a, const glm::vec3& b)
        {
            // From the chord: exact for the small angles that are asked for here, where
            // an arc cosine has no digits left.
            return 2.0f * std::asin(std::clamp(0.5f * glm::length(a - b), 0.0f, 1.0f));
        }

        // The steps something moved, in the finer of the two looks' measures.
        [[nodiscard]] f32 Moved(f32 angle, f32 stepA, f32 stepB)
        {
            const f32 step = stepA > 0.0f && stepB > 0.0f ? std::min(stepA, stepB) : std::max(stepA, stepB);
            return step > 0.0f ? angle / step : 0.0f;
        }

        [[nodiscard]] f32 MostMoved(const SkyLook& a, const SkyLook& b)
        {
            // The dome turns once round: 23:59 and 0:00 are next to each other.
            const f32 turn = std::abs(std::remainder(a.StarTurn - b.StarTurn, 2.0f * 3.14159265359f));
            return std::max({ Moved(AngleBetween(a.SunDirection, b.SunDirection), a.SunStep, b.SunStep),
                              Moved(AngleBetween(a.MoonDirection, b.MoonDirection), a.MoonStep, b.MoonStep),
                              Moved(turn, a.StarStep, b.StarStep) });
        }
    } // namespace

    f32 SkyLightDifference(const SkyLook& a, const SkyLook& b)
    {
        // A dim corner of a bright sky is measured against a tenth of the sky's
        // mean, or its noise would repaint a picture nobody sees change.
        f32 mean = 0.0f;
        for (u32 i = 0; i < SkyLook::kProbes; ++i)
            mean += Luma(a.Light[i]) + Luma(b.Light[i]);
        mean /= static_cast<f32>(2u * SkyLook::kProbes);
        const f32 floor = std::max(0.1f * mean, 1.0e-6f);

        f32 most = 0.0f;
        for (u32 i = 0; i < SkyLook::kProbes; ++i)
        {
            // Each colour against itself or the light as a whole, whichever is more: one
            // per cent more of everything is one per cent, and a blue sky's faint red
            // counts by what it adds to the picture.
            const glm::vec3 mean3 = 0.5f * (a.Light[i] + b.Light[i]);
            const glm::vec3 change = glm::abs(a.Light[i] - b.Light[i]) / glm::max(mean3, glm::vec3(std::max(Luma(mean3), floor)));
            most = std::max(most, std::max({ change.r, change.g, change.b }));
        }
        return most / kNoticeableLight;
    }

    f32 SkyDifference(const SkyLook& a, const SkyLook& b)
    {
        return std::max(SkyLightDifference(a, b), MostMoved(a, b));
    }

    f32 SkyFadeSteps(const SkyLook& a, const SkyLook& b)
    {
        return std::max(SkyLightDifference(a, b), std::min(MostMoved(a, b), 1.0f / kNoticeableLight));
    }

    SkyPaintPlan::Step SkyPaintPlan::Advance(f32 behind, f32 perFrame)
    {
        Step step;
        if (m_NextFace == 0)
        {
            if (!(behind >= 1.0f)) // also for a difference that is not a number
                return step;
            step.Starts = true;
        }
        // Two steps behind, the sky has run away from the plan: catch up at once.
        const f32 share = behind >= 2.0f ? 1.0f : std::clamp(std::isfinite(perFrame) ? perFrame : 1.0f, 0.0f, 1.0f);
        const u32 wanted = std::max(static_cast<u32>(std::ceil(share * static_cast<f32>(kFaces))), 1u);
        step.FirstFace = m_NextFace;
        step.FaceCount = std::min(wanted, kFaces - m_NextFace);
        m_NextFace += step.FaceCount;
        if (m_NextFace == kFaces)
        {
            step.Completes = true;
            m_NextFace = 0;
        }
        return step;
    }
} // namespace OloEngine
