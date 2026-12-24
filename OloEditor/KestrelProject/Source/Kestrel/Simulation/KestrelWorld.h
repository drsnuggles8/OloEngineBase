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
//      or "patrol": 1 the resort's reputation or ski patrol, which are off otherwise
//      (OpenResort switches both on for a player's new game).
//
// The authored site's ground is read by the module's StartWorld, which the
// runtime start calls right after.
//
// The replay hooks key everything by the clock's simulated second, and drive the
// clock through its KestrelClockRate drive fields.

#include "OloEngine/Core/Base.h"
#include "OloEngine/Project/GameModule/GameWorld.h"

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::World
{
    // A recorder's periodic checkpoints: one simulated day apart.
    inline constexpr u64 kCheckpointInterval = 86'400;

    // Throws std::invalid_argument for a malformed data value.
    void NewWorld(OloEngine::Scene& scene, const OloEngine::GameNewWorldParams& params);

    // What a player's new game has beyond NewWorld (owner, 2026-12-23): reputation (#1860) and a
    // ski patrol with the automatic crew (#1857). The launcher calls it once on the started
    // world, before its clock moves. The labs on the same scene, and saves, stay as they are.
    void OpenResort(OloEngine::Scene& scene);
    // Whether the world has both: the menu's round trip checks it on every new game.
    [[nodiscard]] bool IsOpenResort(const OloEngine::Scene& scene);

    // Registers NewWorld and the replay hooks.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::World
