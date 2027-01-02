// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of two double chairs side by side (#2 of the playtest of 1 January 2027): the second one
// stands where the tool's snap puts it, and a piste leads from each top station to each bottom station. From above, at
// both ends, and along the ropes. Run in its own process with OLO_KESTREL_TWO_LIFTS_VISUAL=gl or vulkan. No window is
// shown. The PNGs (KestrelTwoLifts_<Backend>_<View>.png) go to git-ignored OloEditor/assets/tests/visual/; look at them.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Research/KestrelResearchComponent.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/AssetManager.h"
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
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelTwoLiftsVisualEvidence, TwoDoubleChairsSideBySideEachWithAPiste)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_TWO_LIFTS_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_TWO_LIFTS_VISUAL=gl or vulkan to capture two lifts side by side";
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL two lifts capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        // Midwinter with the snow of the autumn before it, in a year that knows the double chair.
        auto start = World::MidwinterStart();
        start["clock_start_year"] = 1960;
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

        frame();
        const auto year = Calendar::DateOf(clock.State.Now, Clock::ConfigOf(clock));
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*scene), Construction::kBook, { year.Year, year.Month }, 1'000'000'000), Ledger::PostingError::None);
        auto& research = Research::Ensure(*scene);
        for (const std::string_view tech : { "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
            research.Researched.Add({ FString(tech), 0, 0 });
        ++research.Revision;

        const auto chair = ContentRef::FromId("kestrel.lift.double_chair");
        const auto line = [&](glm::vec2 bottom, glm::vec2 top)
        {
            const std::array ends{ bottom, top };
            auto command = Construction::ShapeAt(Construction::Kind::Lift, chair, 0, ends, static_cast<f32>(Content::ForScene(*scene)->Find("kestrel.lift.double_chair")->GetNumber("CorridorHalfWidthMetres").value()));
            const auto quote = Construction::QuotePlacement(*scene, command);
            command.QuotedCost = quote.Cost;
            command.Uses = quote.Required;
            return std::pair{ command, quote.Verdict };
        };
        // A gentle bow to one side of its lift, from the top station to the bottom one.
        const auto piste = [&](const LiftTool::Built& lift, glm::vec2 top, glm::vec2 bottom, f32 side, std::string_view name)
        {
            const glm::vec2 along = glm::normalize(top - bottom), across = glm::vec2(-along.y, along.x) * side;
            const f32 length = glm::length(top - bottom);
            PisteNetwork::TrailCommand command;
            command.Work = ContentRef::FromId("kestrel.work.trail");
            command.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_black");
            command.Flags = PisteNetwork::kSmoothTrail | PisteNetwork::kChooseRating;
            command.From = lift.Top;
            command.To = lift.Bottom;
            const std::array points{ top, top - along * length * 0.25f + across * 45.0f, bottom + along * length * 0.25f + across * 45.0f, bottom };
            command.Count = static_cast<u32>(points.size());
            for (sizet i = 0; i < points.size(); ++i)
                command.Points[i] = { static_cast<i32>(std::lround(points[i].x * 100.0f)), static_cast<i32>(std::lround(points[i].y * 100.0f)) };
            std::fill_n(command.WidthsCm.begin(), command.Count, 1'600u);
            std::ranges::copy(name, command.Name.begin());
            const auto fit = PisteNetwork::FitTrail(*scene, command);
            auto sketch = fit.Sketch;
            sketch.QuotedCost = fit.Quote.Cost;
            sketch.TerrainSource = fit.Quote.Required.TerrainSource;
            sketch.ForestSource = fit.Quote.Required.ForestSource;
            return std::pair{ sketch, fit.Quote.Verdict };
        };

        // The first line from around the base that takes two chairs and two pistes.
        std::vector<u64> lifts;
        std::vector<u64> placed; // what this try has built, to take it back if it fails
        glm::vec2 firstBottom(0.0f), firstTop(0.0f), secondBottom(0.0f);
        const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase), up = glm::normalize(FirstDescent::Metres(FirstDescent::kTowTop) - base);
        std::string last = "nothing was tried";
        for (const f32 length : { 450.0f, 400.0f, 350.0f, 300.0f, 250.0f })
        {
            for (const f32 turn : { 0.0f, 0.15f, -0.15f, 0.3f, -0.3f, 0.5f, -0.5f })
            {
                for (const f32 aside : { 0.0f, 60.0f, -60.0f, 120.0f, -120.0f, 200.0f, -200.0f })
                {
                    if (lifts.size() == 2)
                        break;
                    const glm::vec2 way(up.x * std::cos(turn) - up.y * std::sin(turn), up.x * std::sin(turn) + up.y * std::cos(turn));
                    const glm::vec2 bottom = base + glm::vec2(-up.y, up.x) * aside, top = bottom + way * length;
                    const auto [first, verdict] = line(bottom, top);
                    if (!verdict.Accepted)
                    {
                        last = verdict.Reason;
                        continue;
                    }
                    ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, first));
                    lifts.push_back(Construction::Find(*scene)->Records.Last().Id);
                    placed = { lifts.back() };
                    const auto built = LiftTool::FindBuilt(*scene, lifts.back());
                    ASSERT_TRUE(built);
                    const auto run = piste(*built, top, bottom, -1.0f, "Larch Meadow");
                    last = run.second.Reason;
                    if (run.second.Accepted)
                    {
                        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, run.first));
                        placed.push_back(Construction::Find(*scene)->Records.Last().Id);
                        const auto snap = LiftTool::SnapStation(*scene, chair, bottom + glm::vec2(-way.y, way.x) * 14.0f);
                        if (snap && snap->Top && snap->Beside == lifts.back() && glm::length(snap->At - bottom) < 15.0f)
                        {
                            const auto [second, allowed] = line(snap->At, *snap->Top);
                            last = allowed.Reason;
                            if (allowed.Accepted)
                            {
                                ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, second));
                                lifts.push_back(Construction::Find(*scene)->Records.Last().Id);
                                placed.push_back(lifts.back());
                                const auto beside = LiftTool::FindBuilt(*scene, lifts.back());
                                ASSERT_TRUE(beside);
                                const auto other = piste(*beside, *snap->Top, snap->At, 1.0f, "Ptarmigan");
                                last = other.second.Reason;
                                if (other.second.Accepted)
                                {
                                    ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, other.first));
                                    firstBottom = bottom;
                                    firstTop = top;
                                    secondBottom = snap->At;
                                    std::cout << "[TwoLifts] " << length << " m long, " << glm::length(snap->At - bottom) << " m apart\n";
                                    break;
                                }
                            }
                        }
                        else
                            last = "no place close beside it was offered";
                    }
                    for (const u64 record : placed | std::views::reverse)
                    {
                        ASSERT_NO_FATAL_FAILURE(apply(Construction::kUndo, Construction::ObjectCommand{ record }));
                        ASSERT_FALSE(Construction::QueryAvailability(*scene, record));
                    }
                    lifts.clear();
                }
            }
        }
        ASSERT_EQ(lifts.size(), 2u) << last;

        for (const u64 lift : lifts)
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        for (const auto records = Construction::Find(*scene)->Records; const auto& record : records)
        {
            if (record.Present && record.Status != Construction::Lifecycle::Green)
                ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ record.Id }));
        }
        for (sizet i = 0; i < 2; ++i)
        {
            Guests::DemandArrivalBatch crowd;
            crowd.AccessNode = LiftTool::FindBuilt(*scene, lifts[i])->Bottom;
            crowd.Tier = 2;
            crowd.Count = 300;
            crowd.DayPassPrice = 1;
            crowd.WindowFrom = Clock::Now(*scene) + 600;
            crowd.WindowTo = crowd.WindowFrom + 2 * 3'600;
            EXPECT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 200u);
        }
        ASSERT_NO_FATAL_FAILURE(runUntil(12 * 3'600));
        for (u32 i = 0; i < 1'000 && clock.Rate.SolarHandoff; ++i)
            frame();

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* lookAt = checks.GetMethod("LookAt", 4);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(lookAt, nullptr);
        const auto capture = [&](const char* view, glm::vec2 at, f32 distance)
        {
            u64 none = 0;
            i32 theme = 0, stage = 14;
            void* staged[3] = { &none, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, staged, &threw);
            EXPECT_FALSE(threw) << view;
            f32 height = Construction::GroundHeight(*scene, at).value_or(0.0f);
            void* place[4] = { &at.x, &height, &at.y, &distance };
            (void)checks.InvokeMethod(nullptr, lookAt, place, &threw);
            EXPECT_FALSE(threw) << view;
            for (int i = 0; i < 60; ++i)
                frame();
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i)
            {
                AssetManager::SyncWithAssetThread();
                device.Frame([&]
                             {
                    Construction::DrawBuildings(*scene); // the game does it itself, a capture has no Application
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    frame(); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelTwoLifts_" + backend + "_" + view + ".png");
            std::cout << "[TwoLifts] " << path.string() << '\n';
            EXPECT_FALSE(CaptureUIComposite(path).empty()) << view;
        };
        std::cout << "[TwoLifts] backend=" << backend << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << '\n';
        capture("All", glm::mix(firstBottom, firstTop, 0.45f), 520.0f);
        capture("Bottom", glm::mix(firstBottom, secondBottom, 0.5f), 75.0f);
        capture("Top", firstTop + 0.5f * (secondBottom - firstBottom), 75.0f);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
