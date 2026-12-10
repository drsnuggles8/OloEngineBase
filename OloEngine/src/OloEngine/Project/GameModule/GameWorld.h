#pragma once

// How a game module starts a world and lets a host drive its simulated time
// (issue #1849). Two hooks, both optional, both registered in RegisterGameModule:
//
//   NewWorld   builds the module's starting state in a fresh scene: the one way a
//              world begins, whether the editor presses Play, OloRuntime starts a
//              new game, or the fixture runner prepares a sample. The host calls it
//              once per scene (Scene::PrepareNewGameWorld) before the runtime
//              starts. It reads the authored scene and `params`, and is the only
//              place starting state is created.
//
//   Replay     what a trace recorder and the replay driver (GameTrace.h) need from
//              the module: its simulated instant, a way to cap and pace its clock,
//              and the descriptions a trace carries.
//
// Everything a module puts behind these hooks is its own (ADR 0027); the engine
// only calls them.

#include "OloEngine/Core/Base.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace OloEngine
{
    class Scene;

    struct GameNewWorldParams
    {
        // The world seed. Empty: the module uses the seed the scene authors.
        std::optional<u64> Seed;
        // Module-defined starting parameters (the fixture's `data`); an empty
        // object for a world started from the scene alone.
        nlohmann::json Data = nlohmann::json::object();
    };

    using GameNewWorldFn = std::function<void(Scene&, const GameNewWorldParams&)>;

    // How the module's clock runs while a host drives it.
    enum class GameReplayPace : u8
    {
        // The module's own pacing: whatever its speed and real time say.
        Own,
        // As fast as the module's own saturation guards allow.
        AsFastAsPossible,
        // The module's pacing level `Level` (a speed), whatever the world's speed is.
        Level,
    };

    struct GameReplayDrive
    {
        // Never advance past this simulated instant. Empty: no cap.
        std::optional<u64> Limit;
        GameReplayPace Pace = GameReplayPace::Own;
        u32 Level = 0;

        [[nodiscard]] bool IsDefault() const
        {
            return !Limit && Pace == GameReplayPace::Own;
        }
    };

    // One named part of the state digest: a section, or one random stream. A
    // mismatch report names the parts that differ, so it can say which subsystem
    // or RNG domain diverged.
    struct GameStateDigestPart
    {
        std::string Name;
        u64 Value = 0;

        [[nodiscard]] bool operator==(const GameStateDigestPart&) const = default;
    };

    struct GameReplayHooks
    {
        // Required. The module's simulated instant, in its own units, never
        // decreasing within a world. Trace commands and checkpoints are keyed by it
        // (D-4): never by engine step.
        std::function<u64(const Scene&)> Instant;
        // Optional. Where the world is WITHIN its instant, when the module's state
        // can change there without time moving: rises as the module processes the
        // instant (KESTREL: 0 before its world's first instant is delivered, 1
        // after). Commands and checkpoints are keyed by (Instant, Phase), so a
        // command applied before or after that processing replays in the same
        // order. Absent: always 0.
        std::function<u32(const Scene&)> Phase;
        // Required. Applies a drive to the scene's clock until the next call; the
        // default drive restores normal play. However a drive paces the clock, the
        // state at an instant must not change: that is what the invariance suite
        // checks.
        std::function<void(Scene&, const GameReplayDrive&)> SetDrive;
        // The instants between a recorder's periodic checkpoints (one simulated day,
        // say). 0: only the start and the end.
        u64 CheckpointInterval = 0;
        // The highest GameReplayPace::Level the drive accepts (levels run from 1).
        // 0: the module has no pacing levels.
        u32 MaxPaceLevel = 0;
        // Optional descriptions a trace and a fixture report carry: the clock's
        // pacing configuration, and the world's seeds and RNG state.
        std::function<nlohmann::json(const Scene&)> DescribePacing;
        std::function<nlohmann::json(const Scene&)> DescribeSeeds;
        // Optional. The digest's parts, for mismatch reports. std::vector: the
        // parts hold std::string, which TArray's bitwise relocation does not
        // survive (docs/agent-rules/engine-owned-containers.md).
        std::function<std::vector<GameStateDigestPart>(const Scene&)> DigestParts;

        [[nodiscard]] bool IsComplete() const
        {
            return Instant && SetDrive;
        }
    };
} // namespace OloEngine
