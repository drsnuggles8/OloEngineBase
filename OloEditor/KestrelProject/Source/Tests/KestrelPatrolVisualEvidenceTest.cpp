// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of the ski patrol at work (#1857) on the real start scene: First
// Descent's tow and piste, a ski school beside them (#1859) and one winter morning's guests.
//   Posts         the crew at the head of the lift, the piste's details with its sweep and crew
//   Pointer       the pointer over one of them: who it is and why they stand there (#2284)
//   ValleyRescue  nobody hired and somebody hurt: the casualty on the piste, the feed's countdown
//   HelpIsThere   a patroller beside a casualty
//   Resort        the same with the piste around it
// Run in its own process with OLO_KESTREL_PATROL_VISUAL=gl or vulkan. No window is shown.
// The PNGs (KestrelPatrol_<Backend>_<View>.png) go to git-ignored OloEditor/assets/tests/visual/;
// look at them: the assertions only say that whoever the picture is about is drawn there and that
// the frame is not empty.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLiftsComponent.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelPatrolVisualEvidence, ThePatrolStandsByAndComesToTheInjuredOnTheStartScene)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_PATROL_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_PATROL_VISUAL=gl or vulkan to capture the ski patrol";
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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL ski patrol capture"));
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
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                SyntheticInput::Reset();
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
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < second; ++i)
                frame();
            ASSERT_EQ(Clock::Now(*scene), second);
        };
        const auto hire = [&](u32 patrollers)
        { ASSERT_NO_FATAL_FAILURE(apply(Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, patrollers, 0, 0 })); };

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
        ASSERT_NO_FATAL_FAILURE(hire(3));

        const auto& segments = PisteNetwork::Find(*scene)->GetGraph().Segments;
        const auto found = std::ranges::find_if(segments, [piste](const auto& entry)
                                                { return entry.second.Kind == PisteNetwork::SegmentKind::Ski && entry.second.ConstructionObject == piste; });
        ASSERT_NE(found, segments.end());
        const u64 run = found->first;

        Guests::DemandArrivalBatch crowd;
        crowd.AccessNode = built->Bottom;
        crowd.Tier = 1;
        crowd.Count = 90;
        crowd.DayPassPrice = 1;
        crowd.WindowFrom = Clock::Now(*scene) + 600;
        crowd.WindowTo = crowd.WindowFrom + 3'600;
        ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 60u);

        // Somebody skiing the piste falls: runs on until somebody does, and until the patrol has the call.
        const auto fall = [&]
        {
            const auto* guests = Guests::Find(*scene);
            const auto skis = [&](const Guests::Guest& guest)
            { return guest.Act == Guests::Activity::Skiing && guest.Where == run && guest.Day.Injured == 0; };
            for (u32 minute = 0; minute < 120 && std::ranges::none_of(guests->Present, skis); ++minute)
                ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) / 60 * 60 + 60));
            ASSERT_NO_FATAL_FAILURE(apply(Guests::kInjureSkierCommand, Guests::InjureSkierCommand{ run }));
            ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) / 60 * 60 + 60));
            ASSERT_FALSE(Patrol::Find(*scene)->Tasks.IsEmpty());
        };

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* lookAt = checks.GetMethod("LookAt", 4);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(lookAt, nullptr);
        // How many patrollers are drawn within `metres` of `spot`: standing by, or on a call.
        const auto patrollersNear = [&](glm::vec2 spot, f32 metres, bool onACall)
        {
            u32 count = 0;
            for (const auto& member : GuestCrowd::Members(*scene)[GuestMotion::Active().Patroller])
            {
                if ((member.StableID & GuestCrowd::kRescuerMember) != (onACall ? GuestCrowd::kRescuerMember : GuestCrowd::kPatrolMember))
                    continue;
                const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                if (glm::distance(glm::vec2(at.x, at.z), spot) >= metres)
                    continue;
                ++count;
                const auto ground = Construction::ReadDrawnHeight(*scene, *Construction::Find(*scene), { at.x, at.z });
                EXPECT_TRUE(ground) << "off the map";
                EXPECT_NEAR(at.y, ground.value_or(at.y), 0.5f) << "neither buried nor floating";
            }
            return count;
        };
        // Where the crowd draws somebody. A casualty slides on some way past the place the simulation knows
        // (#1748), and the patroller on the call goes to where it lies.
        const auto drawnAt = [&](const auto& wanted) -> std::optional<glm::vec2>
        {
            GuestCrowd::Present(*scene, 1.0f / 60.0f, true); // the time just run had no picture
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                {
                    if (!wanted(member.StableID))
                        continue;
                    const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                    return glm::vec2(at.x, at.z);
                }
            }
            return std::nullopt;
        };
        // Selects the piste (stage 4: with its details; 8: its summary) and looks at `spot`.
        const auto capture = [&](std::string_view view, i32 stage, glm::vec2 spot, f32 distance, std::optional<glm::vec3> pointAt = std::nullopt)
        {
            SCOPED_TRACE(view);
            u64 selected = piste;
            i32 theme = 0;
            void* args[3] = { &selected, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, args, &threw);
            ASSERT_FALSE(threw);
            // Every frame: at the screen's edge the hidden cursor pans the camera away.
            const auto aim = [&]
            {
                f32 height = Construction::ReadGroundHeight(*scene, *Construction::Find(*scene), spot).value_or(0.0f);
                void* place[4] = { &spot.x, &height, &spot.y, &distance };
                (void)checks.InvokeMethod(nullptr, lookAt, place, &threw);
                ASSERT_FALSE(threw);
            };
            for (int i = 0; i < 4; ++i)
            {
                aim();
                frame();
            }
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i) // until the exposure has settled on the new view
            {
                aim();
                if (const auto pixel = pointAt ? PixelOf(*scene, *pointAt) : std::nullopt)
                    SyntheticInput::SetMousePosition(*pixel);
                device.Frame([&]
                             {
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
                    frame(); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelPatrol_" + backend + "_" + std::string(view) + ".png");
            std::cout << "[Patrol] " << path.string() << '\n';
            const auto pixels = CaptureUIComposite(path);
            ASSERT_FALSE(pixels.empty());
            EXPECT_GT(MeanLuminance(pixels, 400, 120, 1'060, 860), 10.0) << "an empty frame";
        };
        const auto placeOf = [](const Patrol::Task& task)
        { return glm::vec2{ static_cast<f32>(task.X) / 100.0f, static_cast<f32>(task.Z) / 100.0f }; };
        const auto& patrol = *Patrol::Find(*scene);

        // After the first lessons, so that the feed has its longest lines.
        ASSERT_NO_FATAL_FAILURE(runUntil(11 * 3'600));
        const auto& topNode = PisteNetwork::Find(*scene)->GetNodes().at(built->Top).Position;
        const glm::vec2 top{ static_cast<f32>(topNode.X) / 100.0f, static_cast<f32>(topNode.Z) / 100.0f };
        ASSERT_NO_FATAL_FAILURE(capture("Posts", 4, top, 45.0f));
        ASSERT_EQ(patrol.Crew.Num(), 3);
        EXPECT_EQ(patrollersNear(top, 25.0f, false), 3u) << "the crew stands by at the head of the lift";

        std::optional<glm::vec3> guard;
        for (const auto& body : GuestCrowd::Members(*scene))
        {
            for (const auto& member : body)
            {
                if (member.StableID == GuestCrowd::kPatrolMember)
                    guard = scene->RebasedToAbsolute(glm::vec3(member.Transform[3])) + glm::vec3(0.0f, 1.0f, 0.0f);
            }
        }
        ASSERT_TRUE(guard);
        ASSERT_NO_FATAL_FAILURE(capture("Pointer", 8, { guard->x, guard->z }, 22.0f, guard));
        Entity label = scene->FindEntityByName("Run Hover Text");
        ASSERT_TRUE(label);
        EXPECT_EQ(label.GetComponent<UITextComponent>().m_Text, "Ski patroller\nStands by here until somebody is hurt") << "the HUD's label at the pointer";
        SyntheticInput::Reset();

        ASSERT_NO_FATAL_FAILURE(hire(0));
        ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) + 60));
        ASSERT_NO_FATAL_FAILURE(fall());
        ASSERT_EQ(patrol.Tasks[0].State, Patrol::TaskState::Waiting);
        const auto lies = drawnAt([&](u64 id)
                                  { return id == (patrol.Tasks[0].Subject & ~Lifts::kGuestRiderBit); }); // as the crowd counts
        ASSERT_TRUE(lies) << "the casualty is drawn";
        ASSERT_NO_FATAL_FAILURE(capture("ValleyRescue", 8, *lies, 45.0f));

        for (u32 minute = 0; minute < 120 && !patrol.Tasks.IsEmpty(); ++minute)
            ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) + 60));
        ASSERT_NO_FATAL_FAILURE(hire(3));
        ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) + 60));
        ASSERT_NO_FATAL_FAILURE(fall());
        for (u32 minute = 0; minute < 30 && patrol.Tasks[0].State != Patrol::TaskState::Working; ++minute)
            ASSERT_NO_FATAL_FAILURE(runUntil(Clock::Now(*scene) + 60));
        ASSERT_EQ(patrol.Tasks[0].State, Patrol::TaskState::Working);
        const auto help = drawnAt([](u64 id)
                                  { return (id & GuestCrowd::kRescuerMember) == GuestCrowd::kRescuerMember; });
        ASSERT_TRUE(help) << "a patroller is drawn on the call";
        EXPECT_LT(glm::distance(*help, placeOf(patrol.Tasks[0])), 50.0f) << "near where the skier fell";
        ASSERT_NO_FATAL_FAILURE(capture("HelpIsThere", 4, *help, 45.0f));
        EXPECT_EQ(patrollersNear(*help, 4.0f, true), 1u) << "one patroller, on the ground";
        ASSERT_NO_FATAL_FAILURE(capture("Resort", 8, *help, 220.0f));
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
