// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of a ski school at work (#1859) on the real start scene: First
// Descent's tow and piste, a ski school beside the bottom station, and its classes on the snow
// at half past nine, close to and with the piste around it, with the school's panel.
// Run in its own process with OLO_KESTREL_SKI_SCHOOL_VISUAL=gl or vulkan. No window is shown.
// The PNGs (KestrelSkiSchool_<Backend>_<View>.png) go to git-ignored
// OloEditor/assets/tests/visual/; look at them: the assertions only say that pupils stand where
// the camera looks and that the frame is not empty.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelSkiSchoolVisualEvidence, ClassesPractiseBesideTheSchoolOnTheStartScene)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_SKI_SCHOOL_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_SKI_SCHOOL_VISUAL=gl or vulkan to capture the ski school";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";

        const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
        struct RestoreCwd
        {
            std::filesystem::path Path = std::filesystem::current_path();
            ~RestoreCwd()
            {
                std::error_code ignored;
                std::filesystem::current_path(Path, ignored);
            }
        } restoreCwd;
        std::filesystem::current_path(editorRoot);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL ski school capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());
        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        // Midwinter, with the snow of the autumn before it: runs need it to open (#2169).
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        // The scene's own exposure and tone curve, as the game applies them.
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };

        auto& clock = *Clock::Find(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        const auto frame = [&]
        { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); };
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            frame();
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        const auto runUntil = [&](u64 second)
        {
            apply(Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 });
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < second; ++i)
                frame();
            ASSERT_EQ(Clock::Now(*scene), second);
        };

        frame();
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { 1950, 1 }, 1'000'000), Ledger::PostingError::None);
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records[0].Id;
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 piste = Construction::Find(*scene)->Records.Last().Id;
        const auto cost = GameModuleHost::GetActiveContent()->Database->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
        ASSERT_NO_FATAL_FAILURE(apply(Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), cost }));
        auto place = FirstDescent::Restaurant(*scene); // ground that takes the larger restaurant takes the school
        place.Definition = ContentRef::FromId(SkiSchool::kBuilding);
        place.QuotedCost = Construction::QuotePlacement(*scene, place).Cost;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, place));
        const u64 school = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(SkiSchool::kSetInstructorsCommand, SkiSchool::SetInstructorsCommand{ school, 3, 0 }));
        for (const u64 object : { lift, school })
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ object }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        for (const u64 object : { lift, piste, school })
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ object }));

        // Beginners enough to fill three groups.
        Guests::DemandArrivalBatch crowd;
        crowd.AccessNode = built->Bottom;
        crowd.Tier = 1;
        crowd.Count = 90;
        crowd.DayPassPrice = 1;
        crowd.WindowFrom = Clock::Now(*scene) + 600;
        crowd.WindowTo = crowd.WindowFrom + 1'200;
        ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 60u);
        ASSERT_NO_FATAL_FAILURE(runUntil(9 * 3'600 + 30 * 60));
        const auto& standing = SkiSchool::SchoolsOf(*scene)[0];
        std::cout << "[SkiSchool] " << standing.Today.Learning << " pupils, " << standing.Today.NoPlace << " without a place, status "
                  << static_cast<u32>(SkiSchool::StatusAt(*scene, standing, Clock::Now(*scene))) << '\n';
        ASSERT_GT(standing.Today.Learning, 8u) << "the view must show more than one group";
        const glm::vec3 centre = standing.Center;
        // Construction draws its buildings only for a running application: the same model, placed
        // as it places it.
        {
            const auto* definition = GameModuleHost::GetActiveContent()->Database->Find(SkiSchool::kBuilding);
            const auto model = AssetManager::GetAsset<MeshSource>(AssetHandle(std::stoull(std::string(definition->GetString("Mesh").value()))));
            ASSERT_TRUE(model);
            auto building = scene->CreateEntity("Ski school in the picture");
            building.AddComponent<MeshComponent>(model);
            auto& at = building.GetComponent<TransformComponent>();
            at.Translation = scene->AbsoluteToRebased(centre) - glm::vec3(0.0f, standing.Size.y * 0.5f, 0.0f);
            at.Scale = standing.Size / glm::vec3(definition->GetVec3("Size").value());
        }

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* assertStageReady = checks.GetMethod("AssertVisualStageReady", 1);
        MonoMethod* lookAt = checks.GetMethod("LookAt", 4);
        ASSERT_NE(lookAt, nullptr);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(assertStageReady, nullptr);
        for (const auto& [view, stage] : { std::pair{ "Near", 19 }, std::pair{ "WithThePiste", 20 } })
        {
            SCOPED_TRACE(view);
            u64 selected = school;
            i32 theme = 0, wanted = stage;
            void* args[3] = { &selected, &theme, &wanted };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, args, &threw);
            ASSERT_FALSE(threw);
            // Every frame: at the screen's edge the hidden cursor pans the camera away.
            f32 distance = stage == 19 ? 75.0f : 300.0f;
            const auto aim = [&]
            {
                glm::vec3 at = centre;
                void* place[4] = { &at.x, &at.y, &at.z, &distance };
                (void)checks.InvokeMethod(nullptr, lookAt, place, &threw);
                ASSERT_FALSE(threw);
            };
            for (int i = 0; i < 4; ++i)
            {
                aim();
                frame();
            }
            void* ready[1] = { &wanted };
            (void)checks.InvokeMethod(nullptr, assertStageReady, ready, &threw);
            ASSERT_FALSE(threw) << "panel state diverged";
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i) // until the exposure has settled on the new view
            {
                aim();
                device.Frame([&]
                             {
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
                    frame(); });
            }
            scene->SetRenderingEnabled(false);

            u32 beside = 0;
            for (const auto& members : GuestCrowd::Members(*scene))
            {
                for (const auto& member : members)
                {
                    const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    beside += glm::distance(glm::vec2(at.x, at.z), glm::vec2(centre.x, centre.z)) < 60.0f ? 1u : 0u;
                }
            }
            EXPECT_GE(beside, standing.Today.Learning) << "every pupil is drawn beside the school";
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelSkiSchool_" + backend + "_" + view + ".png");
            std::cout << "[SkiSchool] " << path.string() << '\n';
            const auto pixels = CaptureUIComposite(path);
            ASSERT_FALSE(pixels.empty());
            EXPECT_GT(MeanLuminance(pixels, 400, 120, 1'060, 860), 10.0) << "an empty frame";
        }
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
