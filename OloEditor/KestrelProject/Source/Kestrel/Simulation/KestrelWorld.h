#pragma once

// How a KESTREL world begins, and what trace recording and replay read from it
// (issue #1849, GameWorld.h).
//
// NewWorld is the ONE way starting state is built: the editor's Play, a new game
// in OloRuntime or OloServer, and every fixture (after which the fixture adds only
// its own content: probes, a network, a site). It reads the authored scene and the
// parameters, and creates what the scene does not author, on fixed entity ids:
//
//   1. the simulation component on kSimulationEntityId; a given seed (the
//      fixture's) replaces the authored WorldSeed, which stands without one;
//   2. the clock beside it (data "clock_rate", "clock_start_month", "clock_start_year" override the
//      authored pacing and calendar start);
//   3. the ledger beside it, with the opening book at the clock's start month:
//      data "opening_capital_minor", or else the authored site's OpeningCapital;
//   4. the research, lifts and ski school records, empty, and with data "reputation": 1
//      or "patrol": 1 the resort's reputation or ski patrol, which are off otherwise.
//
// The authored site's ground is read by the module's StartWorld, which the
// runtime start calls right after.
//
// The replay hooks key everything by the clock's simulated second, and drive the
// clock through its KestrelClockRate drive fields.

#include "Kestrel/Lifts/KestrelLifts.h"

#include "OloEngine/Core/Base.h"
#include "OloEngine/Project/GameModule/GameWorld.h"

#include <optional>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Construction
{
    struct Record;
}

namespace Kestrel::World
{
    // A recorder's periodic checkpoints: one simulated day apart.
    inline constexpr u64 kCheckpointInterval = 86'400;

    // Throws std::invalid_argument for a malformed data value.
    void NewWorld(OloEngine::Scene& scene, const OloEngine::GameNewWorldParams& params);

    // Whether guests get to a valley lift or piste and back down again (First Descent).
    // The values are Construction_GetOperation's result.
    enum class Link : u32
    {
        Connected,
        Missing,  // no way down leads back to the bottom station, built or not
        NoAccess, // the bottom station is out of reach of the base area
        Closed,   // there is a way, and part of it is closed
        Count
    };

    struct ReturnStatus
    {
        Link State = Link::Missing;
        Lifts::StopCause Cause = Lifts::StopCause::None; // of the lift it goes through

        // For equal routes prefer a running lift. Otherwise its stopped
        // neighbour's cause can hide the closure of their shared piste.
        [[nodiscard]] constexpr bool BetterThan(ReturnStatus other) const
        {
            if (State == other.State)
                return Cause == Lifts::StopCause::None && other.Cause != Lifts::StopCause::None;
            if (State == Link::Connected || other.State == Link::Missing)
                return true;
            return State == Link::Closed && other.State == Link::NoAccess;
        }
    };

    // The return of a present lift or named piste, its lift read at `at`. Empty for any
    // other record, and in a world other than the valley, which has no base area.
    [[nodiscard]] std::optional<ReturnStatus> ReturnOf(const OloEngine::Scene& scene, const Construction::Record& record, u64 at);

    // Registers NewWorld and the replay hooks.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::World
