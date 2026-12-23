#pragma once

// The first-business lab's audit (#1866): a finished run is checked against counts
// the ledger never saw. The business day log says how many passes and meals were
// sold; the ledger says how much money moved. Both were kept by different code, so
// their agreement is evidence and not an identity.

#include <nlohmann/json_fwd.hpp>

namespace OloEngine
{
    class Scene;
}

namespace Kestrel::BusinessAudit
{
    // After every engine step: the most guests out at once over the whole run.
    void Observe(const OloEngine::Scene& scene, nlohmann::json& metrics);

    // Fills metrics["business"] and the audit's invariants. `config` holds the
    // lab configuration (headless-fixture.md, First Business lab).
    void Inspect(const OloEngine::Scene& scene, const nlohmann::json& config, nlohmann::json& metrics, nlohmann::json& invariants);
} // namespace Kestrel::BusinessAudit
