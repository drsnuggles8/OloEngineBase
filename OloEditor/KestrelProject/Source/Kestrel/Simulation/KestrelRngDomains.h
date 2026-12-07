#pragma once

// KESTREL's random-number domains (issue #1841, AUD-03): one independent
// generator per subsystem, so a draw added to one subsystem never shifts the
// numbers another subsystem sees. Each domain's sequence is a function of the
// world seed and the domain's NAME only, never of its position in this table or
// of any other domain's draws.
//
// Adding a domain: append an enumerator before Count and its name to
// kRngDomainNames. Existing domains' sequences, saves and digests are unaffected
// by the new entry except that the digest covers it (a new digest version).
// Renaming a domain changes its sequence: treat it as a new domain.

#include "Kestrel/Simulation/KestrelRng.h"

#include "OloEngine/Core/Base.h"

#include <array>
#include <string_view>
#include <vector>

namespace Kestrel
{
    enum class RngDomain : u8
    {
        Weather, // weather and snowfall
        Snow,    // snowpack, grooming and snowmaking outcomes
        Guests,  // arrivals, preferences and choices of skiers and visitors
        Lifts,   // lift breakdowns and operations
        Economy, // prices, demand shocks and finance
        Events,  // scenario and world events
        Count
    };

    inline constexpr sizet kRngDomainCount = static_cast<sizet>(RngDomain::Count);

    // The stable names. A domain's stream id is the FNV-1a-64 hash of its name.
    inline constexpr std::array<std::string_view, kRngDomainCount> kRngDomainNames = {
        "Kestrel.Weather",
        "Kestrel.Snow",
        "Kestrel.Guests",
        "Kestrel.Lifts",
        "Kestrel.Economy",
        "Kestrel.Events",
    };

    [[nodiscard]] constexpr std::string_view RngDomainName(RngDomain domain) noexcept
    {
        return kRngDomainNames[static_cast<sizet>(domain)];
    }

    // Every domain mask bit that names a domain. Bit i is RngDomain(i).
    inline constexpr u32 kAllRngDomainsMask = (1u << kRngDomainCount) - 1u;
    static_assert(kRngDomainCount <= 32, "a reseed command's domain mask is 32 bits");

    [[nodiscard]] constexpr u32 RngDomainBit(RngDomain domain) noexcept
    {
        return 1u << static_cast<u32>(domain);
    }

    // The generators of every domain, in table order. One named type, so the
    // component that holds it has one member per concept.
    struct KestrelRngDomainSet
    {
        std::array<KestrelRng, kRngDomainCount> Domains{};

        [[nodiscard]] KestrelRng& operator[](RngDomain domain) noexcept
        {
            return Domains[static_cast<sizet>(domain)];
        }
        [[nodiscard]] const KestrelRng& operator[](RngDomain domain) const noexcept
        {
            return Domains[static_cast<sizet>(domain)];
        }
        [[nodiscard]] bool operator==(const KestrelRngDomainSet&) const = default;
    };

    // One explicit reseed of future uncertainty (the Kestrel.ReseedFutureUncertainty
    // command): diagnostic lineage, not gameplay state. It is saved with the game so
    // a later reader can tell a save's randomness was reseeded, and when; it is not
    // in the state digest, because the domains it reseeded are.
    struct KestrelRngReseedRecord
    {
        // The simulated second the command applied at (the KESTREL clock's Now), not
        // the engine's step count: the same reseed at the same simulated instant
        // records the same second at every speed and frame rate.
        u64 SimulatedSecond = 0;
        u64 NewSeed = 0;
        u32 DomainMask = 0;
        u32 Reserved = 0;

        [[nodiscard]] bool operator==(const KestrelRngReseedRecord&) const = default;
    };

    struct KestrelRngLineage
    {
        // The most recent reseeds, oldest first, at most
        // Simulation::kMaxLineageRecords of them.
        std::vector<KestrelRngReseedRecord> Reseeds;
        // Reseeds older than those, dropped to keep a save loadable. Counted, so
        // the lineage still says how many reseeds the world has had.
        u64 DroppedReseeds = 0;

        [[nodiscard]] bool operator==(const KestrelRngLineage&) const = default;
    };
} // namespace Kestrel
