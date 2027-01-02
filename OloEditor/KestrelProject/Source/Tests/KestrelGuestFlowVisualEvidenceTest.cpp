// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of the Guests overlay and the lift panel's queue section (#1861) on
// the real start scene: First Descent's rope tow and piste with more guests than the tow carries,
// from the camera's opening distance and from strategy distance, with the overlay off as control.
// Run in its own process with OLO_KESTREL_GUEST_FLOW_VISUAL=gl or vulkan. No window is shown. The
// PNGs (KestrelGuestFlow_<Backend>_<View>.png) go to git-ignored OloEditor/assets/tests/visual/;
// look at them: the assertions only say that the overlay drew something.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        // Pixels that differ by more than 24 in the middle of the frame, clear of every panel.
        u64 TerrainPixelsChanged(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            u64 count = 0;
            for (u32 y = 120; y < 860; ++y)
            {
                for (u32 x = 400; x < 1'060; ++x)
                {
                    const sizet at = (static_cast<sizet>(y) * kCaptureWidth + x) * 4;
                    int most = 0;
                    for (sizet c = 0; c < 3; ++c)
                        most = std::max(most, std::abs(static_cast<int>(a[at + c]) - static_cast<int>(b[at + c])));
                    count += most > 24 ? 1u : 0u;
                }
            }
            return count;
        }
    } // namespace

    TEST(KestrelGuestFlowVisualEvidence, ACongestedFirstDescentFromNearAndFromStrategyDistance)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_GUEST_FLOW_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_GUEST_FLOW_VISUAL=gl or vulkan to capture the guest flow overlay";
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL guest flow capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        // Midwinter: without the snow of the autumn before it the run closes and nobody queues (#2169).
        auto start = World::MidwinterStart();
        start["opening_capital_minor"] = 10'000'000; // enough for a second tow
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = start });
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

        // The player's first morning: a tow and its piste, built, tested and opened.
        frame();
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 liftId = Construction::Find(*scene)->Records[0].Id;
        const auto built = LiftTool::FindBuilt(*scene, liftId);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 pisteId = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ liftId }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ liftId }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ pisteId }));

        // More visitors than 600 seats an hour carry without a queue.
        Guests::DemandArrivalBatch crowd;
        crowd.AccessNode = built->Bottom;
        crowd.Tier = 2;
        crowd.Count = 260;
        crowd.DayPassPrice = 1;
        crowd.WindowFrom = Clock::Now(*scene) + 600;
        crowd.WindowTo = crowd.WindowFrom + 3'600;
        ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 200u);
        ASSERT_NO_FATAL_FAILURE(runUntil(10 * 3'600 + 30 * 60));
        // The clock jumped, and the shown sun follows at its own pace. A picture before it arrives is too
        // dark, and the light then changed between a view and its control.
        for (u32 i = 0; i < 1'000 && clock.Rate.SolarHandoff; ++i)
            frame();
        ASSERT_FALSE(clock.Rate.SolarHandoff);
        const auto flow = GuestFlow::ReadLift(*scene, built->Segment);
        ASSERT_TRUE(flow);
        ASSERT_GT(flow->Waiting, 50u) << "the view must show a queue to explain";
        std::cout << "[GuestFlow] " << flow->Waiting << " waiting, " << flow->WaitSeconds << " s, " << GuestFlow::DescribeQueue(*flow) << '\n';

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* assertStageReady = checks.GetMethod("AssertVisualStageReady", 1);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(assertStageReady, nullptr);
        struct Shot
        {
            std::vector<u8> Pixels;
            glm::mat4 Camera{ 0.0f };
        };
        const auto capture = [&](const char* view, i32 theme, i32 stage) -> Shot
        {
            u64 lift = liftId;
            void* args[3] = { &lift, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, args, &threw);
            EXPECT_FALSE(threw) << view;
            for (int i = 0; i < 4; ++i)
                frame();
            void* ready[1] = { &stage };
            (void)checks.InvokeMethod(nullptr, assertStageReady, ready, &threw);
            EXPECT_FALSE(threw) << "panel state diverged for " << view;
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i) // until the exposure has settled on the view
            {
                device.Frame([&]
                             {
                    // The lifts, guests and station signs: the module's frame presentation needs a
                    // running application, which this process has not.
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
                    frame(); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelGuestFlow_" + backend + "_" + view + ".png");
            std::cout << "[GuestFlow] " << path.string() << '\n';
            const auto camera = scene->GetPrimaryCameraEntity();
            return { CaptureUIComposite(path), camera ? camera.GetComponent<TransformComponent>().GetTransform() : glm::mat4(0.0f) };
        };
        // Stages 9 and 10 of KestrelHud.SetVisualStage: the overlay with the lift's panel, near and
        // far; 11 and 12 the same views without it. Each stage sets the view anew and runs the same
        // frames, because a pointer resting at the window's corner pans the camera.
        const auto close = capture("Near", 0, 9);
        const auto closeOff = capture("NearOff", 0, 11);
        (void)capture("NearAlpineEnamel", 1, 9);
        (void)capture("NearTimberAndBrass", 2, 9);
        const auto distant = capture("StrategyDistance", 0, 10);
        const auto distantOff = capture("StrategyDistanceOff", 0, 12);
        ASSERT_FALSE(close.Pixels.empty() || closeOff.Pixels.empty() || distant.Pixels.empty() || distantOff.Pixels.empty());
        const auto sameView = [](const Shot& a, const Shot& b)
        {
            f32 most = 0.0f;
            for (i32 column = 0; column < 4; ++column)
                most = std::max(most, glm::length(a.Camera[column] - b.Camera[column]));
            return most < 0.01f;
        };
        ASSERT_TRUE(sameView(close, closeOff) && sameView(distant, distantOff)) << "the camera moved between a view and its control";
        ASSERT_FALSE(sameView(close, distant));
        const u64 closeChanged = TerrainPixelsChanged(close.Pixels, closeOff.Pixels);
        const u64 distantChanged = TerrainPixelsChanged(distant.Pixels, distantOff.Pixels);
        std::cout << "[GuestFlow] " << backend << " terrain pixels changed by the overlay: near " << closeChanged << ", strategy distance " << distantChanged << '\n';
        EXPECT_GT(closeChanged, 5'000u);
        EXPECT_GT(distantChanged, 5'000u);
        EXPECT_LT(distantChanged, closeChanged) << "further away the overlay covers less of the frame";

        // A second tow beside the first: its panel names where guests walk to.
        const std::array line{ glm::vec2(3'575.0f, -2'805.0f), glm::vec2(3'585.0f, -3'020.0f) };
        auto second = Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, line, 2.0f);
        const auto quote = Construction::QuotePlacement(*scene, second);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        second.QuotedCost = quote.Cost;
        second.Uses = quote.Required;
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, second));
        const auto said = Problems::OnFootFrom(*scene, liftId);
        std::cout << "[GuestFlow] " << said << '\n';
        EXPECT_FALSE(said.empty());
        (void)capture("OnFoot", 0, 9);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
