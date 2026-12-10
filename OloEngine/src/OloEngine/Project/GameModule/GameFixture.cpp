#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameFixture.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Memory/GenericPlatformMemory.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <system_error>

#if defined(OLO_PLATFORM_WINDOWS)
#include <Windows.h>
#elif defined(OLO_PLATFORM_LINUX)
#include <time.h>
#endif

namespace OloEngine
{
    namespace
    {
        using Json = nlohmann::json;
        using Clock = std::chrono::steady_clock;
        constexpr u32 kInputSchemaVersion = 1;
        constexpr u32 kReportSchemaVersion = 3;
        constexpr u64 kMaxSteps = 1'000'000;

        Json NumberOrNull(auto value)
        {
            return value > 0 ? Json(value) : Json(nullptr);
        }

        std::optional<f64> ProcessCpuSeconds()
        {
#if defined(OLO_PLATFORM_WINDOWS)
            FILETIME creation{}, exit{}, kernel{}, user{};
            if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
            {
                const auto ticks = [](FILETIME time)
                {
                    return (static_cast<u64>(time.dwHighDateTime) << 32u) | time.dwLowDateTime;
                };
                return static_cast<f64>(ticks(kernel) + ticks(user)) / 10'000'000.0;
            }
#elif defined(OLO_PLATFORM_LINUX)
            if (timespec time{}; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &time) == 0)
                return static_cast<f64>(time.tv_sec) + static_cast<f64>(time.tv_nsec) / 1'000'000'000.0;
#endif
            return std::nullopt;
        }

        Json Hardware()
        {
#if defined(OLO_PLATFORM_WINDOWS)
            const Json platform = "Windows";
#elif defined(OLO_PLATFORM_LINUX)
            const Json platform = "Linux";
#else
            const Json platform = nullptr;
#endif
            return { { "platform", platform },
                     { "logical_processors", NumberOrNull(std::thread::hardware_concurrency()) },
                     { "physical_memory_bytes", NumberOrNull(FPlatformMemory::GetConstants().TotalPhysical) } };
        }

        Json CounterDelta(std::optional<u64> before, std::optional<u64> after)
        {
            if (!before || !after)
                return nullptr;
            if (*after < *before)
                throw std::runtime_error("a fixture work counter went backwards");
            return *after - *before;
        }

        // The profiler's System:: scopes measure inclusive wall time. Report the
        // largest one, with a stable tie break, rather than inferring a bottleneck
        // from the population size or treating overlapping scopes as additive.
        Json SlowestSystem(PerformanceProfiler* profiler)
        {
            if (!profiler)
                return nullptr;
            profiler->EndFrame();
            const std::string* name = nullptr;
            f32 time = 0.0f;
            for (const auto& [scope, data] : profiler->GetPreviousFrameData())
            {
                if (scope.starts_with("System::") &&
                    (data.Time > time || (name && !(data.Time < time) && scope < *name)))
                {
                    name = &scope;
                    time = data.Time;
                }
            }
            if (!name)
                return nullptr;
            return { { "system", name->substr(std::string_view("System::").size()) }, { "wall_seconds", time / 1000.0 } };
        }

        class FixtureRuntime
        {
          public:
            explicit FixtureRuntime(Scene& scene)
                : m_Scene(scene)
            {
                m_Scene.OnRuntimeStart();
            }

            ~FixtureRuntime()
            {
                m_Scene.OnRuntimeStop();
            }

            FixtureRuntime(const FixtureRuntime&) = delete;
            FixtureRuntime& operator=(const FixtureRuntime&) = delete;

          private:
            Scene& m_Scene;
        };

