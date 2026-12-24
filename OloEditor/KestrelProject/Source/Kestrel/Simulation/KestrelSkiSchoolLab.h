#pragma once

// The ski school lab's measurements (issue #1859): who takes a lesson over a day at
// slice scale, what it costs and earns, and how the skill of the guests on the
// mountain moves. Read by the headless fixture (KestrelFixture.cpp); changes nothing.

#include <nlohmann/json_fwd.hpp>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::SkiSchoolLab
{
    // Called after every step: the guests' skill and the classes at each full hour.
    void Observe(const OloEngine::Scene& scene, nlohmann::json& metrics);
    // The day's uptake, money and skill gains, and the rules they must keep.
    void Inspect(const OloEngine::Scene& scene, const nlohmann::json& config, nlohmann::json& metrics, nlohmann::json& invariants);
} // namespace Kestrel::SkiSchoolLab
