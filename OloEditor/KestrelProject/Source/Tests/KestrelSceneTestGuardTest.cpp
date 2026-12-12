// OLO_TEST_LAYER: Functional

// The scene fixture's project guard: a test that opens another project (synthetic
// content) and does not put the process's project back, because it forgot or
// because its body crashed (an SEH exception skips its destructors), would leave
// every later test of the process on that content. KestrelSceneTest::TearDown
// restores it and fails the test that leaked it.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "OloEngine/Project/Project.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelSceneTestGuard, AProjectLeftOpenIsRestoredAndReported)
    {
        const auto project = Project::GetActive();
        const auto assets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
        ASSERT_TRUE(project);
        EXPECT_FALSE(RestoreProjectIfChanged(project, assets)) << "nothing to restore";

        const auto directory = FreshTempDir("SceneTestGuard");
        std::filesystem::create_directories(directory / "Assets");
        std::ofstream(directory / "Kestrel.oloproj") << "Project:\n  Name: Kestrel guard\n  GameModule: Kestrel\n  AssetDirectory: Assets\n"
                                                        "  StartScene: \"\"\n  ScriptModulePath: \"\"\n";
        ASSERT_TRUE(Project::Load(directory / "Kestrel.oloproj"));
        ASSERT_NE(Project::GetActive(), project) << "the leak the guard exists for";
        EXPECT_TRUE(RestoreProjectIfChanged(project, assets));
        EXPECT_EQ(Project::GetActive(), project);
    }
} // namespace Kestrel::Tests
