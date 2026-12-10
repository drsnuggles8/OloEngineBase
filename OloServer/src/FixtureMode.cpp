#include "OloEnginePCH.h"

#include "FixtureMode.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameTrace.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <nlohmann/json.hpp>

#include <charconv>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace OloEngine
{
    namespace
    {
        using Json = nlohmann::json;

        struct FixtureArguments
        {
            std::string_view Project;
            std::string_view Fixture;
            std::string_view Seeds;
            std::string_view Config;
            std::string_view Report;
            std::string_view Trace;
            std::string_view Pace;
            bool RecordTraces = false;
        };

        FixtureArguments ReadArguments(ApplicationCommandLineArgs args)
        {
            FixtureArguments result;
            for (int i = 1; i < args.Count; ++i)
            {
                const std::string_view name = args.Args[i];
                std::string_view* value = nullptr;
                if (name == "--record-traces")
                {
                    result.RecordTraces = true;
                    continue;
                }
                if (name == "--project")
                    value = &result.Project;
                else if (name == "--run-fixture")
                    value = &result.Fixture;
                else if (name == "--seeds")
                    value = &result.Seeds;
                else if (name == "--config")
                    value = &result.Config;
                else if (name == "--report")
                    value = &result.Report;
                else if (name == "--replay-trace")
                    value = &result.Trace;
                else if (name == "--pace")
                    value = &result.Pace;
                else
                    throw std::invalid_argument("unexpected fixture argument " + std::string(name));
                if (!value->empty())
                    throw std::invalid_argument("duplicate fixture argument " + std::string(name));
                if (i + 1 == args.Count || std::string_view(args.Args[i + 1]).starts_with("--"))
                    throw std::invalid_argument("missing value for " + std::string(name));
                *value = args.Args[++i];
                if (value->empty())
                    throw std::invalid_argument("empty value for " + std::string(name));
            }
            if (!result.Trace.empty())
            {
                if (result.Project.empty() || result.Report.empty() || !result.Fixture.empty() || !result.Seeds.empty() || !result.Config.empty() ||
                    result.RecordTraces)
                    throw std::invalid_argument("usage: OloServer --project <.oloproj> --replay-trace <trace.json> --report <out.json> [--pace fast|own|<level>]");
                return result;
            }
            if (result.Project.empty() || result.Fixture.empty() || result.Seeds.empty() || result.Config.empty() || result.Report.empty() ||
                !result.Pace.empty())
                throw std::invalid_argument("usage: OloServer --project <.oloproj> --run-fixture <fixture.json> --seeds <a,b> --config <config.json> --report <out.json> [--record-traces]");
            return result;
        }

        Json ReadJson(std::string_view path)
        {
            std::ifstream stream{ std::filesystem::path(path) };
            if (!stream)
                throw std::runtime_error("cannot open " + std::string(path));
            try
            {
                return Json::parse(stream);
            }
            catch (const Json::parse_error& e)
            {
                throw std::invalid_argument(std::string(path) + ": " + e.what());
            }
        }
    } // namespace

    namespace
    {
        GameReplayOptions ReadPace(std::string_view pace)
        {
            GameReplayOptions options;
            if (pace.empty() || pace == "fast")
                return options;
            if (pace == "own")
            {
                options.Pace = GameReplayPace::Own;
                return options;
            }
            u32 level = 0;
            if (const auto parsed = std::from_chars(pace.data(), pace.data() + pace.size(), level);
                parsed.ec != std::errc{} || parsed.ptr != pace.data() + pace.size())
                throw std::invalid_argument("--pace is fast, own or a pacing level number");
            // Level 0 would be a pause, which can never reach a checkpoint: refused,
            // not run as fast as possible in its place.
            if (level == 0)
                throw std::invalid_argument("--pace 0 would pause the replay; use own, fast or a level from 1");
            options.Pace = GameReplayPace::Level;
            options.Level = level;
            return options;
        }

        // Replays a command trace (issue #1849) headlessly and writes the report:
        // the #1848 runner reading a trace.
        void RunReplay(Application& app, const FixtureArguments& paths)
        {
            const auto reportPath = std::filesystem::path(paths.Report);
            for (const auto input : { paths.Project, paths.Trace })
            {
                if (std::filesystem::exists(reportPath) && std::filesystem::exists(std::filesystem::path(input)) &&
                    std::filesystem::equivalent(reportPath, std::filesystem::path(input)))
                    throw std::invalid_argument("report must be a different file from its inputs");
            }
            const auto project = Project::Load(std::filesystem::absolute(std::filesystem::path(paths.Project)));
            if (!project)
                throw std::runtime_error(Project::GetLastLoadError());
            ScriptEngine::SetProjectAssembly(project->GetConfig().ScriptModulePath);

            std::string error;
            const auto trace = LoadGameTrace(std::filesystem::path(paths.Trace), &error);
            if (!trace)
                throw std::invalid_argument(error);
            auto options = ReadPace(paths.Pace);
            if (const auto* app_ = Application::TryGet())
                options.StepSeconds = app_->GetFixedTimeStep();
            auto scene = CreateGameTraceScene(*trace, &error);
            if (!scene)
                throw std::runtime_error("the trace's initial state could not be built: " + error);
            const auto report = ReplayGameTrace(*scene, *trace, options);
            scene->OnRuntimeStop();
            Json out = GameReplayReportToJson(report);
            out["trace"] = std::string(paths.Trace);
            out["checkpoints_total"] = trace->Checkpoints.size();
            out["commands_total"] = trace->Commands.size();
            if (!FileSystem::WriteFileAtomically(reportPath, out.dump(2) + '\n', {}, &error))
                throw std::runtime_error(error);
            if (!report.Matched)
            {
                app.CloseWithFailure("[Replay] " + report.Mismatch->Message + ". See " + std::string(paths.Report));
                return;
            }
            OLO_CORE_INFO("[Replay] {} checkpoints matched, {} commands injected ({}).", report.CheckpointsCompared, report.CommandsInjected,
                          out.at("equality").get<std::string>());
            app.Close();
        }
    } // namespace

    void RunFixtureMode(Application& app)
    {
        try
        {
            const auto paths = ReadArguments(app.GetSpecification().CommandLineArgs);
            if (!paths.Trace.empty())
            {
                RunReplay(app, paths);
                return;
            }
            const auto seeds = ParseGameFixtureSeeds(paths.Seeds);
            const auto fixture = ReadJson(paths.Fixture);
            const auto config = ReadJson(paths.Config);
            const auto reportPath = std::filesystem::path(paths.Report);
            for (const auto input : { paths.Project, paths.Fixture, paths.Config })
            {
                if (std::filesystem::exists(reportPath) && std::filesystem::exists(std::filesystem::path(input)) &&
                    std::filesystem::equivalent(reportPath, std::filesystem::path(input)))
                    throw std::invalid_argument("report must be a different file from its inputs");
            }
            const auto project = Project::Load(std::filesystem::absolute(std::filesystem::path(paths.Project)));
            if (!project)
                throw std::runtime_error(Project::GetLastLoadError());
            ScriptEngine::SetProjectAssembly(project->GetConfig().ScriptModulePath);

            GameFixtureRunOptions runOptions;
            runOptions.RecordTraces = paths.RecordTraces;
            const auto report = RunGameFixtureBatch(fixture, config, { seeds.GetData(), static_cast<sizet>(seeds.Num()) }, runOptions);
            if (std::string error; !FileSystem::WriteFileAtomically(reportPath, report.dump(2) + '\n', {}, &error))
                throw std::runtime_error(error);

            for (const auto& run : report.at("runs"))
            {
                if (!run.at("stress").get<bool>() && !run.at("invariant_violations").empty())
                {
                    app.CloseWithFailure("[Fixture] One or more correctness invariants failed. See " + std::string(paths.Report));
                    return;
                }
            }
            app.Close();
        }
        catch (const std::exception& e)
        {
            app.CloseWithFailure("[Fixture] " + std::string(e.what()));
        }
    }
} // namespace OloEngine
