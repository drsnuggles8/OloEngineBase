#pragma once

// KESTREL's canonical state digest (issue #1841): one 64-bit value per scene
// state, equal for equal authoritative simulation state. Every determinism,
// replay, save and invariance test compares states through it.
//
// The definition (what is covered, in which order, how floats are written, which
// hash, and what equality promises) is written down in
// OloEditor/KestrelProject/docs/validation/deterministic-core.md#the-state-digest.
// This file implements that text; a change to either changes both and bumps
// kVersion.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#include <span>
#include <vector>
#include <string_view>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::StateDigest
{
    inline constexpr std::string_view kScheme = "kestrel-state";
    inline constexpr u32 kVersion = 37; // 13: Kestrel.Lifts (#1743); 14: generic construction records, ledger asset ids (#1990); 15: Kestrel.Guests (#1745); 16: snowpack, 17: wind and drainage history (#1737); 18: guest experience (#1746); 19: a lift's engineered supports (#1741); 20: trail authoring (#1742); 21: Kestrel.Economy (#1751); 22: operator contracts and payroll (#1750); 23: snow operations (#1738); 24: market size and business days (#1866); 25: boarding by the second, and the missed seat (#2191); 26: Kestrel.Patrol (#1857), Kestrel.Reputation (#1860) and Kestrel.SkiSchool (#1859); 27: level pads (#2157); 28: each run's snow (#2169); 29: guests' way in and out (#2209); 31: guests' breaks and word of mouth (#2293); 32: seats in restaurants and huts (#2318); 33: a lift's speed in wind, and when its riders got on (#1864); 34: a guest's strength (#2358); 35: a hut's extension, what each kitchen served and how often guests came to a stop (#2318); 37: the pistes' opening hours (#2294), 36 is another branch's; 37: the pistes' opening hours (#2294), 36 is another branch's

    // The digest of the scene's KESTREL state. Reads only; any thread that may
    // read the registry (the game thread, or a marshaled read).
    [[nodiscard]] OloEngine::GameStateDigest Compute(const OloEngine::Scene& scene);

    // The digest's parts for a mismatch report (issue #1849): one hash per
    // section, in section order, then one per RNG domain ("rng:<domain name>").
    // Two states with equal digests have equal parts; the parts that differ name
    // the subsystem or random stream that diverged.
    [[nodiscard]] std::vector<OloEngine::GameStateDigestPart> ComputeParts(const OloEngine::Scene& scene);

    // How each module component stands toward the digest: covered by a section,
    // or excluded with the reason. Every component the module registers must
    // appear here (KestrelStateDigestTest checks it), so a new component cannot
    // silently stay out of the digest.
    struct ComponentCoverage
    {
        std::string_view Component;
        std::string_view Section;         // empty when excluded
        std::string_view ExclusionReason; // empty when covered
    };
    [[nodiscard]] std::span<const ComponentCoverage> GetComponentCoverage();

    // The sections, in the order they are digested (sorted by name).
    [[nodiscard]] std::span<const std::string_view> GetSectionOrder();

    // Registers Compute as the module's state digest.
    void RegisterStateDigest(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::StateDigest
