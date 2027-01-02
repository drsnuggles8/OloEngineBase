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
//      authored pacing and calendar start; a month or year moves the authored day);
//   3. the ledger beside it, with the opening book at the clock's start month:
//      data "opening_capital_minor", or else the authored site's OpeningCapital;
//   4. the research, lifts and ski school records, empty, and with data "reputation": 1
//      or "patrol": 1 the resort's reputation or ski patrol, which are off otherwise
//      (OpenResort switches both on for a player's new game).
//   5. how the ground looks on the first day (data "snow_from_month", 0 to 12,
//      overrides the authored KestrelWeatherComponent::SnowFromMonth): 0 for bare
//      ground, or the month whose first the weather and the snow are simulated from.
//
// The authored site's ground is read, and that weather simulated, by the module's
// StartWorld, which the runtime start calls right after.
//
// The start scene authors the game a player starts: 1 November 1950 after a
// simulated October (#2169). A fixture, a trace or a lab that plays another day
// states it in its data, so it keeps that day whatever the game's start is.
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

    // The start scene in the middle of the winter instead: 1 January 1950, with the
    // snow that fell since October. The First Descent lab and the benchmark's start
    // view open with it.
    [[nodiscard]] nlohmann::json MidwinterStart();

    // Throws std::invalid_argument for a malformed data value.
    void NewWorld(OloEngine::Scene& scene, const OloEngine::GameNewWorldParams& params);

    // Whether guests get to a valley lift or piste and back down again (First Descent).
    // The values are Construction_GetOperation's result.
    enum class Link : u32
    {
        Connected,
        Missing,  // no way down leads back to the bottom station, built or not
        NoAccess, // the bottom station is too far to walk to from the coach stop
        Closed,   // there is a way, and part of it is closed
        Count
    };

    struct ReturnStatus
    {
        Link State = Link::Missing;
        Lifts::StopCause Cause = Lifts::StopCause::None; // of the lift it goes through
        bool LacksSnow = false;                          // Closed, and only for want of snow (#2169)
        bool TooDeep = false;                            // Closed, and only by the loose snow on a way on foot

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
    // other record, and in a world other than the valley, which has no coach stop.
    [[nodiscard]] std::optional<ReturnStatus> ReturnOf(const OloEngine::Scene& scene, const Construction::Record& record, u64 at);
    // Presentation-only lift test progress in [0, 1] for a lift in TestRun (0 if not found).
    [[nodiscard]] f32 TestProgress(const OloEngine::Scene& scene, u64 recordId);
    // What a player's new game has beyond NewWorld (owner, 2026-12-23): reputation (#1860) and a
    // ski patrol with the automatic crew (#1857). The launcher calls it once on the started
    // world, before its clock moves. The labs on the same scene, and saves, stay as they are.
    void OpenResort(OloEngine::Scene& scene);
    // Whether the world has both: the menu's round trip checks it on every new game.
    [[nodiscard]] bool IsOpenResort(const OloEngine::Scene& scene);

    // Registers NewWorld and the replay hooks.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::World
