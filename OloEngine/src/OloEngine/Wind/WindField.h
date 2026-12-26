#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/PostProcessSettings.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace OloEngine
{
    // The wind at one instant, as a value (issue #2094). Trees, particles and
    // anything a game sways all evaluate THIS formula on the same clock, so a
    // gust reaches them together. Scene::GetWindField() is the field the scene
    // is drawn with. GLSL twin: include/WindField.glsl.
    //
    // A gust is a front that travels downwind: its phase falls along Direction
    // and rises with Time.
    struct WindField
    {
        // Radians per metre along the wind: one gust every 126 m. Mirrors
        // OLO_GUST_WAVE_NUMBER in include/WindField.glsl.
        static constexpr f32 kGustWaveNumber = 0.05f;

        glm::vec3 Direction{ 1.0f, 0.0f, 0.0f }; // unit length
        f32 Speed = 0.0f;                        // sustained, m/s; 0 while the wind is off
        f32 GustStrength = 0.0f;                 // a gust peaks at Speed * (1 + GustStrength)
        f32 GustFrequency = 0.0f;                // Hz
        f32 Time = 0.0f;                         // the scene's animation clock, seconds
        // Where the scene's world origin lies in the caller's coordinates. Zero
        // for world positions; Scene::RebasedToAbsolute(vec3(0)) for a caller
        // that keeps absolute ones.
        glm::vec3 Origin{ 0.0f };

        [[nodiscard]] static WindField From(const WindSettings& settings, f32 time)
        {
            WindField field;
            if (glm::dot(settings.Direction, settings.Direction) >= 1e-8f)
                field.Direction = glm::normalize(settings.Direction);
            field.Speed = settings.Enabled ? settings.Speed : 0.0f;
            field.GustStrength = settings.GustStrength;
            field.GustFrequency = settings.GustFrequency;
            field.Time = time;
            return field;
        }

        // A strength above 1 is a lull between gusts, never a reversed wind.
        [[nodiscard]] glm::vec3 VelocityAt(const glm::vec3& position) const
        {
            const f32 phase = Time * GustFrequency * 2.0f * std::numbers::pi_v<f32> -
                              glm::dot(position - Origin, Direction) * kGustWaveNumber;
            return Direction * (Speed * std::max(1.0f + GustStrength * std::sin(phase), 0.0f));
        }

        // The strongest wind the field reaches anywhere, m/s.
        [[nodiscard]] f32 PeakSpeed() const
        {
            return Speed * (1.0f + std::abs(GustStrength));
        }

        // The gust frequency at which the front travels at `speed` m/s.
        [[nodiscard]] static f32 FrequencyForFrontSpeed(f32 speed)
        {
            return speed * kGustWaveNumber / (2.0f * std::numbers::pi_v<f32>);
        }
    };
} // namespace OloEngine
