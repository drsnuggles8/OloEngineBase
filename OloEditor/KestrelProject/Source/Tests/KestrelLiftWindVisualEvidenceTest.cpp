// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of a lift in strong wind (#1864) on the real start scene: running
// slower, stopped, the message in the feed and the row in the problem list, the sign over its station near and from
// strategy distance beside that of a closed lift, and the tool's line about the wind while
// a lift is planned on the first slope and up an open ridge. Run in its own process with
// OLO_KESTREL_LIFT_WIND_VISUAL=gl or vulkan. No window is shown. The PNGs
// (KestrelLiftWind_<Backend>_<View>.png) go to git-ignored OloEditor/assets/tests/visual/; look at them.

#include "OloEnginePCH.h"

#include "KestrelLiftWindTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelLiftWindVisualEvidence, ALiftSlowsAndStopsAndThePlacingToolSaysHowOften)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_LIFT_WIND_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_LIFT_WIND_VISUAL=gl or vulkan to capture a lift in strong wind";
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL lift wind capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        // Late enough for the chairlift.
        auto data = World::MidwinterStart();
        data["clock_start_year"] = 1958;
        data["opening_capital_minor"] = 10'000'000; // the research, the tow and its piste
        // Midwinter: without the snow of the autumn before it the run closes and nobody queues (#2169).
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = data });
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
        for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift" })
        {
            const auto* definition = GameModuleHost::GetActiveContent()->Database->Find(tech);
            ASSERT_NE(definition, nullptr) << tech;
            ASSERT_NO_FATAL_FAILURE(apply(Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), definition->GetInteger("ResearchCost").value_or(0) }));
        }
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

        // A storm today that slows the tow for a while before it stops it.
        const auto& tow = *Lifts::FindLift(*Lifts::Find(*scene), built->Segment);
        const auto machine = Lifts::MachineOf(*GameModuleHost::GetActiveContent()->Database->Find(tow.Type.ToView()));
        ASSERT_TRUE(machine);
        const u64 midnight = Clock::Now(*scene) - Clock::Now(*scene) % kSecondsPerDay;
        auto& day = Weather::Find(*scene)->Today;
        u64 slows = 0, stops = 0;
        for (u32 tries = 0; tries < 4'000; ++tries)
        {
            day.Station.WindDirection = day.Summit.WindDirection = static_cast<u8>(tries % 8);
            day.Station.GustMetresPerSecond = day.Summit.GustMetresPerSecond = 28.0f + 0.005f * static_cast<f32>(tries);
            slows = stops = 0;
            for (u64 at = midnight + 8 * 3'600; at <= midnight + 15 * 3'600 && stops == 0; at += LiftWind::kStepSeconds)
            {
                const u32 gust = LiftWind::GustAt(*scene, tow, at);
                if (gust >= machine->StopWind)
                    stops = at;
                else if (gust >= machine->SlowWind && slows == 0)
                    slows = at;
            }
            if (slows >= midnight + 9 * 3'600 + 1'800 && stops >= slows + 1'200)
                break;
            slows = stops = 0;
        }
        ASSERT_GT(stops, 0u) << "no such storm";

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* planLift = checks.GetMethod("PlanLift", 5);
        MonoMethod* lookAt = checks.GetMethod("LookAt", 4);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(planLift, nullptr);
        ASSERT_NE(lookAt, nullptr);
        const auto stage = [&](i32 which)
        {
            u64 lift = liftId;
            i32 theme = 0;
            void* args[3] = { &lift, &theme, &which };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, args, &threw);
            EXPECT_FALSE(threw) << which;
        };
        // Looks at the lift's valley station from so many metres away; the player's own view without.
        f32 distance = 0.0f;
        const auto aim = [&]
        {
            if (distance <= 0.0f)
                return;
            glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            f32 height = Construction::ReadGroundHeight(*scene, *Construction::Find(*scene), base).value_or(0.0f);
            void* args[4] = { &base.x, &height, &base.y, &distance };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, lookAt, args, &threw);
            EXPECT_FALSE(threw);
        };
        const auto capture = [&](const char* view)
        {
            aim();
            // The HUD reads the problems about once a second, and the exposure settles on the view.
            for (u32 i = 0; i < 1'000 && clock.Rate.SolarHandoff; ++i)
                frame();
            for (int i = 0; i < 90; ++i)
                frame();
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i)
            {
                aim();
                device.Frame([&]
                             {
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    frame(); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelLiftWind_" + backend + "_" + view + ".png");
            std::cout << "[LiftWind] " << path.string() << '\n';
            EXPECT_FALSE(CaptureUIComposite(path).empty()) << view;
        };
        const auto plan = [&](i32 chair, glm::vec2 from, glm::vec2 to)
        {
            stage(14);
            void* args[5] = { &chair, &from.x, &from.y, &to.x, &to.y };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, planLift, args, &threw);
            EXPECT_FALSE(threw);
        };

        ASSERT_NO_FATAL_FAILURE(runUntil(slows + 300));
        ASSERT_EQ(tow.SpeedPercent, 50u);
        stage(11); // the lift's panel, near
        capture("Slower");
        stage(14); // nothing open: the message of the stop comes into the feed by itself
        for (int i = 0; i < 90; ++i)
            frame();
        ASSERT_NO_FATAL_FAILURE(runUntil(stops + 60));
        ASSERT_EQ(Lifts::StatusOf(*scene, tow).State, Lifts::LiftState::Closing) << "its last riders are still on it";
        distance = 90.0f;
        capture("LastRiders"); // with the message
        distance = 0.0f;
        ASSERT_NO_FATAL_FAILURE(runUntil(stops + 1'200));
        ASSERT_EQ(Lifts::StatusOf(*scene, tow).Cause, Lifts::StopCause::Wind);
        stage(11);
        capture("Stopped");
        stage(13);
        capture("ProblemList");
        {
            struct RestoreAccessibility
            {
                AccessibilitySettings Before = Accessibility::Get();
                ~RestoreAccessibility()
                {
                    Accessibility::Set(Before);
                }
            } restore;
            auto large = restore.Before;
            large.UITextScale = 2.0f;
            Accessibility::Set(large);
            capture("ProblemListLargeText");
        }
        // The sign, and the one of a lift the player closed.
        const auto signs = [&](const char* close, const char* distant)
        {
            stage(14);
            distance = 90.0f;
            capture(close);
            distance = 1'200.0f;
            capture(distant);
            distance = 0.0f;
        };
        signs("SignNear", "SignFar");
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ liftId, Construction::Weather }));
        signs("ClosedByPlayerNear", "ClosedByPlayerFar");
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kSetClosures, Construction::ClosuresCommand{ liftId, 0 }));

        plan(0, FirstDescent::Metres(FirstDescent::kBase) + glm::vec2(60.0f, 0.0f), FirstDescent::Metres(FirstDescent::kTowTop) + glm::vec2(60.0f, 0.0f));
        capture("PlacingFirstSlope");
        // Up to the open ridge, or as near to it as the ground lets a chairlift be built.
        const auto ridge = OpenRidge(*Weather::Find(*scene)->Microclimate, *GeoReference::Find(*scene)).second;
        std::optional<std::array<glm::vec2, 2>> way;
        for (f32 off = 0.0f; off <= 600.0f && !way; off += 100.0f)
        {
            for (u32 step = 0; step < 512 && !way; ++step)
            {
                const glm::vec2 top = ridge + off * Climate::WindDirection(static_cast<u8>(step % 8));
                const glm::vec2 bottom = top + (250.0f + 50.0f * static_cast<f32>(step / 64)) * Climate::WindDirection(static_cast<u8>(step / 8 % 8));
                const std::array line{ bottom, top };
                if (Construction::QuotePlacement(*scene, Construction::ShapeAt(Construction::Kind::Lift, ContentRef::FromId("kestrel.lift.single_chair"), 0, line, 3.0f)).Verdict.Accepted)
                    way = line;
            }
        }
        ASSERT_TRUE(way) << "no chairlift can stand near the ridge";
        plan(1, (*way)[0], (*way)[1]);
        capture("PlacingOpenRidge");
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