        Json RunSample(const GameModuleRegistry& module, const Json& fixture, const Json& config, u64 seed, f32 fixedStep)
        {
            const auto& hooks = module.GetFixtureHooks();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            std::string contentReason;
            const auto content = GameModuleHost::GetSceneContentFingerprint(*scene, &contentReason);
            if (!content && !module.GetContentTypes().empty())
                throw std::runtime_error("fixture content unavailable: " + contentReason);
            hooks.Prepare(*scene, fixture, config.at("data"), seed);
            const FixtureRuntime runtime(*scene);

            const auto before = hooks.ReadWork(*scene);
            const auto stepCount = config.at("engine_steps").get<u64>();
            auto* profiler = GetGlobalPerformanceProfiler();
            if (profiler)
                profiler->Clear();
            const auto cpuStart = ProcessCpuSeconds();
            const auto wallStart = Clock::now();
            Json metrics = Json::object();
            for (u64 i = 0; i < stepCount; ++i)
            {
                scene->OnUpdateRuntime(Timestep{ fixedStep });
                if (hooks.Observe)
                    hooks.Observe(*scene, fixture, metrics);
            }
            const f64 wall = std::chrono::duration<f64>(Clock::now() - wallStart).count();
            const auto cpuEnd = ProcessCpuSeconds();
            const auto slowest = SlowestSystem(profiler);

            const auto after = hooks.ReadWork(*scene);
            const auto seconds = CounterDelta(before.SimulatedSeconds, after.SimulatedSeconds);
            Json invariants = Json::object();
            hooks.Inspect(*scene, metrics, invariants);
            const auto digest = module.GetStateDigest()(*scene);
            invariants["nan_free_digest_state"] = digest.NaNCount == 0 ? Json(true) : Json("state digest contains NaNs");
            const u64 actualSteps = scene->GetSimulationTick();
            invariants["engine_step_count"] = actualSteps == stepCount ? Json(true) : Json("engine step count differs from configuration");
            const bool stress = config.at("stress").get<bool>();
            Json violations = Json::object();
            for (const auto& [name, result] : invariants.items())
            {
                if (result.is_boolean() && result.get<bool>())
                    continue;
                if (result.is_string() && !result.get_ref<const std::string&>().empty())
                    violations[name] = result;
                else if (result.is_null())
                {
                    if (!stress)
                        violations[name] = "invariant was not evaluated";
                }
                else
                    throw std::runtime_error("invalid report result for fixture invariant " + name);
            }

            const auto cpu = cpuStart && cpuEnd && *cpuEnd > *cpuStart ? std::optional(*cpuEnd - *cpuStart) : std::nullopt;
            const auto interval = seconds.is_null() ? std::nullopt : std::optional(seconds.get<f64>());
            const auto cpuPerSimSecond = cpu && interval && *interval > 0.0 ? Json(*cpu / *interval) : Json(nullptr);
            const auto achievedRate = interval && wall > 0.0 ? Json(*interval / wall) : Json(nullptr);
            const auto memory = FPlatformMemory::GetStats();
            const Json work = {
                { "engine_steps", actualSteps },
                { "simulated_start_second", before.SimulatedSeconds ? Json(*before.SimulatedSeconds) : Json(nullptr) },
                { "simulated_end_second", after.SimulatedSeconds ? Json(*after.SimulatedSeconds) : Json(nullptr) },
                { "simulated_seconds", seconds },
                { "simulation_ticks", CounterDelta(before.SimulationTicks, after.SimulationTicks) },
                { "events_delivered", CounterDelta(before.EventsDelivered, after.EventsDelivered) }
            };
            const Json performance = {
                { "wall_seconds", wall },
                { "cpu_seconds", cpu ? Json(*cpu) : Json(nullptr) },
                { "cpu_seconds_per_simulated_second", cpuPerSimSecond },
                { "simulated_seconds_per_wall_second", achievedRate },
                { "peak_process_resident_bytes", NumberOrNull(memory.PeakUsedPhysical) },
                { "slowest_scheduled_system", slowest }
            };
            return {
                { "config_id", config.at("id") },
                { "seed", std::to_string(seed) },
                { "digest", digest.ToString() },
                { "content_fingerprint", content ? Json(content->ToString()) : Json(nullptr) },
                { "stress", stress },
                { "invariant_results", stress ? Json(nullptr) : invariants },
                { "invariant_violations", violations },
                { "work", work },
                { "performance", performance },
                { "metrics", metrics }
            };
        }

