#include "OloEnginePCH.h"
#include "AmbientField.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>

namespace OloEngine::Audio
{
    AmbientField::AmbientField(const AmbientListener& listener, const AmbientFalloff& falloff)
        : m_Listener(listener), m_Falloff(falloff)
    {
        m_Falloff.ReferenceMetres = std::max(m_Falloff.ReferenceMetres, 0.1f);
        m_Falloff.FullStrength = std::max(m_Falloff.FullStrength, 1e-3f);

        glm::vec3 right = glm::cross(listener.Forward, listener.Up);
        // Up along Forward says nothing. Straight up or down, +X is the right, as in the
        // spatializer; otherwise the world's up decides.
        if (!(glm::length(right) > 1e-4f))
        {
            constexpr glm::vec3 kRight(1.0f, 0.0f, 0.0f);
            right = std::abs(listener.Forward.y) < 0.9f ? glm::cross(listener.Forward, glm::vec3(0.0f, 1.0f, 0.0f))
                                                        : kRight - listener.Forward * glm::dot(kRight, listener.Forward);
        }
        if (const f32 length = glm::length(right); std::isfinite(length) && length > 1e-4f)
        {
            m_Right = right / length;
            m_Up = glm::cross(m_Right, listener.Forward);
        }
    }

    f32 AmbientField::Add(const glm::vec3& position, const f32 strength)
    {
        const glm::vec3 offset = position - m_Listener.Position;
        const f32 distance = glm::length(offset);
        if (!std::isfinite(distance) || !std::isfinite(strength) || strength <= 0.0f)
            return 0.0f;

        const f32 reference = m_Falloff.ReferenceMetres;
        const f32 ratio = reference / std::max(distance, reference);
        // 10^(-dB / 10), as a power of e.
        const f32 air = std::exp(-0.23025851f * m_Falloff.AbsorptionDbPerKm * 0.001f * distance);
        const f32 power = strength * ratio * ratio * air;
        m_Power += power;

        // An emitter inside the reference distance surrounds the listener, so it pulls
        // the direction less the closer it gets: flying over one never flips the side.
        const glm::vec3 pull = offset * (power / std::max(distance, reference));
        m_Direction += glm::vec3(glm::dot(pull, m_Right), glm::dot(pull, m_Up), -glm::dot(pull, m_Listener.Forward));
        return power;
    }

    BedMix AmbientField::Resolve() const
    {
        BedMix mix;
        if (m_Power <= 0.0f || !std::isfinite(m_Power))
            return mix;
        // Amplitude is the root of power for a thin crowd and levels off at 1 for a full one.
        const f32 filled = m_Power / m_Falloff.FullStrength;
        mix.Level = std::sqrt(filled / std::sqrt(1.0f + filled * filled));
        const f32 length = glm::length(m_Direction);
        if (std::isfinite(length) && length > 1e-6f * m_Power)
        {
            mix.Direction = m_Direction / length;
            mix.Focus = std::min(length / m_Power, 1.0f);
        }
        return mix;
    }
} // namespace OloEngine::Audio
