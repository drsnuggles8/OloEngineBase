// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include <gtest/gtest.h>
#include <filesystem>

// =============================================================================
// KestrelBuildModeTest: the KESTREL build mode's content rules (#1843), run in
// the real Mono runtime against the built Kestrel-Scripting.dll.
//
// Kestrel.BuildModeChecks.Run() drives Kestrel.BuildToolCatalog with the content
// revision and loader replaced and a fake placement that charges a ledger: a
// click before the next content poll charges the current cost, refused content
// clears the tools before anything is charged, a redo after an undo that follows
// a cost change or a refusal is refused while the undo still refunds the
// original charge, keys past nine reach every building, and the selection follows
// its building across a reload. Run() throws listing every failed expectation, so
// a failure here is the managed exception in the log.
//
// Mono's root domain has process lifetime, so like the other managed checks this
// runs only when its environment variable is set, in its own process:
// OLO_KESTREL_BUILD_MODE=1.
// =============================================================================

namespace OloEngine::Tests
{
    TEST(KestrelBuildMode, ContentChangesReachEveryChargeAndRedo)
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