        void CheckSchema(const Json& document, std::string_view name)
        {
            if (!document.is_object() || !document.contains("schema_version") ||
                !document.at("schema_version").is_number_unsigned() || document.at("schema_version") != kInputSchemaVersion)
                throw std::invalid_argument(std::string(name) + " needs schema_version 1");
        }

        const Json& CheckInputs(const Json& fixture, const Json& config)
        {
            CheckSchema(fixture, "fixture");
            CheckSchema(config, "configuration");
            if (!fixture.at("id").is_string() || fixture.at("id").get_ref<const std::string&>().empty() ||
                !fixture.at("version").is_number_unsigned() || fixture.at("version").get<u64>() == 0 ||
                !fixture.at("data").is_object())
                throw std::invalid_argument("fixture needs a nonempty id, positive integer version and data object");
            const auto& configurations = config.at("configurations");
            if (!configurations.is_array() || configurations.empty())
                throw std::invalid_argument("configurations must be a nonempty array");
            std::unordered_set<std::string> ids;
            for (const auto& entry : configurations)
            {
                const auto id = entry.at("id").get<std::string>();
                const auto& steps = entry.at("engine_steps");
                if (id.empty() || !ids.insert(id).second || !entry.at("stress").is_boolean() || !entry.at("data").is_object() ||
                    !steps.is_number_unsigned() || steps.get<u64>() == 0 || steps.get<u64>() > kMaxSteps)
                    throw std::invalid_argument("each configuration needs a unique nonempty id, 1..1000000 engine_steps, stress boolean and data object");
            }
            return configurations;
        }
    } // namespace

    TArray<u64> ParseGameFixtureSeeds(std::string_view input)
    {
        TArray<u64> seeds;
        for (;;)
        {
            const auto delimiter = input.find(',');
            const auto token = input.substr(0, delimiter);
            if (token.empty())
                throw std::invalid_argument("--seeds expects comma-separated unsigned 64-bit decimal integers");
            u64 seed = 0;
            const auto* end = token.data() + token.size();
            if (const auto parsed = std::from_chars(token.data(), end, seed); parsed.ec != std::errc{} || parsed.ptr != end)
                throw std::invalid_argument("--seeds expects comma-separated unsigned 64-bit decimal integers");
            seeds.Add(seed);
            if (delimiter == std::string_view::npos)
                return seeds;
            input.remove_prefix(delimiter + 1);
        }
    }

    Json RunGameFixtureBatch(const Json& fixture, const Json& config, std::span<const u64> seeds)
    {
        const auto& configurations = CheckInputs(fixture, config);
        if (seeds.empty())
            throw std::invalid_argument("a fixture batch requires at least one seed");
        const auto* module = GameModuleHost::GetActive();
        if (!module || !module->GetFixtureHooks().Prepare || !module->GetStateDigest())
            throw std::runtime_error("the active project must name a module with fixture hooks and a state digest");
        const auto* app = Application::TryGet();
        if (!app || !app->IsHeadless())
            throw std::runtime_error("fixture batches require a headless application");

        const std::string_view commit = BuildInfo::GetGitHash();
        Json report = {
            { "schema_version", kReportSchemaVersion },
            { "module", GameModuleHost::GetActiveName() },
            { "fixture", fixture },
            { "configuration", config },
            { "build", { { "id", BuildInfo::GetBuildId() }, { "commit", commit == "unknown" ? Json(nullptr) : Json(commit) } } },
            { "hardware", Hardware() },
            { "fixed_step_seconds", app->GetFixedTimeStep() },
            { "runs", Json::array() }
        };
        auto& runs = report.at("runs");
        for (u64 seed : seeds)
        {
            for (const auto& entry : configurations)
                runs.push_back(RunSample(*module, fixture, entry, seed, app->GetFixedTimeStep()));
        }
        return report;
    }
} // namespace OloEngine
