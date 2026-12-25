#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/vec3.hpp>

namespace OloEngine::Audio
{
    /// What one ambience bed should sound like now. Feed it to AmbientBeds::SetTarget.
    struct BedMix
    {
        /// 0 silent .. 1 the bed's clip at its full level.
        f32 Level = 0.0f;
        /// Where it comes from, in listener space (+X right, +Y up, -Z ahead).
        glm::vec3 Direction{ 0.0f, 0.0f, -1.0f };
        /// 0 all around .. 1 a single point in that direction.
        f32 Focus = 0.0f;
    };

    /// The ears, in the same space as the emitters.
    struct AmbientListener
    {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
        glm::vec3 Up{ 0.0f, 1.0f, 0.0f };
    };

    struct AmbientFalloff
    {
        /// An emitter this close or closer is at full strength.
        f32 ReferenceMetres = 25.0f;
        /// What the air takes on top of the inverse-square law.
        f32 AbsorptionDbPerKm = 6.0f;
        /// The total strength at ReferenceMetres that fills the bed (0.84 of full level).
        f32 FullStrength = 40.0f;
    };

    /// Sums many equal small sounds (guests, sheaves, engines) into one bed (#1756).
    ///
    /// Unrelated sounds add in power, so the bed's power is the sum over all emitters of
    /// strength x (ReferenceMetres / distance)^2, less the air's absorption. A thousand
    /// guests cost a thousand additions and one voice. Strength is a count: one emitter of
    /// strength 200 is a queue of 200 people.
    class AmbientField
    {
      public:
        AmbientField(const AmbientListener& listener, const AmbientFalloff& falloff);

        /// Adds an emitter and returns the power it contributes at the listener. Not-finite
        /// or non-positive strengths contribute nothing.
        f32 Add(const glm::vec3& position, f32 strength);

        [[nodiscard]] f32 GetPower() const
        {
            return m_Power;
        }
        [[nodiscard]] BedMix Resolve() const;

      private:
        AmbientListener m_Listener;
        AmbientFalloff m_Falloff;
        glm::vec3 m_Right{ 1.0f, 0.0f, 0.0f };
        glm::vec3 m_Up{ 0.0f, 1.0f, 0.0f };
        f32 m_Power = 0.0f;
        glm::vec3 m_Direction{ 0.0f }; // power-weighted, listener space
    };
} // namespace OloEngine::Audio
