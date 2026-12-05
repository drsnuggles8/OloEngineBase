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
// The same ticks carry the other half of "nothing outside the module writes its
// state": a script's entity lifetime requests (C#, Lua and visual scripts all queue
// through Scene::ScriptDestroyEntity / ScriptInstantiatePrefab) are refused when
// they would destroy or spawn module state, and still work for everything else.
//
// The module is one the test defines (GameModuleTestModule.h): this binary is
// never linked with a real game module.
// =============================================================================

#include "Functional/FunctionalTest.h"

#include "GameModule/GameModuleTestModule.h"
#include "UndoRedo/GameComponentCommands.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Prefab.h"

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

// The inspector's no-history path (Play / Simulate) adds a module component the
// prefab does not have to an instance: the command records the added override,
// so the next update from the prefab keeps the component instead of removing it.
TEST_F(GameCommandPointTest, AComponentAddedToAPrefabInstanceWithoutHistorySurvivesAPrefabUpdate)
{
    EnableAssetManager({});
    GameModuleHost::SetRequiredModule(kTestGameModule); // the staged project names no module
    Entity source = GetScene().CreateEntity("PlainSource");
    auto prefab = Ref<Prefab>::Create();
    ASSERT_NE(static_cast<u64>(AssetManager::AddMemoryOnlyAsset<Prefab>(prefab)), 0u);
    prefab->Create(source, /*serialize=*/false);
    GetScene().DestroyEntityAndChildren(source);

    Entity instance = prefab->Instantiate(GetScene());
    ASSERT_TRUE(instance);
    ASSERT_TRUE(instance.HasComponent<PrefabComponent>());
    ASSERT_FALSE(instance.HasComponent<GameModuleTestCounter>());
    const GameComponentInfo* info = GameModuleHost::FindActiveComponent("GameModuleTestCounter");
    ASSERT_NE(info, nullptr);

    MakeAddGameComponentCommand(GetSceneRef(), instance, *info)->Execute(); // no history
    ASSERT_TRUE(instance.HasComponent<GameModuleTestCounter>());
    EXPECT_TRUE(instance.GetComponent<PrefabComponent>().IsComponentAdded("GameModuleTestCounter"));

    prefab->UpdateInstanceFromPrefab(instance);
    EXPECT_TRUE(instance.HasComponent<GameModuleTestCounter>()) << "the prefab update removed the added component";
}

TEST_F(GameCommandPointTest, AScriptCannotDestroyOrSpawnModuleStateButStillManagesOtherEntities)
{
    Entity parent = GetScene().CreateEntity("Parent");
    m_Counter.SetParent(parent);
    Entity plain = GetScene().CreateEntity("Plain");
    const UUID counterId = m_Counter.GetUUID();
    const UUID parentId = parent.GetUUID();
    const UUID plainId = plain.GetUUID();

    GetScene().ScriptDestroyEntity(counterId);
    GetScene().ScriptDestroyEntity(parentId); // its child carries module state
    GetScene().ScriptDestroyEntity(plainId);
    RunFrames(1);

    EXPECT_TRUE(GetScene().TryGetEntityWithUUID(counterId).has_value()) << "a script destroyed module state";
    EXPECT_TRUE(GetScene().TryGetEntityWithUUID(parentId).has_value()) << "a script destroyed a module entity's parent";
    EXPECT_FALSE(GetScene().TryGetEntityWithUUID(plainId).has_value()) << "an ordinary entity must stay destroyable";

    // Prefabs: one that carries the module's component, one that does not.
    EnableAssetManager({});
    GameModuleHost::SetRequiredModule(kTestGameModule); // the staged project names no module
    ASSERT_NE(GameModuleHost::GetActive(), nullptr);
    const auto makePrefab = [this](bool withCounter)
    {
        Entity source = GetScene().CreateEntity(withCounter ? "CounterSource" : "PlainSource");
        if (withCounter)
            source.AddComponent<GameModuleTestCounter>().Step = 4.0f;
        auto prefab = Ref<Prefab>::Create();
        const AssetHandle handle = AssetManager::AddMemoryOnlyAsset<Prefab>(prefab);
        prefab->Create(source, /*serialize=*/false);
        GetScene().DestroyEntityAndChildren(source);
        return handle;
    };
    const AssetHandle counterPrefab = makePrefab(true);
    const AssetHandle plainPrefab = makePrefab(false);
    ASSERT_NE(static_cast<u64>(counterPrefab), 0u);

    const UUID refused = GetScene().ScriptInstantiatePrefab(counterPrefab, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
    const UUID spawned = GetScene().ScriptInstantiatePrefab(plainPrefab, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f));
    RunFrames(1);

    EXPECT_FALSE(GetScene().TryGetEntityWithUUID(refused).has_value()) << "a script spawned module state from a prefab";
    EXPECT_FALSE(GetScene().IsEntityLiveForScripts(refused)) << "the refused spawn must not stay pending";
    EXPECT_TRUE(GetScene().TryGetEntityWithUUID(spawned).has_value()) << "an ordinary prefab must still spawn";
    sizet counters = 0;
    for ([[maybe_unused]] const auto entity : GetScene().GetAllEntitiesWith<GameModuleTestCounter>())
        ++counters;
    EXPECT_EQ(counters, 1u) << "only the original counter may exist";
}
