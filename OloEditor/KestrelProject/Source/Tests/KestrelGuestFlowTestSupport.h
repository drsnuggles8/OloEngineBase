#pragma once

// First Descent on the real start scene, for the guest flow tests (#1861): the player's
// first rope tow and piste, built with the player's commands, the piste still closed.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Simulation/FirstDescentLab.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <string_view>

namespace Kestrel::Tests
{
    template<typename T>
    void ApplyNow(OloEngine::Scene& scene, std::string_view command, const T& payload)
    {
        auto& commands = scene.GetGameState().Commands;
        const auto receipt = commands.Submit(scene, command, payload);
        ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
        scene.OnUpdateRuntime(OloEngine::Timestep{ 0.0f });
        const auto outcome = commands.GetOutcome(receipt.Id);
        ASSERT_EQ(outcome.Status, OloEngine::GameCommandStatus::Applied) << command << ": " << outcome.Reason;
    }

    inline void BuildFirstDescent(OloEngine::Ref<OloEngine::Scene>& scene, const OloEngine::GameNewWorldParams& start = BareJanuary())
    {
        ResetWaterSystems();
        scene = OloEngine::Scene::Create();
        ASSERT_TRUE(OloEngine::SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetRenderingEnabled(false);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(start);
        Clock::Ensure(*scene).Pacing.Speed = 0;
        scene->OnUpdateRuntime(OloEngine::Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto built = LiftTool::FindBuilt(*scene, Construction::Find(*scene)->Records[0].Id);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
    }
} // namespace Kestrel::Tests
