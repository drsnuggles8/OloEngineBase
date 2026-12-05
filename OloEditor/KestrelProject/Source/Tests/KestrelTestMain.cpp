// The entry point of Kestrel-Tests. It does what an app's CreateApplication does
// for the module, registers the linked game module before anything else runs, and
// then opens the real Kestrel.oloproj, so every test runs with the module ACTIVE
// through the same path the editor and the runtime take.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/KestrelModule.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModuleLink.h"
#include "OloEngine/Project/Project.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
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
    std::filesystem::path ProjectDirectory()
    {
        return std::filesystem::path{ OLO_GAME_PROJECT_DIR };
    }

    std::filesystem::path RepositoryRoot()
    {
        return std::filesystem::path{ OLO_TEST_EDITOR_ROOT }.parent_path();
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
        std::filesystem::current_path(OLO_TEST_EDITOR_ROOT, ec);
        if (ec)
        {
            std::fprintf(stderr, "Kestrel-Tests: cannot enter %s: %s\n", OLO_TEST_EDITOR_ROOT, ec.message().c_str());
            return EXIT_FAILURE;
        }

        OloEngine::Log::SetLogFile("Kestrel-Tests.log");
        OloEngine::Log::Initialize();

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

        ::testing::InitGoogleTest(&argc, argv);
        const int result = RUN_ALL_TESTS();
        OloEngine::Project::Unload();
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
