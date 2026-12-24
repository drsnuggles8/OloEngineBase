#pragma once

// The resort's reputation in a lab report (#1860): the figures CP4 compares, and
// two checks against numbers the reputation never saw.

#include <nlohmann/json_fwd.hpp>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::ReputationAudit
{
    // Fills metrics["reputation"] and the invariants reputation_days (every closed
    // business day's visitors are in the day log, once) and reputation_explained
    // (the causes add up to what the rating lacks). Does nothing in a world without
    // reputation.
    void Inspect(const OloEngine::Scene& scene, nlohmann::json& metrics, nlohmann::json& invariants);
} // namespace Kestrel::ReputationAudit
