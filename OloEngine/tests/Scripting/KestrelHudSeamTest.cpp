// OLO_TEST_LAYER: integration
#include "OloEnginePCH.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "TestPaths.h"
#include <gtest/gtest.h>
#include <filesystem>

// =============================================================================
// KestrelHudSeamTest — the KESTREL game UI's read-only seam (#1753), run in the
// real Mono runtime against the built Kestrel-Scripting.dll.
//
// The HUD reads an IResortStateView and sends IResortCommands. The managed half,
// Kestrel.UI.HudSeamChecks.Run(), drives the presenters through those two
// interfaces with the placeholder provider: placeholder values reach the
// displayed text, a speed control emits a command and writes nothing, the
// simulation applies the command on its own tick, a breakdown stops the clock
// with its cause named, and the stop lands on the same simulated instant at
// every speed. Run() throws with every failed expectation, so a failure here is
// the managed exception in the log.
//
// Mono's root domain has process lifetime, so like the other managed checks
// (CrowdManagedBindingTest.cpp) this runs only when its environment variable is
// set, in its own process: OLO_KESTREL_HUD_SEAM=1.
// =============================================================================

namespace OloEngine::Tests
{
    TEST(KestrelHudSeam, PlaceholderValuesReachTheHudAndSpeedGoesOutAsACommand)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        if (!Env::Get("OLO_KESTREL_HUD_SEAM"))
            GTEST_SKIP() << "Set OLO_KESTREL_HUD_SEAM=1 for the isolated KESTREL HUD seam check";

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

        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        MonoMethod* run = checks.GetMethod("Run", 0);
        ASSERT_NE(run, nullptr);
        ASSERT_TRUE(ScriptClass::IsMethodStatic(run));
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, run, nullptr, &threw);
        EXPECT_FALSE(threw) << "Kestrel.UI.HudSeamChecks.Run threw: its message, in the log, lists each failure";
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace OloEngine::Tests
