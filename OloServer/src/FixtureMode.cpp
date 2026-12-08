#include "OloEnginePCH.h"

#include "FixtureMode.h"

#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <nlohmann/json.hpp>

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
        };

        FixtureArguments ReadArguments(ApplicationCommandLineArgs args)
        {
            FixtureArguments result;
            for (int i = 1; i < args.Count; ++i)
            {
                const std::string_view name = args.Args[i];
                std::string_view* value = nullptr;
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
            if (result.Project.empty() || result.Fixture.empty() || result.Seeds.empty() || result.Config.empty() || result.Report.empty())
                throw std::invalid_argument("usage: OloServer --project <.oloproj> --run-fixture <fixture.json> --seeds <a,b> --config <config.json> --report <out.json>");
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

    void RunFixtureMode(Application& app)
    {
        try
        {
            const auto paths = ReadArguments(app.GetSpecification().CommandLineArgs);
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

            const auto report = RunGameFixtureBatch(fixture, config, { seeds.GetData(), static_cast<sizet>(seeds.Num()) });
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
