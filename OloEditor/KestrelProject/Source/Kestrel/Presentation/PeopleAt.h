#pragma once

// Who somebody on the mountain is and what they are doing, for the pointer (issue #2284).
// The owner saw a patroller standing by at the top of a lift and took them for a guest who was
// stuck: whoever stands about for a reason has to say it. Presentation only: it reads the crowd as
// it is drawn and the simulation's records, and writes nothing. The panel a click opens is #1943's.

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <optional>
#include <string>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::PeopleAt
{
    // Nobody farther from the eye than this is named: beyond it they are a few pixels, and
    // the pointer means the lift or the run.
    inline constexpr f32 kFarthestMetres = 250.0f;

    struct Hit
    {
        u64 Member = 0; // the crowd's StableID (GuestCrowd::Members)
        f32 Distance = 0.0f;
    };

    // The nearest person drawn along a ray, before `farthest` metres. Absolute metres, `direction` of length 1.
    [[nodiscard]] std::optional<Hit> Along(const OloEngine::Scene& scene, const glm::vec3& origin, const glm::vec3& direction, f32 farthest);

    // Two lines: who it is, and what they are doing or waiting for. Empty for somebody who is gone.
    [[nodiscard]] std::string Describe(const OloEngine::Scene& scene, u64 member);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PeopleAt
