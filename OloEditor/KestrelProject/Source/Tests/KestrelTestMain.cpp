// The entry point of Kestrel-Tests. It does what an app's CreateApplication does
// for the module, registers the linked game module before anything else runs, and
// then opens the real Kestrel.oloproj, so every test runs with the module ACTIVE
// through the same path the editor and the runtime take.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/KestrelModule.h"

#include "OloEngine/Core/DiscreteGpuPreference.h"
#include "OloEngine/Core/Interactivity.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleLink.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Scripting/Lua/LuaScriptEngine.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <random>
#include <stdexcept>
#include <string>
#include <filesystem>
#include <system_error>

#ifndef OLO_GAME_PROJECT_DIR
#error "OLO_GAME_PROJECT_DIR must be defined by the test target's CMake (cmake/GameModule.cmake)"
#endif
#ifndef OLO_TEST_EDITOR_ROOT
#error "OLO_TEST_EDITOR_ROOT must be defined by the test target's CMake (cmake/GameModule.cmake)"
#endif

namespace Kestrel::Tests
{
    // Let the offline rendering fixture run from a clean extraction on a
    // machine that has neither the checkout nor the toolchain.
    std::filesystem::path EditorRoot()
    {
        static const auto root = std::filesystem::absolute(OloEngine::Env::Get("OLO_LIFT_EDITOR_ROOT").value_or(OLO_TEST_EDITOR_ROOT));
        return root;
    }

    std::filesystem::path ProjectDirectory()
    {
        if (OloEngine::Env::Get("OLO_LIFT_EDITOR_ROOT"))
            return EditorRoot() / "KestrelProject";
        return std::filesystem::path{ OLO_GAME_PROJECT_DIR };
    }

    std::filesystem::path RepositoryRoot()
    {
        return std::filesystem::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
    }

    namespace
    {
        // The process's own temporary root, claimed atomically: create_directory
        // fails on an existing directory, so of two processes that draw the same
        // tag only one owns it and the other draws again.
        bool s_ProcessTempRootClaimed = false;

        const std::filesystem::path& ProcessTempRoot()
        {
            static const std::filesystem::path s_Root = []
            {
                const std::filesystem::path base(::testing::TempDir());
                std::filesystem::create_directories(base);
                std::random_device random;
                for (int attempt = 0; attempt < 100; ++attempt)
                {
                    const auto tag = std::to_string(static_cast<unsigned long long>(
                                         std::chrono::steady_clock::now().time_since_epoch().count())) +
                                     "-" + std::to_string(random());
                    const std::filesystem::path candidate = base / ("Kestrel-Tests-" + tag);
                    std::error_code ec;
                    if (std::filesystem::create_directory(candidate, ec))
                    {
                        s_ProcessTempRootClaimed = true;
                        return candidate;
                    }
                }
                throw std::runtime_error("Kestrel-Tests: could not claim a temporary directory under " + base.string());
            }();
            return s_Root;
        }
    } // namespace

