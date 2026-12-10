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
#include <string_view>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

namespace Kestrel::StateDigest
{
    inline constexpr std::string_view kScheme = "kestrel-state";
    inline constexpr u32 kVersion = 10;

    // The digest of the scene's KESTREL state. Reads only; any thread that may
    // read the registry (the game thread, or a marshaled read).
    [[nodiscard]] OloEngine::GameStateDigest Compute(const OloEngine::Scene& scene);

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
