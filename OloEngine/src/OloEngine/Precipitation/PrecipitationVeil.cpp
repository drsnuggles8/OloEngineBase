#include "OloEnginePCH.h"
#include "OloEngine/Precipitation/PrecipitationVeil.h"
#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Renderer/PostProcessSettings.h"

#include <algorithm>
#include <cmath>

namespace OloEngine
{
    namespace
    {
        // Metres a second a bank of haze crosses the land: in a calm it still comes and goes.
        constexpr f32 kSlowestBank = 8.0f;
        constexpr f32 kFastestBank = 25.0f;

        [[nodiscard]] f32 Finite(const f32 value, const f32 low, const f32 high)
        {
            return std::isfinite(value) ? std::clamp(value, low, high) : low;
        }

        // Into [0, period).
        [[nodiscard]] f32 Wrap(const f32 value, const f32 period)
        {
            const f32 wrapped = value - period * std::floor(value / period);
            return std::isfinite(wrapped) && wrapped < period ? wrapped : 0.0f;
        }
    } // namespace

    f32 PrecipitationVeil::StormShare(const f32 intensity)
    {
        constexpr f32 kFrom = 0.25f;
        const f32 t = Finite((intensity - kFrom) / (1.0f - kFrom), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    f32 PrecipitationVeil::StormAlone(const f32 share)
    {
        constexpr f32 kFrom = 0.3f; // over StormShare(0.5)
        const f32 t = Finite((share - kFrom) / (1.0f - kFrom), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    void PrecipitationVeil::Update(const PrecipitationSettings& settings, const PrecipitationView& before, const PrecipitationView& now, const Moment& moment)
    {
        const f32 seconds = Finite(moment.Seconds, 0.0f, 1.0f);

        // Rain has no flakes to blur, and sleet half as many. Eased, so that a change of kind does not show.
        const f32 flakes = settings.Type == PrecipitationType::Snow ? 1.0f : settings.Type == PrecipitationType::Sleet ? 0.5f
                                                                                                                       : 0.0f;
        const f32 strength = flakes * StormShare(moment.Intensity);
        if (moment.AtOnce)
            m_Strength = strength;
        else if (!moment.Standing)
            m_Strength += (strength - m_Strength) * Finite(settings.TransitionSpeed * seconds, 0.0f, 1.0f);
        if (strength <= 0.0f && m_Strength < 1e-3f)
            m_Strength = 0.0f;

        // The near sheet comes first: half of it hangs in a steady snowfall, which a few flakes would look like
        // otherwise. The far sheet is the storm's, a steady snowfall has little of it, and the haze is the storm's alone:
        // the step from one to the other is seen at once.
        const f32 alone = StormAlone(m_Strength);
        const f32 veil = now.TanHalfFov > 0.0f ? Finite(settings.StormVeil, 0.0f, 1.0f) : 0.0f;
        m_Sheets.x = std::min(veil * (std::sqrt(m_Strength) + 0.4f * alone), 1.0f);
        m_Sheets.y = std::min(veil * (m_Strength * m_Strength + 0.4f * alone), 1.0f);
        m_Banks.w = Finite(settings.StormHaze, 0.0f, 10.0f) * alone;

        const f32 falling = moment.Standing ? 0.0f : seconds;
        // What stands before a camera that stands stays to the last bit: a rounding error a frame would stir it.
        const bool moved = before.Position != now.Position || before.Up != now.Up || before.Forward != now.Forward;
        if (now.TanHalfFov > 0.0f && (moved || falling > 0.0f || moment.AtOnce))
        {
            glm::vec3 velocity = PrecipitationEmitter::SteadyVelocity(settings, moment.WindDirection, moment.WindSpeed);
            glm::vec3 passed = before.Position - now.Position;
            glm::vec3 ahead = before.Forward;
            if (settings.FallsDownTheScreen)
            {
                velocity = KeepFallingOnScreen(velocity, now.LowerEdge(), now.UpperEdge());
                if (moved)
                {
                    const PrecipitationCarry carry = CarryWithCamera(before, now, seconds);
                    passed = carry.To - now.Position;
                    ahead = carry.Turn * ahead;
                }
            }
            if (falling > 0.0f || moment.AtOnce)
            {
                // The way the flakes go over the picture: a storm's are blurred along it. Eased, for the wind turns.
                constexpr f32 kMost = 1.1f;
                const f32 slant = alone * Finite(std::atan2(glm::dot(velocity, now.Right), std::max(-glm::dot(velocity, now.Up), 1e-3f)), -kMost, kMost);
                m_Banks.z += (slant - m_Banks.z) * (moment.AtOnce ? 1.0f : std::min(2.0f * falling, 1.0f));
            }
            for (glm::length_t sheet = 0; sheet < 2 && (moved || falling > 0.0f); ++sheet)
            {
                // Where a flake in the middle of the last picture is now, from the camera.
                const f32 distance = kSheetDistance[sheet];
                const glm::vec3 flake = passed + ahead * distance + velocity * falling;
                const f32 depth = glm::dot(flake, now.Forward);
                if (!(depth > 0.25f * distance))
                    continue; // another view altogether
                const glm::vec2 way = glm::vec2(glm::dot(flake, now.Right), glm::dot(flake, now.Up)) / (depth * now.TanHalfFov);
                const f32 period = kPeriod * CellSize(distance);
                m_Scroll[2 * sheet] = Wrap(m_Scroll[2 * sheet] + way.x, period);
                m_Scroll[2 * sheet + 1] = Wrap(m_Scroll[2 * sheet + 1] + way.y, period);
            }
        }

        const f32 blown = Finite(moment.WindSpeed, kSlowestBank, kFastestBank) * falling / kBankMetres;
        m_Banks.x = Wrap(m_Banks.x + moment.WindDirection.x * blown, kPeriod);
        m_Banks.y = Wrap(m_Banks.y + moment.WindDirection.z * blown, kPeriod);
    }
} // namespace OloEngine
