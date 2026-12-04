#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
// =============================================================================
// GameCommandPointTest — Functional Test.
//
// Cross-subsystem seam under test:
//   GameCommandQueue x Scene::OnUpdateRuntime (the command points in
//   SimulateRuntimeStep and on a paused frame) x the native game module's
//   validator and apply function (issue #1731).
//
// The queue's own rules (validate, queue, refuse with a reason) are unit-tested in
// GameModule/GameModuleTest.cpp by calling ApplyPending directly. What only a real
// tick can show is WHERE the scene applies the queue, and the two ways that breaks
// without any unit test noticing:
//
//  * the command point is missing from the step, so an accepted command stays
//    queued forever while every direct ApplyPending test stays green;
//  * the command point exists only inside the step, so a command issued while the
//    simulation is paused (the one that unpauses, a build order placed during a
//    pause) never lands.
//
// The module is one the test defines (GameModuleTestModule.h): this binary is
// never linked with a real game module.
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "GameModule/GameModuleTestModule.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"

using namespace OloEngine;
using namespace OloEngine::Functional;
using namespace OloEngine::Tests;

class GameCommandPointTest : public FunctionalTest
{
  protected:
    void BuildScene() override
    {
        ASSERT_TRUE(m_Module.IsInstalled());
        m_Counter = GetScene().CreateEntity("Counter");
        m_Counter.AddComponent<GameModuleTestCounter>().Step = 1.0f;
    }

    GameCommandReceipt SetStep(f32 step)
    {
        return GetScene().GetGameState().Commands.Submit(GetScene(), kTestGameCommand,
                                                         GameModuleTestSetStep{ m_Counter.GetUUID(), step, 0 });
    }

    GameModuleHost::ScopedModuleForTesting m_Module{ kTestGameModule, &RegisterTestGameModule };
    Entity m_Counter;
};

TEST_F(GameCommandPointTest, AnAcceptedCommandIsAppliedByTheNextSimulationStep)
{
    GameCommandQueue& commands = GetScene().GetGameState().Commands;
    const GameCommandReceipt receipt = SetStep(8.0f);
    ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
    EXPECT_FLOAT_EQ(m_Counter.GetComponent<GameModuleTestCounter>().Step, 1.0f) << "submit must not change state";
    EXPECT_EQ(commands.GetOutcome(receipt.Id).Status, GameCommandStatus::Queued);

    RunFrames(1);

    EXPECT_EQ(commands.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
    EXPECT_EQ(commands.GetPendingCount(), 0u);
    EXPECT_FLOAT_EQ(m_Counter.GetComponent<GameModuleTestCounter>().Step, 8.0f);
}

TEST_F(GameCommandPointTest, ACommandIssuedWhileTheSimulationIsPausedStillLands)
{
    GetScene().SetPaused(true);
    const GameCommandReceipt receipt = SetStep(3.0f);
    ASSERT_TRUE(receipt.Accepted) << receipt.Reason;

    RunFrames(1); // a paused frame: no simulation step runs

    EXPECT_EQ(GetScene().GetGameState().Commands.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied);
    EXPECT_FLOAT_EQ(m_Counter.GetComponent<GameModuleTestCounter>().Step, 3.0f);
    EXPECT_EQ(GetScene().GetSimulationTick(), 0u) << "the paused frame must not have simulated";
}
