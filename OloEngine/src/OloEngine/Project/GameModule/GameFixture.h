#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <optional>
#include <span>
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
        // Populate a fresh scene. Owns the fixture and configuration data schemas.
        // Reject unsupported input with std::invalid_argument.
        std::function<void(Scene&, const nlohmann::json& fixture, const nlohmann::json& config, u64 seed)> Prepare;
        std::function<GameFixtureWork(const Scene&)> ReadWork;
        // Diagnostics after stepping. Each invariant maps its name to true on
        // success, a nonempty diagnostic string on failure, or null when unevaluated.
        std::function<void(const Scene&, nlohmann::json& metrics, nlohmann::json& invariants)> Inspect;
        // Optional per-step observations for fixtures that measure a time series.
        std::function<void(const Scene&, const nlohmann::json& fixture, nlohmann::json& metrics)> Observe;
    };

    // A nonempty comma-separated list of unsigned decimal seeds. Repetitions are
    // allowed to make same-process determinism checks reproducible.
    [[nodiscard]] TArray<u64> ParseGameFixtureSeeds(std::string_view input);

    // Runs the Cartesian product of seeds and configurations in a headless
    // Application with the fixture's game module active. A fresh scene and its
    // normal runtime lifecycle belong to every sample.
    [[nodiscard]] nlohmann::json RunGameFixtureBatch(const nlohmann::json& fixture, const nlohmann::json& config,
                                                     std::span<const u64> seeds);
} // namespace OloEngine
