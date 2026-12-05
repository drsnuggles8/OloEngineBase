#pragma once

#include "Kestrel/Simulation/KestrelRngDomains.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

namespace Kestrel
{
    // The world's simulation-wide state (issue #1841): the world seed and the
    // random-number domains every KESTREL system draws from. One per scene. A
    // scene file may author it (to choose the world seed); a scene that does not
    // gets one, with the default seed, at its first simulation step
    // (Kestrel.Simulation system, KestrelSimulation.h).
    //
    // The domain generators are authoritative state: copied into Play, saved and
    // restored by save-games, and covered by the state digest. Nothing but a
    // KESTREL system's draw and the Kestrel.ReseedFutureUncertainty command
    // changes them.
    struct KestrelSimulationComponent
    {
        // The seed every domain starts from. Authored in the scene file (the
        // inspector shows it read-only, as it does every u64); the provenance of
        // the world's randomness, unchanged by a later reseed.
        OLO_PROPERTY()
        u64 WorldSeed = 0x4B45535452454C31ull; // "KESTREL1"

        // Whether Rng holds the domains seeded from WorldSeed (or restored from a
        // save). False on a component freshly read from a scene file; the first
        // access seeds them.
        OLO_SERIALIZE(Skip)
        bool RngSeeded = false;

        // Whether the Kestrel.Simulation system has logged that the scene holds
        // more than one of these. Diagnostic; not saved, not digested.
        OLO_SERIALIZE(Skip)
        bool DuplicatesReported = false;

        // One generator per RngDomain. Runtime state; saved with a save-game.
        OLO_SERIALIZE(Skip)
        KestrelRngDomainSet Rng;

        // Every explicit reseed so far. Diagnostic; saved with a save-game.
        OLO_SERIALIZE(Skip)
        KestrelRngLineage Lineage;
    };
} // namespace Kestrel