    std::filesystem::path FreshTempDir(std::string_view name)
    {
        const std::filesystem::path directory = ProcessTempRoot() / std::string(name);
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        std::filesystem::create_directories(directory);
        return directory;
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    namespace
    {
        enum class ScriptRuntimeState
        {
            NotStarted,
            Running,
            Failed,
        };
        ScriptRuntimeState s_ScriptRuntime = ScriptRuntimeState::NotStarted;
    } // namespace

    bool StartScriptRuntimeOnce()
    {
        if (s_ScriptRuntime != ScriptRuntimeState::NotStarted)
            return s_ScriptRuntime == ScriptRuntimeState::Running;
        s_ScriptRuntime = ScriptRuntimeState::Failed;

        if (!std::filesystem::is_regular_file("Resources/Scripts/OloEngine-ScriptCore.dll"))
        {
            ADD_FAILURE() << "OloEngine-ScriptCore.dll is missing from " << std::filesystem::current_path();
            return false;
        }
        const std::filesystem::path assembly = OloEngine::Project::GetActive()->GetConfig().ScriptModulePath;
        if (!std::filesystem::is_regular_file(assembly))
        {
            ADD_FAILURE() << "the project assembly is missing: " << assembly;
            return false;
        }
        OloEngine::ScriptEngine::Init(false);
        if (OloEngine::ScriptEngine::GetCoreAssemblyImage() == nullptr || !OloEngine::ScriptEngine::SetProjectAssembly(assembly))
        {
            ADD_FAILURE() << "the script runtime did not load OloEngine-ScriptCore and " << assembly;
            OloEngine::ScriptEngine::Shutdown();
            return false;
        }
        s_ScriptRuntime = ScriptRuntimeState::Running;
        return true;
    }

    void StopScriptRuntime()
    {
        if (s_ScriptRuntime == ScriptRuntimeState::Running)
            OloEngine::ScriptEngine::Shutdown();
        s_ScriptRuntime = ScriptRuntimeState::NotStarted;
    }
#endif

    void RemoveProcessTempRoot()
    {
        // Only a root some test claimed: a run that never asked for one creates none.
        if (!s_ProcessTempRootClaimed)
            return;
        std::error_code ec;
        std::filesystem::remove_all(ProcessTempRoot(), ec);
    }
} // namespace Kestrel::Tests

namespace
{
    int RunKestrelTests(int argc, char** argv)
    {
        // Like the apps, the engine resolves its own resources (Resources/Scripts, the
        // Mono class libraries) relative to OloEditor/. Tests must not depend on where
        // the binary was started from.
        std::error_code ec;
        const std::filesystem::path startDirectory = std::filesystem::current_path(ec);
        std::filesystem::current_path(Kestrel::Tests::EditorRoot(), ec);
        if (ec)
        {
            std::fprintf(stderr, "Kestrel-Tests: cannot enter %s: %s\n", Kestrel::Tests::EditorRoot().string().c_str(), ec.message().c_str());
            return EXIT_FAILURE;
        }

        // SetNonInteractive logs the switch. Select the test log before
        // that first message opens OloEngine.log in the caller's directory.
        // A crash probe's child (CrashDialogGuardTest.cpp) logs where it was started,
        // its scratch directory: the shared log is its parent's.
        const bool isCrashProbe = OloEngine::Env::Get("OLO_CRASH_PROBE").has_value();
        OloEngine::Log::SetLogFile(isCrashProbe ? (startDirectory / "Kestrel-Tests.log").string() : "Kestrel-Tests.log");
        OloEngine::Log::Initialize();
        OloEngine::SetNonInteractive(true); // No blocking assert dialogs (#714).

        if (!OLO_REGISTER_LINKED_GAME_MODULE())
        {
            std::fprintf(stderr, "Kestrel-Tests: the Kestrel game module failed to register (see Kestrel-Tests.log)\n");
            return EXIT_FAILURE;
        }

        const auto project = OloEngine::Project::Load(Kestrel::Tests::ProjectDirectory() / "Kestrel.oloproj");
        if (!project)
        {
            std::fprintf(stderr, "Kestrel-Tests: cannot open Kestrel.oloproj: %s\n", OloEngine::Project::GetLastLoadError().c_str());
            return EXIT_FAILURE;
        }

        // The Lua runtime, as every app's Application starts it: a test that starts
        // a scene's runtime (Scene::OnRuntimeStart, as the fixture runner, a trace
        // replay and the editor's Play do) needs it, even with no Lua script.
        OloEngine::LuaScriptEngine::Init();

        ::testing::InitGoogleTest(&argc, argv);
        const int result = RUN_ALL_TESTS();
#if OLO_ENABLE_CSHARP_SCRIPTING
        Kestrel::Tests::StopScriptRuntime();
#endif
        OloEngine::LuaScriptEngine::Shutdown();
        OloEngine::Project::Unload();
        // Whatever the tests left (an assertion can end a test before its own
        // cleanup): the whole per-process root goes.
        Kestrel::Tests::RemoveProcessTempRoot();
        return result;
    }
} // namespace

// An exception out of start-up (the project load, the module registration) would
// otherwise end the run in std::terminate with no message.
int main(int argc, char** argv)
{
    try
    {
        return RunKestrelTests(argc, argv);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "Kestrel-Tests: stopped on an exception: %s\n", e.what());
        return EXIT_FAILURE;
    }
}
