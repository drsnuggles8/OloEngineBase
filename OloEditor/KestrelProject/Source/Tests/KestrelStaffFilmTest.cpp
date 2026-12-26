// OLO_TEST_LAYER: L6

// Who works on the slopes, at eye height in KestrelStart.olo's valley (#1748): the ski patrol standing by and at a
// casualty, and a ski instructor with a class. For the owner's judgement, so the test says what it filmed and never
// that it looks right. The lifts' attendant has KestrelLiftFilmTest.cpp.
//
//     set OLO_STAFF_FILM=vulkan               (or gl)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelStaffFilm.*
//
// Windowless. The clock runs at the game's own watch speed (#2182). Of each it writes stills at full size,
// <who>_<view>.png, and six seconds of film from each view, <who>_NNNN.jpg, ten frames a second, to the git-ignored
// OloEditor/assets/tests/visual/stafffilm/<backend>/.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"

#include "OloEngine/Core/Environment.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr f32 kStep = 0.1f;
        constexpr u32 kViewFrames = 60;
        constexpr u32 kStillFrame = 35; // the picture has settled

        // Where the camera stands round somebody: metres to their left, above the snow and ahead of them, and how high up them it looks.
        struct View
        {
            std::string_view Key;
            glm::vec3 Eye;
            glm::vec3 Target;
        };
        constexpr std::array<View, 5> kViews{ {
            { "whole", { 0.9f, 1.55f, 3.2f }, { 0.0f, 0.95f, 0.0f } },
            { "bust", { 0.4f, 1.62f, 1.3f }, { 0.0f, 1.38f, 0.0f } },
            { "left", { 2.6f, 1.5f, 0.5f }, { 0.0f, 1.0f, 0.0f } },
            { "back", { -1.1f, 1.8f, -2.7f }, { 0.0f, 1.0f, 0.0f } },
            { "around", { 7.0f, 3.2f, 9.0f }, { 0.0f, 0.8f, 1.5f } }, // with whoever is near
        } };

        TEST(KestrelStaffFilm, PatrollersAndInstructorsAtEyeHeight)
        {
            const auto mode = Env::Get("OLO_STAFF_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_STAFF_FILM=vulkan or gl to film who works on the slopes";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL staff film"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));

            // First Descent's tow and piste, with a ski school beside the bottom station and three patrollers.
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
            const u64 lift = C::Find(*scene)->Records.Last().Id;
            const auto built = LiftTool::FindBuilt(*scene, lift);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
            const u64 piste = C::Find(*scene)->Records.Last().Id;
            const auto cost = GameModuleHost::GetActiveContent()->Database->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), cost }));
            auto place = FirstDescent::Restaurant(*scene); // ground that takes the larger restaurant takes the school
            place.Definition = ContentRef::FromId(SkiSchool::kBuilding);
            place.QuotedCost = C::QuotePlacement(*scene, place).Cost;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, place));
            const u64 school = C::Find(*scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, SkiSchool::kSetInstructorsCommand, SkiSchool::SetInstructorsCommand{ school, 2, 0 }));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 0, 3, 0, 0 }));
            for (const u64 object : { lift, school })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ object }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds, 0));
            for (const u64 object : { lift, piste, school })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ object }));
            constexpr u64 kDayOfFilm = 55;
            ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, kDayOfFilm, 8));

            Guests::DemandArrivalBatch crowd;
            crowd.AccessNode = built->Bottom;
            crowd.Tier = 1;
            crowd.Count = 90;
            crowd.DayPassPrice = 1;
            crowd.WindowFrom = Clock::Now(*scene) + 2'400;
            crowd.WindowTo = crowd.WindowFrom + 1'200;
            ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 60u);
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, kDayOfFilm * kDay + 9 * 3'600 + 30 * 60, 0));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/stafffilm" / *mode;
            std::filesystem::create_directories(directory);
            auto& clock = *Clock::Find(*scene);
            const auto find = [&](u32 body, const std::function<bool(u64)>& who) -> std::optional<InstanceData>
            {
                for (const auto& member : GuestCrowd::Members(*scene)[body])
                {
                    if (who(member.StableID))
                        return member;
                }
                return std::nullopt;
            };
            // Films whoever `who` finds first, from every side, and keeps to that one.
            const auto film = [&](std::string_view name, u32 body, const std::function<bool(u64)>& who)
            {
                SCOPED_TRACE(name);
                scene->SetRenderingEnabled(false);
                GuestCrowd::Present(*scene, 0.0f, true);
                auto shown = find(body, who);
                ASSERT_TRUE(shown) << "nobody to film";
                const u64 id = shown->StableID;
                StartPicture(*scene);
                const auto aim = [&](const View& view)
                {
                    if (const auto now = find(body, [id](u64 other)
                                              { return other == id; }))
                        shown = now;
                    const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(shown->Transform[3]));
                    const glm::vec3 ahead = glm::normalize(glm::vec3(shown->Transform[2].x, 0.0f, shown->Transform[2].z));
                    const glm::vec3 left(ahead.z, 0.0f, -ahead.x);
                    const auto point = [&](const glm::vec3& offset)
                    { return at + left * offset.x + glm::vec3(0.0f, offset.y, 0.0f) + ahead * offset.z; };
                    glm::vec3 eye = point(view.Eye);
                    // On a slope the eye is as high above the snow there, not under it.
                    if (const auto ground = C::ReadDrawnHeight(*scene, *C::Find(*scene), { eye.x, eye.z }))
                        eye.y = std::max(eye.y, *ground + 1.2f);
                    Aim(*scene, camera, eye, point(view.Target));
                };
                clock.Pacing.Speed = 0;
                for (int i = 0; i < kWarmupFrames; ++i)
                {
                    aim(kViews[0]);
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         {
                        Show(*scene, 0.0f);
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                }
                clock.Pacing.Speed = Clock::kWatchSpeed;
                u32 frame = 0;
                for (const auto& view : kViews)
                {
                    for (u32 i = 0; i < kViewFrames; ++i, ++frame)
                    {
                        aim(view);
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             {
                            Show(*scene, kStep);
                            scene->OnUpdateRuntime(Timestep{ kStep }); }));
                        const auto pixels = i == kStillFrame ? CaptureUIComposite(directory / std::format("{}_{}.png", name, view.Key)) : ReadUIComposite();
                        ASSERT_FALSE(pixels.empty());
                        ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:04}.jpg", name, frame), pixels));
                    }
                }
                clock.Pacing.Speed = 0;
                scene->SetRenderingEnabled(false);
                std::cout << "[StaffFilm] " << (directory / name).string() << " frames=" << frame << '\n';
            };
            const auto& staff = GuestMotion::Active();

            ASSERT_GT(SkiSchool::SchoolsOf(*scene)[0].Today.Learning, 0u) << "a class to stand beside";
            ASSERT_NO_FATAL_FAILURE(film("instructor", staff.SkiInstructor, [](u64)
                                         { return true; }));
            ASSERT_NO_FATAL_FAILURE(film("patroller", staff.Patroller, [](u64 id)
                                         { return (id & GuestCrowd::kRescuerMember) == GuestCrowd::kPatrolMember; }));

            // Somebody falls, and the patrol is with them.
            const auto& segments = PisteNetwork::Find(*scene)->GetGraph().Segments;
            const auto run = std::ranges::find_if(segments, [piste](const auto& entry)
                                                  { return entry.second.Kind == PisteNetwork::SegmentKind::Ski && entry.second.ConstructionObject == piste; });
            ASSERT_NE(run, segments.end());
            const auto minute = [&]
            { ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) / 60 * 60 + 60, 0)); };
            const auto skis = [&](const Guests::Guest& guest)
            { return guest.Act == Guests::Activity::Skiing && guest.Where == run->first && guest.Day.Injured == 0; };
            for (u32 i = 0; i < 120 && std::ranges::none_of(Guests::Find(*scene)->Present, skis); ++i)
                ASSERT_NO_FATAL_FAILURE(minute());
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Guests::kInjureSkierCommand, Guests::InjureSkierCommand{ run->first }));
            const auto& patrol = *Patrol::Find(*scene);
            for (u32 i = 0; i < 40 && (patrol.Tasks.IsEmpty() || patrol.Tasks[0].State != Patrol::TaskState::Working); ++i)
                ASSERT_NO_FATAL_FAILURE(minute());
            ASSERT_FALSE(patrol.Tasks.IsEmpty());
            ASSERT_EQ(patrol.Tasks[0].State, Patrol::TaskState::Working);
            ASSERT_NO_FATAL_FAILURE(film("rescue", staff.Patroller, [](u64 id)
                                         { return (id & GuestCrowd::kRescuerMember) == GuestCrowd::kRescuerMember; }));
        }
    } // namespace
} // namespace Kestrel::Tests
