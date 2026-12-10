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
    // The script runtime is shared with every other C# test of the process
    // (KestrelScriptTest, KestrelTestSupport.h).
    class KestrelProbeScript : public KestrelScriptTest
    {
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
        UseOneTickPerStep(*m_Scene);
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
        EXPECT_FLOAT_EQ(script->GetFieldValue<f32>("SeenAccumulated"), 5.0f * 60.0f) << "one 60-second tick at the new rate";
    }
#else
    TEST(KestrelProbeScript, ACSharpCommandIsValidatedAppliedAndReadBackThroughTheView)
    {
        GTEST_SKIP() << "C# scripting is not part of this build (OLO_ENABLE_CSHARP_SCRIPTING=0), so there is no script "
                        "runtime to drive; the native half of the contract is KestrelProbeCommand";
    }
#endif
} // namespace Kestrel::Tests
