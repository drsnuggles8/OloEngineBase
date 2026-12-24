// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "TestPaths.h"
#include <gtest/gtest.h>
#include <filesystem>

// =============================================================================
// Kestrel.BuildModeChecks exercises catalog reload, the build menu's
// affordability and availability rows, and the ScriptCore BuildRequest receipt
// lifecycle and FootprintFit in Mono. Kestrel-Tests exercises the native payments.
//
// Mono's root domain has process lifetime, so like the other managed checks this
// runs only when its environment variable is set, in its own process:
// OLO_KESTREL_BUILD_MODE=1.
// =============================================================================

namespace OloEngine::Tests
{
    TEST(KestrelBuildMode, CatalogMenuAndBuildRequests)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        if (!Env::Get("OLO_KESTREL_BUILD_MODE"))
            GTEST_SKIP() << "Set OLO_KESTREL_BUILD_MODE=1 for the isolated KESTREL build-mode check";

        struct RestoreWorkingDirectory
        {
            std::filesystem::path Original = std::filesystem::current_path();
            ~RestoreWorkingDirectory()
            {
                std::error_code ignored;
                std::filesystem::current_path(Original, ignored);
            }
        } workingDirectory;
        std::filesystem::current_path(OLO_TEST_EDITOR_ROOT);
        ASSERT_TRUE(std::filesystem::is_regular_file("Resources/Scripts/OloEngine-ScriptCore.dll"));
        const std::filesystem::path kestrel = "KestrelProject/Assets/Scripts/Binaries/Kestrel-Scripting.dll";
        ASSERT_TRUE(std::filesystem::is_regular_file(kestrel)) << "build the OloProjectScripts target first";

        ScriptEngine::Init(false);
        struct Shutdown
        {
            ~Shutdown()
            {
                ScriptEngine::Shutdown();
            }
        } shutdown;
        ASSERT_TRUE(ScriptEngine::SetProjectAssembly(kestrel));

        ScriptClass checks("Kestrel", "BuildModeChecks");
        MonoMethod* run = checks.GetMethod("Run", 0);
        ASSERT_NE(run, nullptr);
        ASSERT_TRUE(ScriptClass::IsMethodStatic(run));
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, run, nullptr, &threw);
        EXPECT_FALSE(threw) << "Kestrel.BuildModeChecks.Run threw: its message, in the log, lists each failure";
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace OloEngine::Tests
