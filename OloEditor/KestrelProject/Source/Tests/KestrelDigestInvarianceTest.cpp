// G-17 and constitution principle 5, measured through the state digest (issue
// #1841): the camera, the presentation settings, the frame rate and the path a
// scene took into simulation (the editor's Play copy or the server's scene-file
// load) never change the simulated state. One world is simulated to the same
// tick under every combination; every digest must be equal. A negative control
// changes the one input that IS configuration (the fixed step) and must differ.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Probe/KestrelProbeComponent.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Asset/AssetSerializer.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <gtest/gtest.h>

#include <array>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr u64 kTargetTick = 240; // four simulated seconds at 60 Hz
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        struct CameraPose
        {
            const char* Name;
            glm::vec3 Position;
            glm::vec3 RotationRadians;
            f32 VerticalFovRadians;
        };
        const std::array<CameraPose, 2> kCameras = { {
            { "overview", { 0.0f, 2000.0f, 0.0f }, { -1.5f, 0.0f, 0.0f }, 1.0f },
            { "close-up", { 12.0f, 1.8f, -4.0f }, { 0.1f, 2.4f, 0.0f }, 0.35f },
        } };

        struct Presentation
        {
            const char* Name;
            void (*Apply)(Scene& scene);
        };
        const std::array<Presentation, 2> kPresentations = { {
            { "defaults", [](Scene&) {} },
            { "high", [](Scene& scene)
              {
                  PostProcessSettings& post = scene.GetPostProcessSettings();
                  post.BloomEnabled = true;
                  post.FXAAEnabled = true;
                  post.VignetteEnabled = true;
                  post.Exposure = 3.0f;
                  post.Upscale = UpscaleMode::Quality;
                  scene.GetFogSettings().Enabled = true;
              } },
        } };

        // Frame times, cycled. Every pattern is a real pacing a player's machine
        // produces: steady 30, 60 and 144 Hz, and an irregular one with hitches.
        struct FramePacing
        {
            const char* Name;
            std::vector<f32> FrameSeconds;
        };
        const std::vector<FramePacing> kPacings = {
            { "30 Hz", { 1.0f / 30.0f } },
            { "60 Hz", { 1.0f / 60.0f } },
            { "144 Hz", { 1.0f / 144.0f } },
            { "irregular", { 1.0f / 20.0f, 1.0f / 240.0f, 1.0f / 90.0f, 1.0f / 33.0f, 1.0f / 500.0f, 1.0f / 61.0f } },
        };

        // The authored world: a seed and 64 probes on fixed ids. Fixed ids, so two
        // independently built copies are the same world.
        void BuildWorld(Scene& scene)
        {
            Entity world = scene.CreateEntityWithUUID(UUID(18410000), "World");
            world.AddComponent<KestrelSimulationComponent>().WorldSeed = 0xC0FFEEull;
            for (u32 i = 0; i < 64; ++i)
            {
                Entity probe = scene.CreateEntityWithUUID(UUID(18410100 + i), std::format("Probe {}", i));
                probe.AddComponent<KestrelProbeComponent>().Rate = 0.5f + 7.25f * static_cast<f32>(i % 9);
            }
        }

        void AddCamera(Scene& scene, const CameraPose& pose)
        {
            Entity camera = scene.CreateEntityWithUUID(UUID(18419999), "Camera");
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = pose.Position;
            transform.SetRotationEuler(pose.RotationRadians);
            auto& component = camera.AddComponent<CameraComponent>();
            component.Primary = true;
            component.Camera.SetPerspectiveVerticalFOV(pose.VerticalFovRadians);
        }

        // Drives the host loop the editor, runtime and server use
        // (OnUpdateRuntimeFixed) with the given pacing until the simulation has
        // run exactly `target` steps. Near the target it switches to half-step
        // frames, which run at most one step each, so no pacing overshoots.
        void SimulateTo(Scene& scene, const FramePacing& pacing, f32 fixedStep, u64 target)
        {
            sizet frame = 0;
            while (scene.GetSimulationTick() < target)
            {
                const bool nearTarget = target - scene.GetSimulationTick() < 8;
                const f32 frameSeconds = nearTarget ? fixedStep * 0.5f : pacing.FrameSeconds[frame++ % pacing.FrameSeconds.size()];
                scene.OnUpdateRuntimeFixed(Timestep{ frameSeconds }, fixedStep);
            }
        }

        Ref<Scene> NewHeadlessScene()
        {
            Ref<Scene> scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            return scene;
        }
    } // namespace

    using KestrelDigestInvariance = KestrelSceneTest;

    // Two cameras x two presentation settings x four frame pacings: sixteen runs
    // of one world to tick 240, one digest.
    TEST_F(KestrelDigestInvariance, CameraPresentationAndFrameRateNeverChangeTheDigest)
    {
        std::string reference;
        std::string referenceName;
        u32 runs = 0;
        for (const CameraPose& camera : kCameras)
        {
            for (const Presentation& presentation : kPresentations)
            {
                for (const FramePacing& pacing : kPacings)
                {
                    Ref<Scene> scene = NewHeadlessScene();
                    BuildWorld(*scene);
                    AddCamera(*scene, camera);
                    presentation.Apply(*scene);
                    SimulateTo(*scene, pacing, kFixedStep, kTargetTick);
                    ASSERT_EQ(scene->GetSimulationTick(), kTargetTick);

                    const std::string name = std::format("{} camera, {} presentation, {}", camera.Name, presentation.Name, pacing.Name);
                    const std::string digest = StateDigest::Compute(*scene).ToString();
                    if (reference.empty())
                    {
                        reference = digest;
                        referenceName = name;
                    }
                    EXPECT_EQ(digest, reference) << name << " differs from " << referenceName;
                    ++runs;
                }
            }
        }
        EXPECT_EQ(runs, 16u);
        std::cout << "[KestrelDigestInvariance] 16 runs to tick " << kTargetTick << ": " << reference << "\n";
    }

    // The editor plays a COPY of the edit scene (Scene::Copy); the dedicated
    // server LOADS the scene file. Both enter simulation with the same state and
    // must reach the same digest.
    //
    TEST_F(KestrelDigestInvariance, TheEditorPlayCopyAndTheServerSceneLoadReachTheSameDigest)
    {
        BuildWorld(*m_Scene);
        AddCamera(*m_Scene, kCameras[0]);
        const UUID parcelId(18410200);
        m_Scene->CreateEntityWithUUID(parcelId, "Terrain").AddComponent<TerrainComponent>();
        auto& site = m_Scene->CreateEntityWithUUID(UUID(18410201), "Site").AddComponent<KestrelConstructionComponent>();
        site.Parcel = parcelId;
        site.OpeningCapital = 10'000;
        const std::string authored = StateDigest::Compute(*m_Scene).ToString();

        Ref<Scene> editorPlay = Scene::Copy(m_Scene);
        editorPlay->SetRenderingEnabled(false);
        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        Ref<Scene> serverLoad = NewHeadlessScene();
        ASSERT_TRUE(SceneSerializer(serverLoad).DeserializeFromYAML(yaml));

        EXPECT_EQ(StateDigest::Compute(*editorPlay).ToString(), authored) << "entering Play changes no simulated state";
        EXPECT_EQ(StateDigest::Compute(*serverLoad).ToString(), authored) << "the scene file holds the whole starting state";

        // Both then start a new world the one way there is (NewWorld, as
        // Scene::OnRuntimeStart does): the opening book from the site's capital.
        editorPlay->PrepareNewGameWorld({});
        serverLoad->PrepareNewGameWorld({});
        EXPECT_EQ(StateDigest::Compute(*editorPlay).ToString(), StateDigest::Compute(*serverLoad).ToString());

        auto& rendererTerrain = editorPlay->GetEntityByUUID(parcelId).GetComponent<TerrainComponent>();
        TArray<f32> heights;
        heights.Init(1.0f, 4);
        rendererTerrain.m_TerrainData = TerrainData::FromCPUHeights(2, std::move(heights));
        rendererTerrain.m_TerrainData->MarkGPUModified();
        editorPlay->OnUpdateRuntime(Timestep{ kFixedStep });
        serverLoad->OnUpdateRuntime(Timestep{ kFixedStep });
        ASSERT_TRUE(Construction::Find(*serverLoad)->TerrainFingerprint);
        EXPECT_EQ(Construction::Find(*editorPlay)->TerrainFingerprint, Construction::Find(*serverLoad)->TerrainFingerprint);
        EXPECT_EQ(StateDigest::Compute(*editorPlay), StateDigest::Compute(*serverLoad));

        Construction::PlacementCommand command;
        command.Definition = ContentRef::FromId("kestrel.building.hut");
        const auto database = Content::ForScene(*serverLoad);
        ASSERT_TRUE(database);
        const auto* definition = database->Find(command.Definition);
        ASSERT_NE(definition, nullptr);
        command.QuotedCost = definition->GetInteger("Cost").value();
        command.X = -30.0f;
        command.Z = 30.0f;
        const auto outside = [&command](Scene& scene)
        { return scene.GetGameState().Commands.Submit(scene, Construction::kPlace, command); };
        const auto editorRefusal = outside(*editorPlay);
        const auto serverRefusal = outside(*serverLoad);
        EXPECT_FALSE(editorRefusal.Accepted);
        EXPECT_FALSE(serverRefusal.Accepted);
        EXPECT_EQ(editorRefusal.Reason, serverRefusal.Reason);
        command.X = 30.0f;
        const auto editorReceipt = outside(*editorPlay);
        const auto serverReceipt = outside(*serverLoad);
        ASSERT_TRUE(editorReceipt.Accepted) << editorReceipt.Reason;
        ASSERT_TRUE(serverReceipt.Accepted) << serverReceipt.Reason;

        SimulateTo(*editorPlay, kPacings[2], kFixedStep, kTargetTick); // the editor at a 144 Hz display
        SimulateTo(*serverLoad, kPacings[1], kFixedStep, kTargetTick); // the server at its tick rate
        EXPECT_EQ(editorPlay->GetGameState().Commands.GetOutcome(editorReceipt.Id).Status, GameCommandStatus::Applied);
        EXPECT_EQ(serverLoad->GetGameState().Commands.GetOutcome(serverReceipt.Id).Status, GameCommandStatus::Applied);
        EXPECT_FALSE(rendererTerrain.m_TerrainData->HasCurrentCPUHeights());
        EXPECT_EQ(StateDigest::Compute(*editorPlay).ToString(), StateDigest::Compute(*serverLoad).ToString());
    }

    // The authored starting state (the world seed above all) reaches the digest
    // identically from memory, from the scene file and from the cooked scene an
    // asset pack ships, so a packaged server starts from the editor's state.
    TEST_F(KestrelDigestInvariance, TheSceneFileAndTheCookedSceneCarryTheWholeStartingState)
    {
        BuildWorld(*m_Scene);
        const GameStateDigest authored = StateDigest::Compute(*m_Scene);

        Ref<Scene> fromYaml = NewHeadlessScene();
        ASSERT_TRUE(SceneSerializer(fromYaml).DeserializeFromYAML(SceneSerializer(m_Scene).SerializeToYAML()));
        EXPECT_EQ(StateDigest::Compute(*fromYaml), authored) << "scene YAML";

        const SceneAssetSerializer cookedSerializer;
        const std::string cooked = cookedSerializer.SerializeToString(m_Scene);
        EXPECT_NE(cooked.find("KestrelSimulationComponent"), std::string::npos);
        Ref<Scene> fromCooked = NewHeadlessScene();
        ASSERT_TRUE(cookedSerializer.DeserializeFromString(cooked, fromCooked));
        EXPECT_EQ(StateDigest::Compute(*fromCooked), authored) << "cooked scene (asset pack)";

        // Control: the seed is in the digest, so a scene that lost it would differ.
        Simulation::Find(*fromCooked)->WorldSeed ^= 1u;
        EXPECT_NE(StateDigest::Compute(*fromCooked), authored);
    }

    // Negative control: the fixed step IS configuration (Application's fixed
    // timestep), and comparison semantics only promise equality for the same
    // configuration. After the same number of engine steps, a longer step has
    // reached a later simulated instant, so the state must differ, or the tests
    // above would pass on a digest that sees nothing. (State follows simulated
    // time only, D-4: the step changes it through the instant it reaches.)
    TEST_F(KestrelDigestInvariance, AnotherFixedStepIsAnotherConfigurationAndDiffers)
    {
        constexpr u64 kSteps = 300; // 300 s at 60 Hz and 360 s at 50 Hz, on the 60 s tick grid
        Ref<Scene> at60 = NewHeadlessScene();
        BuildWorld(*at60);
        SimulateTo(*at60, kPacings[1], kFixedStep, kSteps);
        Ref<Scene> at50 = NewHeadlessScene();
        BuildWorld(*at50);
        SimulateTo(*at50, kPacings[1], 1.0f / 50.0f, kSteps);
        ASSERT_NE(Clock::Now(*at60), Clock::Now(*at50));
        EXPECT_NE(StateDigest::Compute(*at60), StateDigest::Compute(*at50));
    }
} // namespace Kestrel::Tests
