// The authoritative-state contract from the C# side, end to end through the real
// script runtime: a C# script submits a command, the native module validates and
// applies it, and the script reads the result back through the read-only state
// view. The script is Kestrel.ProbeSelfTest (Assets/Scripts/Source/Probe/).
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Probe/KestrelProbeSystem.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace Kestrel::Tests
{
    using namespace OloEngine;

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelProbeScript : public KestrelSceneTest
    {
      protected:
        // Mono's root domain lives as long as the process, so the runtime is started
        // once for the suite. Kestrel-Tests depends on the Kestrel-Scripting target,
        // so a missing assembly is a broken build, not a reason to skip.
        static void SetUpTestSuite()
        {
            ASSERT_TRUE(std::filesystem::is_regular_file("Resources/Scripts/OloEngine-ScriptCore.dll"))
                << "OloEngine-ScriptCore.dll is missing from " << std::filesystem::current_path();
            const std::filesystem::path assembly = Project::GetActive()->GetConfig().ScriptModulePath;
            ASSERT_TRUE(std::filesystem::is_regular_file(assembly)) << "the project assembly is missing: " << assembly;

            ScriptEngine::Init(false);
            ASSERT_NE(ScriptEngine::GetCoreAssemblyImage(), nullptr);
            ASSERT_TRUE(ScriptEngine::SetProjectAssembly(assembly));
            s_RuntimeReady = true;
        }

        static void TearDownTestSuite()
        {
            if (s_RuntimeReady)
                ScriptEngine::Shutdown();
            s_RuntimeReady = false;
        }

        void SetUp() override
        {
            ASSERT_TRUE(s_RuntimeReady);
            KestrelSceneTest::SetUp();
            ScriptEngine::OnRuntimeStart(m_Scene.Raw());
        }

        void TearDown() override
        {
            if (s_RuntimeReady)
                ScriptEngine::OnRuntimeStop();
            KestrelSceneTest::TearDown();
        }

        inline static bool s_RuntimeReady = false;
    };

    TEST_F(KestrelProbeScript, TheGeneratedComponentClassAndTheSelfTestScriptExistInTheProjectAssembly)
    {
        EXPECT_TRUE(ScriptEngine::EntityClassExists("Kestrel.ProbeSelfTest"));
        // The generated, read-only class for the module's component: without it C#
        // could not even ask whether an entity has the component.
        EXPECT_NE(ScriptEngine::GetAppAssemblyImage(), nullptr);
    }

    TEST_F(KestrelProbeScript, ACSharpCommandIsValidatedAppliedAndReadBackThroughTheView)
    {
        Entity probe = m_Scene->CreateEntity("Probe");
        probe.AddComponent<KestrelProbeComponent>().Rate = 2.0f;
        probe.AddComponent<ScriptComponent>().ClassName = "Kestrel.ProbeSelfTest";
        const UUID id = probe.GetUUID();

        // OnCreate: the script reads the generated component class, submits an
        // invalid rate, then RequestedRate (5).
        ScriptEngine::OnCreateEntity(probe);
        Ref<ScriptInstance> script = ScriptEngine::GetEntityScriptInstance(id);
        ASSERT_TRUE(script) << "Kestrel.ProbeSelfTest was not instantiated";

        EXPECT_TRUE(script->GetFieldValue<bool>("HasProbe"));
        EXPECT_FLOAT_EQ(script->GetFieldValue<f32>("AuthoredRate"), 2.0f) << "the generated getter reads the native component";
        EXPECT_TRUE(script->GetFieldValue<bool>("InvalidRefused"));
        EXPECT_TRUE(script->GetFieldValue<bool>("InvalidRefusalExplained")) << "a refusal carries the module's reason to C#";
        EXPECT_TRUE(script->GetFieldValue<bool>("ValidAccepted"));

        // Submitting changed nothing yet: C# has no way to write the component.
        EXPECT_FLOAT_EQ(probe.GetComponent<KestrelProbeComponent>().Rate, 2.0f);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetRefusedCount(), 1u);

        // Step 1: the command point applies the rate, the probe simulates with it and
        // the view is published. Step 2: the script's OnUpdate reads that view.
        RunFrames(2);

        EXPECT_FLOAT_EQ(probe.GetComponent<KestrelProbeComponent>().Rate, 5.0f);
        EXPECT_EQ(script->GetFieldValue<i32>("ValidStatus"), static_cast<i32>(GameCommandStatus::Applied));
        EXPECT_EQ(script->GetFieldValue<i32>("SeenRows"), 1);
        EXPECT_TRUE(script->GetFieldValue<bool>("SeenSelf"));
        EXPECT_FLOAT_EQ(script->GetFieldValue<f32>("SeenRate"), 5.0f);
        EXPECT_EQ(script->GetFieldValue<i32>("SeenTicks"), 1) << "the script reads the view published by the previous step";
        EXPECT_NEAR(script->GetFieldValue<f32>("SeenAccumulated"), 5.0f * kStep, 1.0e-5f);
    }
#else
    TEST(KestrelProbeScript, ACSharpCommandIsValidatedAppliedAndReadBackThroughTheView)
    {
        GTEST_SKIP() << "C# scripting is not part of this build (OLO_ENABLE_CSHARP_SCRIPTING=0), so there is no script "
                        "runtime to drive; the native half of the contract is KestrelProbeCommand";
    }
#endif
} // namespace Kestrel::Tests
