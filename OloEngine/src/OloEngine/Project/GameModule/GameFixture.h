#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace OloEngine
{
    class Scene;

    // Cumulative counters in the module's own clock. Snapshot before and after
    // stepping so authored starting state is excluded from work performed.
    struct GameFixtureWork
    {
        std::optional<u64> SimulatedSeconds;
        std::optional<u64> SimulationTicks;
        std::optional<u64> EventsDelivered;
    };

    struct GameFixtureHooks
    {
        // Add the fixture's own content to a scene the module's NewWorld has
        // already prepared (GameWorld.h): the starting state itself is NewWorld's,
        // so a fixture and a new game begin the same way. Owns the fixture and
        // configuration data schemas. Reject unsupported input with
        // std::invalid_argument.
        std::function<void(Scene&, const nlohmann::json& fixture, const nlohmann::json& config, u64 seed)> Prepare;
        std::function<GameFixtureWork(const Scene&)> ReadWork;
        // Diagnostics after stepping, for the sample's fixture and configuration
        // data (so a check the fixture did not set up is not run). Each invariant
        // maps its name to true on success, a nonempty diagnostic string on
        // failure, or null when unevaluated.
        std::function<void(const Scene&, const nlohmann::json& fixture, const nlohmann::json& config, nlohmann::json& metrics,
                           nlohmann::json& invariants)>
            Inspect;
        // Optional per-step observations for fixtures that measure a time series.
        std::function<void(const Scene&, const nlohmann::json& fixture, nlohmann::json& metrics)> Observe;
    };

    // A nonempty comma-separated list of unsigned decimal seeds. Repetitions are
    // allowed to make same-process determinism checks reproducible.
    [[nodiscard]] TArray<u64> ParseGameFixtureSeeds(std::string_view input);

    // The fixture and configuration input schema this build reads (both
    // documents carry it). Version 1 had no commands or scene and is refused.
    inline constexpr u32 kGameFixtureInputSchemaVersion = 2;

    // One sample's scene, before its runtime starts: the fixture's scene file (or
    // an empty scene), the module's NewWorld with `seed` and the fixture's data,
    // then the fixture's Prepare. Rendering is off and content pinned. A trace
    // replay rebuilds a fixture's initial state with it. Throws on bad input.
    // `sceneYaml`, when given, is the scene the fixture names as a trace recorded
    // it (GameFixtureTraceInitial), loaded instead of today's file.
    [[nodiscard]] Ref<Scene> PrepareGameFixtureScene(const nlohmann::json& fixture, const nlohmann::json& configuration, u64 seed,
                                                     const std::string* sceneYaml = nullptr);

    // A trace's initial state for one fixture sample: the fixture, the
    // configuration entry, the seed, and the text of the scene the fixture names,
    // so a replay rebuilds the scene that was recorded.
    [[nodiscard]] nlohmann::json GameFixtureTraceInitial(const nlohmann::json& fixture, const nlohmann::json& configuration, u64 seed);

    struct GameFixtureRunOptions
    {
        // Put each run's command trace (GameTrace.h) in the report, under "trace".
        bool RecordTraces = false;
    };

    // Runs the Cartesian product of seeds and configurations in a headless
    // Application with the fixture's game module active. A fresh scene and its
    // normal runtime lifecycle belong to every sample.
    [[nodiscard]] nlohmann::json RunGameFixtureBatch(const nlohmann::json& fixture, const nlohmann::json& config,
                                                     std::span<const u64> seeds, const GameFixtureRunOptions& options = {});
} // namespace OloEngine
