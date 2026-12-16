#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cmath>

namespace OloEngine::Tests
{
    // #1757 can replay the same cuts and bidirectional logarithmic zoom.
    // Pitch and yaw use EditorCamera::SetPose's convention, in degrees here.
    struct StrategyPose
    {
        const char* Name;
        glm::vec3 Eye;
        float Yaw;
        float Pitch;
    };

    inline constexpr std::array kStrategyPoses{
        StrategyPose{ "Station", { 0, 644.30f, 25 }, 0, 60 },
        StrategyPose{ "Slope", { 0, 818.01f, 125 }, 0, 60 },
        StrategyPose{ "Valley", { 0, 1467.53f, 500 }, 0, 60 },
        StrategyPose{ "Ridge", { 0, 2601, -3464.10f }, 180, 30 },
        StrategyPose{ "Massif", { 0, 8566.75f, 739.96f }, 0, 84.693f },
        StrategyPose{ "Close", { 50, 650, 0 }, 0, 12 }
    };

    template<typename Visit>
    void ReplayStrategyCuts(Visit visit)
    {
        for (const auto i : { 4, 5, 3, 0, 2, 1, 4, 0 })
            visit(kStrategyPoses[i]);
        for (int i = 0; i <= 64; ++i)
        {
            const float t = static_cast<float>(32 - std::abs(32 - i)) / 32.0f;
            const float distance = 50.0f * std::pow(160.0f, t);
            const float pitch = 60.0f + 24.693f * t;
            visit(StrategyPose{ "Zoom", { 0, 601.0f + distance * std::sin(glm::radians(pitch)), distance * std::cos(glm::radians(pitch)) }, 0, pitch });
        }
    }
} // namespace OloEngine::Tests
