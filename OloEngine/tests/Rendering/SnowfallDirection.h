#pragma once

// Which way the particles of the snowfall go over the picture, read from the buffers that are drawn.

#include "OloEngine/Particle/GPUParticleData.h"
#include "OloEngine/Particle/GPUParticleSystem.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Precipitation/PrecipitationView.h"
#include "OloEngine/Renderer/StorageBuffer.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace OloEngine::Tests
{
    struct SnowfallReading
    {
        PrecipitationView View;
        f32 Aspect = 1.0f;
        std::vector<GPUParticle> Flakes; // near field, then far field; a slot keeps its place

        [[nodiscard]] static SnowfallReading Take(const PrecipitationView& view, const f32 aspect)
        {
            SnowfallReading reading{ view, aspect, {} };
            for (const auto* layer : { PrecipitationSystem::GetNearField(), PrecipitationSystem::GetFarField() })
            {
                const sizet first = reading.Flakes.size();
                reading.Flakes.resize(first + layer->GetMaxParticles());
                layer->GetParticleSSBO()->GetData(reading.Flakes.data() + first, static_cast<u32>(layer->GetMaxParticles() * sizeof(GPUParticle)), 0);
            }
            return reading;
        }

        // In half heights of the picture from its middle, x right and y up, and the depth in metres.
        [[nodiscard]] std::optional<glm::vec3> OnScreen(const GPUParticle& flake) const
        {
            if (flake.Misc.z < 0.5f)
                return std::nullopt;
            const glm::vec3 from = glm::vec3(flake.PositionLifetime) - View.Position;
            const f32 depth = glm::dot(from, View.Forward);
            if (depth < 1.0f)
                return std::nullopt;
            const glm::vec3 at(glm::dot(from, View.Right) / (depth * View.TanHalfFov), glm::dot(from, View.Up) / (depth * View.TanHalfFov), depth);
            return std::abs(at.y) <= 1.0f && std::abs(at.x) <= Aspect ? std::optional(at) : std::nullopt;
        }
    };

    struct SnowfallWay
    {
        glm::vec3 From{}; // SnowfallReading::OnScreen
        glm::vec3 To{};
        f32 Size = 0.0f; // metres
    };

    // The way of each flake that is in the picture in both readings.
    inline std::vector<SnowfallWay> SnowfallWays(const SnowfallReading& before, const SnowfallReading& now)
    {
        std::vector<SnowfallWay> ways;
        for (sizet i = 0; i < std::min(before.Flakes.size(), now.Flakes.size()); ++i)
        {
            const auto& was = before.Flakes[i];
            const auto& is = now.Flakes[i];
            // Another flake in the same place has a life of its own.
            if (was.VelocityMaxLifetime.w != is.VelocityMaxLifetime.w || is.PositionLifetime.w > was.PositionLifetime.w)
                continue;
            const auto from = before.OnScreen(was);
            const auto to = now.OnScreen(is);
            if (from && to)
                ways.push_back({ *from, *to, is.InitialVelocitySize.w });
        }
        return ways;
    }

    struct SnowfallDirection
    {
        u32 Seen = 0;
        u32 Rising = 0;
        f32 Highest = 0.0f; // the farthest way up, in half heights of the picture

        // `least`: a way up that counts, in half heights.
        void Count(const std::vector<SnowfallWay>& ways, const f32 least = 2e-4f)
        {
            for (const auto& way : ways)
            {
                const f32 up = way.To.y - way.From.y;
                ++Seen;
                Rising += up > least ? 1u : 0u;
                Highest = std::max(Highest, up);
            }
        }
    };
} // namespace OloEngine::Tests
