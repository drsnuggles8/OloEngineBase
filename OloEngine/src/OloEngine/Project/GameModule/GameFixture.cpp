#include "OloEnginePCH.h"

#include "OloEngine/Project/GameModule/GameFixture.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/BuildInfo.h"
#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Memory/GenericPlatformMemory.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <sstream>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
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
        constexpr u32 kReportSchemaVersion = 4;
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

        // A command the fixture injects at a simulated instant (schema 2).
        struct FixtureCommand
        {
            u64 Instant = 0;
            std::string Name;
            std::vector<std::byte> Payload;
        };

        std::vector<FixtureCommand> ReadCommands(const Json& fixture)
        {
            std::vector<FixtureCommand> commands;
            const auto found = fixture.find("commands");
            if (found == fixture.end())
                return commands;
            u64 previous = 0;
            for (const auto& entry : *found)
            {
                FixtureCommand command;
                command.Instant = entry.at("instant").get<u64>();
                command.Name = entry.at("command").get<std::string>();
                std::string error;
                auto payload = DecodeGameCommandPayloadHex(entry.at("payload").get_ref<const std::string&>(), &error);
                if (!payload)
                    throw std::invalid_argument("fixture command payload: " + error);
                command.Payload = std::move(*payload);
                if (command.Instant < previous)
                    throw std::invalid_argument("fixture commands must be listed in the order of their instants");
                previous = command.Instant;
                commands.push_back(std::move(command));
            }
            return commands;
        }

        struct CommandTally
        {
            u64 Injected = 0;
            u64 Applied = 0;
            u64 Refused = 0;
            std::string FirstProblem;
        };

        Json RunSample(const GameModuleRegistry& module, const Json& fixture, const Json& config, u64 seed, f32 fixedStep,
                       const GameFixtureRunOptions& options)
        {
            const auto& hooks = module.GetFixtureHooks();
            const auto* replay = module.GetReplayHooks();
            const auto commands = ReadCommands(fixture);
            if (!commands.empty() && !replay)
                throw std::runtime_error("the fixture lists commands, and the module registers no replay hooks to inject them at an instant");
            auto scene = PrepareGameFixtureScene(fixture, config, seed);
            std::string contentReason;
            const auto content = GameModuleHost::GetSceneContentFingerprint(*scene, &contentReason);
            if (!content && !module.GetContentTypes().empty())
                throw std::runtime_error("fixture content unavailable: " + contentReason);
            const FixtureRuntime runtime(*scene);
            std::shared_ptr<GameTraceRecorder> recorder;
            if (options.RecordTraces)
            {
                std::string error;
                GameTraceRecorder::Options recording;
                recording.Initial = GameFixtureTraceInitial(fixture, config, seed);
                recorder = GameTraceRecorder::Start(*scene, recording, &error);
                if (!recorder)
                    throw std::runtime_error("the fixture's trace could not be recorded: " + error);
            }

            const auto before = hooks.ReadWork(*scene);
            const auto stepCount = config.at("engine_steps").get<u64>();
            auto* profiler = GetGlobalPerformanceProfiler();
            if (profiler)
                profiler->Clear();
            const auto cpuStart = ProcessCpuSeconds();
            const auto wallStart = Clock::now();
            Json metrics = Json::object();
            auto& queue = scene->GetGameState().Commands;
            std::vector<u64> receipts;
            CommandTally tally;
            // Every fixture command's verdict, as its command point gives it: the
            // queue's outcome history keeps only the latest 1024.
            std::unordered_map<u64, GameCommandOutcome> outcomes;
            const u64 outcomeObserver = queue.AddObserver([&outcomes](const Scene&, const GameCommandRecord& record)
                                                          { outcomes[record.Id] = { record.Status, std::string(record.Reason) }; });
            sizet next = 0;
            for (u64 i = 0; i < stepCount; ++i)
            {
                if (replay && !commands.empty())
                {
                    // Every command lands at its own instant: the clock is capped
                    // there, the batch is submitted, and the next step applies it.
                    const u64 now = replay->Instant(*scene);
                    while (next < commands.size() && commands[next].Instant <= now)
                    {
                        const auto& command = commands[next++];
                        ++tally.Injected;
                        if (command.Instant < now && tally.FirstProblem.empty())
                            tally.FirstProblem = std::format("command '{}' for instant {} was reached only at {}", command.Name, command.Instant, now);
                        const auto receipt = queue.SubmitBytes(*scene, command.Name, command.Payload);
                        if (receipt.Accepted)
                            receipts.push_back(receipt.Id);
                        else
                        {
                            ++tally.Refused;
                            if (tally.FirstProblem.empty())
                                tally.FirstProblem = "command '" + command.Name + "' was refused: " + receipt.Reason;
                        }
                    }
                    GameReplayDrive drive;
                    if (next < commands.size())
                        drive.Limit = commands[next].Instant;
                    replay->SetDrive(*scene, drive);
                }
                scene->OnUpdateRuntime(Timestep{ fixedStep });
                if (hooks.Observe)
                    hooks.Observe(*scene, fixture, metrics);
            }
            if (replay && !commands.empty())
                replay->SetDrive(*scene, {});
            const f64 wall = std::chrono::duration<f64>(Clock::now() - wallStart).count();
            const auto cpuEnd = ProcessCpuSeconds();
            const auto slowest = SlowestSystem(profiler);
            queue.RemoveObserver(outcomeObserver);
            for (const u64 id : receipts)
            {
                const auto found = outcomes.find(id);
                const GameCommandOutcome outcome = found != outcomes.end() ? found->second : GameCommandOutcome{};
                if (outcome.Status == GameCommandStatus::Applied)
                    ++tally.Applied;
                else
                {
                    ++tally.Refused;
                    if (tally.FirstProblem.empty())
                        tally.FirstProblem = "a fixture command was not applied: " + (outcome.Reason.empty() ? std::string("it never reached a command point") : outcome.Reason);
                }
            }
            std::optional<GameTrace> trace;
            if (recorder)
            {
                std::string error;
                trace = recorder->Finish(*scene, &error);
                if (!trace)
                    throw std::runtime_error("the fixture's trace could not be finished: " + error);
            }

            const auto after = hooks.ReadWork(*scene);
            const auto seconds = CounterDelta(before.SimulatedSeconds, after.SimulatedSeconds);
            Json invariants = Json::object();
            hooks.Inspect(*scene, fixture, config.at("data"), metrics, invariants);
            const auto digest = module.GetStateDigest()(*scene);
            invariants["nan_free_digest_state"] = digest.NaNCount == 0 ? Json(true) : Json("state digest contains NaNs");
            const u64 actualSteps = scene->GetSimulationTick();
            invariants["engine_step_count"] = actualSteps == stepCount ? Json(true) : Json("engine step count differs from configuration");
            if (!commands.empty())
            {
                if (tally.Injected < commands.size() && tally.FirstProblem.empty())
                    tally.FirstProblem = std::format("{} of {} fixture commands were not reached in {} engine steps", commands.size() - tally.Injected,
                                                     commands.size(), stepCount);
                invariants["fixture_commands"] = tally.FirstProblem.empty() ? Json(true) : Json(tally.FirstProblem);
            }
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
            Json run = {
                { "config_id", config.at("id") },
                { "seed", std::to_string(seed) },
                { "digest", digest.ToString() },
                { "content_fingerprint", content ? Json(content->ToString()) : Json(nullptr) },
                { "stress", stress },
                { "invariant_results", stress ? Json(nullptr) : invariants },
                { "invariant_violations", violations },
                { "work", work },
                { "performance", performance },
                { "metrics", metrics },
                { "pacing", replay && replay->DescribePacing ? replay->DescribePacing(*scene) : Json(nullptr) },
                { "commands", { { "listed", commands.size() }, { "injected", tally.Injected }, { "applied", tally.Applied }, { "refused", tally.Refused } } }
            };
            if (trace)
                run["trace"] = GameTraceToJson(*trace);
            return run;
        }

        void CheckSchema(const Json& document, std::string_view name)
        {
            // No migration (no-legacy): version 1 had neither commands nor a scene,
            // and its files are updated by adding the field.
            if (!document.is_object() || !document.contains("schema_version") ||
                !document.at("schema_version").is_number_unsigned() || document.at("schema_version") != kGameFixtureInputSchemaVersion)
                throw std::invalid_argument(std::format("{} needs schema_version {}; version 1 inputs are not read (set schema_version to {}: "
                                                        "the format only added the optional fixture fields 'scene' and 'commands')",
                                                        name, kGameFixtureInputSchemaVersion, kGameFixtureInputSchemaVersion));
        }

        bool IsHex(std::string_view text)
        {
            return text.size() % 2 == 0 && std::ranges::all_of(text, [](char c)
                                                               { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); });
        }

        // The lexical half of the scene's containment: relative, no '..'.
        std::filesystem::path CheckSceneAsWritten(const std::string& written)
        {
            const std::filesystem::path relative(written);
            if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory())
                throw std::invalid_argument("fixture scene must be relative to the project's asset directory: " + written);
            for (const auto& part : relative)
            {
                if (part == "..")
                    throw std::invalid_argument("fixture scene must not leave the project's asset directory: " + written);
            }
            return relative;
        }

        void CheckFixtureExtensions(const Json& fixture)
        {
            if (const auto scene = fixture.find("scene"); scene != fixture.end())
            {
                if (!scene->is_string() || scene->get_ref<const std::string&>().empty())
                    throw std::invalid_argument("fixture scene must be a nonempty path relative to the project's asset directory");
                (void)CheckSceneAsWritten(scene->get<std::string>());
            }
            const auto commands = fixture.find("commands");
            if (commands == fixture.end())
                return;
            if (!commands->is_array())
                throw std::invalid_argument("fixture commands must be an array");
            for (const auto& entry : *commands)
            {
                if (!entry.is_object() || entry.size() != 3 || !entry.contains("instant") || !entry.at("instant").is_number_unsigned() ||
                    !entry.contains("command") || !entry.at("command").is_string() || entry.at("command").get_ref<const std::string&>().empty() ||
                    !entry.contains("payload") || !entry.at("payload").is_string() || !IsHex(entry.at("payload").get_ref<const std::string&>()))
                    throw std::invalid_argument("each fixture command needs exactly an unsigned instant, a nonempty command name and a hex payload");
            }
        }

        const Json& CheckInputs(const Json& fixture, const Json& config)
        {
            CheckSchema(fixture, "fixture");
            CheckSchema(config, "configuration");
            if (!fixture.at("id").is_string() || fixture.at("id").get_ref<const std::string&>().empty() ||
                !fixture.at("version").is_number_unsigned() || fixture.at("version").get<u64>() == 0 ||
                !fixture.at("data").is_object())
                throw std::invalid_argument("fixture needs a nonempty id, positive integer version and data object");
            CheckFixtureExtensions(fixture);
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

    namespace
    {
        // The fixture's scene, inside the project's asset directory and nowhere
        // else: a fixture (and a fixture trace attached to feedback) is input
        // from outside the process. Refused, never rewritten, on the path as
        // written, then checked again on the final resolved path.
        std::filesystem::path ResolveFixtureScene(const std::string& written)
        {
            namespace fs = std::filesystem;
            const fs::path relative = CheckSceneAsWritten(written);
            const fs::path root = fs::weakly_canonical(Project::GetAssetDirectory());
            const fs::path file = fs::weakly_canonical(root / relative);
            const auto [rootEnd, fileAt] = std::ranges::mismatch(root, file);
            if (rootEnd != root.end())
                throw std::invalid_argument("fixture scene resolves outside the project's asset directory: " + written);
            return file;
        }
    } // namespace

    Json GameFixtureTraceInitial(const Json& fixture, const Json& configuration, u64 seed)
    {
        Json initial = { { "kind", "fixture" }, { "fixture", fixture }, { "configuration", configuration }, { "seed", std::to_string(seed) } };
        if (const auto path = fixture.find("scene"); path != fixture.end())
        {
            // The scene as it was recorded, not the file a later replay finds.
            const auto file = ResolveFixtureScene(path->get<std::string>());
            std::ifstream stream(file, std::ios::binary);
            if (!stream)
                throw std::runtime_error("the fixture's scene cannot be read for the trace: " + file.string());
            std::stringstream text;
            text << stream.rdbuf();
            initial["scene_yaml"] = text.str();
        }
        return initial;
    }

    Ref<Scene> PrepareGameFixtureScene(const Json& fixture, const Json& configuration, u64 seed, const std::string* sceneYaml)
    {
        const auto* module = GameModuleHost::GetActive();
        if (!module || !module->GetFixtureHooks().Prepare)
            throw std::runtime_error("the active project must name a module with fixture hooks");
        // The batch checks its inputs; a trace replay comes straight here.
        CheckSchema(fixture, "fixture");
        CheckFixtureExtensions(fixture);
        auto scene = Scene::Create();
        if (const auto path = fixture.find("scene"); path != fixture.end())
        {
            if (sceneYaml)
            {
                if (!SceneSerializer(scene).DeserializeFromYAML(*sceneYaml))
                    throw std::runtime_error("the trace's recorded scene did not load");
            }
            else
            {
                if (!Project::GetActive())
                    throw std::runtime_error("a fixture that names a scene needs an open project");
                const auto file = ResolveFixtureScene(path->get<std::string>());
                if (!SceneSerializer(scene).Deserialize(file))
                    throw std::runtime_error("the fixture's scene did not load: " + file.string());
            }
        }
        else if (sceneYaml)
            throw std::invalid_argument("a recorded scene belongs to a fixture that names one");
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        GameNewWorldParams params;
        params.Seed = seed;
        params.Data = fixture.at("data");
        scene->PrepareNewGameWorld(params);
        module->GetFixtureHooks().Prepare(*scene, fixture, configuration.at("data"), seed);
        return scene;
    }

    Json RunGameFixtureBatch(const Json& fixture, const Json& config, std::span<const u64> seeds, const GameFixtureRunOptions& options)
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
        const bool verified = commit != "unknown" && !commit.empty();
        Json report = {
            { "schema_version", kReportSchemaVersion },
            { "module", GameModuleHost::GetActiveName() },
            { "fixture", fixture },
            { "configuration", config },
            { "build", { { "id", BuildInfo::GetBuildId() }, { "commit", verified ? Json(commit) : Json(nullptr) }, { "dirty", verified ? Json(BuildInfo::IsWorkingTreeDirty()) : Json(nullptr) } } },
            { "hardware", Hardware() },
            { "fixed_step_seconds", app->GetFixedTimeStep() },
            { "runs", Json::array() }
        };
        auto& runs = report.at("runs");
        for (u64 seed : seeds)
        {
            for (const auto& entry : configurations)
                runs.push_back(RunSample(*module, fixture, entry, seed, app->GetFixedTimeStep(), options));
        }
        return report;
    }
} // namespace OloEngine
