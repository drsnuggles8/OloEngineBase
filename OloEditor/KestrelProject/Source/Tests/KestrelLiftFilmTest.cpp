// OLO_TEST_LAYER: L6

// People at a lift's two stations, filmed at eye height in KestrelStart.olo's valley (#2175): the
// queue, boarding, getting off, the attendant and the station itself. For the owner's judgement, so
// the test says what it filmed and never that it looks right.
//
//     set OLO_LIFT_FILM=vulkan                (or gl)
//     set OLO_LIFT_FILM_LIFT=t_bar            (or rope_tow, single_chair, double_chair)
//     set OLO_LIFT_FILM_STATION=valley        (or top)
//     set OLO_LIFT_FILM_OF=attendant          (or ramp, a chairlift's; or station, the default)
//     set OLO_LIFT_FILM_CLIP=20               (only so many seconds, at 30 pictures a second instead of 10)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelLiftFilm.*
//
// Windowless, one station of one lift a process: both processes play the same minutes, so who is filmed
// getting on is filmed getting off. The clock runs at the game's own watch speed (#2182), one simulated
// second a second, as the player who picks it sees it. The line is full of riders when the film begins,
// and a piste takes them back down. It needs more than 20 GB of memory that can still be reserved. Frames go to the git-ignored
// OloEditor/assets/tests/visual/liftfilm/<lift>_<backend>/{valley,top}_NNNN.jpg, ten a second:
//
//     ffmpeg -framerate 10 -i valley_%04d.jpg -pix_fmt yuv420p valley.mp4
//
// A clip goes to <lift>_<backend>_clip and plays at -framerate 30.
//
// Of the attendant (#1748) it films 48 seconds instead: four views of whoever works at the valley station,
// attendant_NNNN.jpg, and from each view two stills at full size, attendant_<view>_<n>.png. Of a chairlift's
// snow ramp (#2332) it films 32 seconds, close by and from above over the queue's way, with six stills from each.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "Kestrel/Network/KestrelTrailTool.h"

#include "OloEngine/Core/Environment.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr glm::vec2 kLiftBottom{ 341.0f, -1791.0f };
        constexpr glm::vec2 kLiftTop{ 372.0f, -1914.0f }; // short: who is filmed getting on is filmed getting off
        constexpr f32 kPisteAside = 28.0f;                // 22 % at the steepest; at 39 m it would be 31 and too much for a blue run
        constexpr u32 kGuests = 120;
        constexpr f32 kStep = 0.1f;
        constexpr u32 kFrames = 2'000;    // 200 s: 20 people on the slowest type, some of whom miss a seat
        constexpr u64 kFillSeconds = 120; // the slowest ride and more, so the first frame has people getting off
        constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };

        // Where the camera stands round the attendant: metres to their left, above the snow and ahead of them,
        // and how high up them it looks.
        struct View
        {
            std::string_view Key;
            glm::vec3 Eye;
            f32 Target;
        };
        constexpr std::array<View, 4> kViews{ {
            { "whole", { 0.7f, 1.55f, 3.0f }, 0.95f },
            { "bust", { 0.35f, 1.6f, 1.25f }, 1.38f },
            { "left", { 2.5f, 1.5f, 0.9f }, 1.0f },
            { "back", { -0.8f, 1.7f, -2.6f }, 1.0f },
        } };
        constexpr u32 kViewFrames = 120;                     // two of the attendant's rounds
        constexpr std::array<u32, 2> kStillFrames{ 55, 95 }; // the picture has settled; bars handled, and looking round

        // Of a chairlift's snow ramp: from where to where in the valley station's own frame, metres above its ground.
        struct RampView
        {
            std::string_view Key;
            glm::vec3 Eye;
            glm::vec3 Target;
        };
        constexpr std::array<RampView, 2> kSingleRamp{ { { "close", { 5.2f, 1.6f, 9.0f }, { 1.9f, 0.9f, 4.8f } }, { "above", { 10.0f, 5.5f, 11.0f }, { 2.8f, 0.4f, 3.6f } } } };
        constexpr std::array<RampView, 2> kDoubleRamp{ { { "close", { 8.6f, 1.6f, 3.4f }, { 4.2f, 1.0f, 0.5f } }, { "above", { 12.0f, 5.5f, 5.0f }, { 4.8f, 0.4f, -0.8f } } } };
        constexpr u32 kRampFrames = 160;
        constexpr std::array<u32, 6> kRampStills{ 30, 55, 80, 105, 130, 155 };

        struct Filmed
        {
            std::string_view Key;
            std::string_view Type;
            f32 Corridor; // LiftTypes.olocontent, CorridorHalfWidthMetres
        };
        constexpr std::array<Filmed, 4> kLifts{ {
            { "t_bar", "kestrel.lift.t_bar", 3.0f },
            { "single_chair", "kestrel.lift.single_chair", 3.0f },
            { "double_chair", "kestrel.lift.double_chair", 3.5f },
            { "rope_tow", "kestrel.lift.rope_tow", 2.0f },
        } };

        TEST(KestrelLiftFilm, PeopleGetOnAndOffAtEyeHeight)
        {
            const auto mode = Env::Get("OLO_LIFT_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_LIFT_FILM=vulkan or gl to film a lift's stations";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string wanted = Env::Get("OLO_LIFT_FILM_LIFT").value_or("t_bar");
            const auto kind = std::ranges::find(kLifts, std::string_view(wanted), &Filmed::Key);
            ASSERT_NE(kind, kLifts.end()) << wanted;
            const std::string station = Env::Get("OLO_LIFT_FILM_STATION").value_or("valley");
            ASSERT_TRUE(station == "valley" || station == "top") << station;
            const i32 end = station == "valley" ? 0 : 1;
            const std::string of = Env::Get("OLO_LIFT_FILM_OF").value_or("station");
            ASSERT_TRUE(of == "station" || of == "attendant" || of == "ramp") << of;
            const bool portrait = of == "attendant", ramp = of == "ramp", posed = portrait || ramp;
            ASSERT_TRUE(!ramp || wanted.ends_with("chair")) << "only the chairlifts have one";
            const auto& rampViews = wanted == "single_chair" ? kSingleRamp : kDoubleRamp;
            const auto clip = Env::GetInt("OLO_LIFT_FILM_CLIP");
            ASSERT_EQ(clip.has_value(), Env::Get("OLO_LIFT_FILM_CLIP").has_value()) << "OLO_LIFT_FILM_CLIP is a number of seconds";
            ASSERT_TRUE(!clip || (!posed && *clip > 0 && *clip <= 60)) << *clip << " s, of the station only";
            const f32 step = clip ? 1.0f / 30.0f : kStep;
            ASSERT_TRUE(!posed || end == 0) << "the attendant and the ramp are at the valley station";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL lift film"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(OpenLift(*scene, Shaped(*scene, C::Kind::Lift, kind->Type, { kLiftBottom, kLiftTop }, kind->Corridor), record));

            // The piste back down, around the foot of the lift, as First Descent has it.
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            {
                const auto point = [](glm::vec2 at)
                { return PisteNetwork::Point{ static_cast<i32>(std::lround(100.0f * at.x)), static_cast<i32>(std::lround(100.0f * at.y)) }; };
                // It has to leave each station away from the lift's own line: square to it, and a little outwards.
                const glm::vec2 up = glm::normalize(kLiftTop - kLiftBottom);
                const glm::vec2 aside = kPisteAside * glm::vec2(up.y, -up.x); // the side people get off on
                PisteNetwork::TrailCommand piste;
                piste.Work = ContentRef::FromId("kestrel.work.trail");
                piste.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
                piste.From = built->Top;
                piste.To = built->Bottom;
                piste.Count = 4;
                piste.Points[0] = point(kLiftTop);
                piste.Points[1] = point(kLiftTop + aside + 2.0f * up);
                piste.Points[2] = point(kLiftBottom + aside - 2.0f * up);
                piste.Points[3] = point(kLiftBottom);
                std::fill_n(piste.WidthsCm.begin(), piste.Count, 1'200u);
                std::ranges::copy(std::string_view("Film piste"), piste.Name.begin());
                const auto priced = C::GetTrailPreview(*scene, piste);
                ASSERT_TRUE(priced.Verdict.Accepted) << priced.Verdict.Reason;
                piste.QuotedCost = priced.Cost;
                piste.TerrainSource = priced.Required.TerrainSource;
                piste.ForestSource = priced.Required.ForestSource;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, piste));
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ C::Find(*scene)->Records.Last().Id }));
            }

            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *built, kGuests, kSkills, kFillSeconds));
            auto& clock = *Clock::Find(*scene);
            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/liftfilm" / std::format("{}_{}{}", kind->Key, *mode, clip ? "_clip" : "");
            std::filesystem::create_directories(directory);
            // An older, longer film would go on after this one.
            for (u32 i = 0; std::filesystem::remove(directory / std::format("{}_{:04}.jpg", posed ? of : station, i)); ++i)
            {
            }

            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            const auto portray = [&](const View& view)
            {
                const auto& attendants = GuestCrowd::LiftFrame(*scene)->Attendants;
                ASSERT_EQ(attendants.Num(), 1) << "the lift has hired its operator";
                const auto& who = attendants[0];
                const glm::vec3 eye = who.Position + glm::angleAxis(who.Yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * view.Eye;
                Aim(*scene, camera, eye, who.Position + glm::vec3(0.0f, view.Target, 0.0f));
            };
            const auto look = [&]()
            {
                const auto& cable = GuestCrowd::LiftFrame(*scene)->Lines.at(record);
                const auto& stand = cable.Stations[static_cast<sizet>(end)];
                const auto point = [&](f32 x, f32 z, f32 above)
                { return stand.PointAt({ { x, 0.0f, z }, 0.0f, 0.0f }, cable.Yaw) + glm::vec3(0.0f, above, 0.0f); };
                // Standing on the snow to the side the riders use, a little ahead of them.
                const glm::vec3 eye = end == 0 ? point(cable.Bottom.Mark.x + 7.0f, cable.Bottom.Mark.z + 5.5f, 1.7f)
                                               : point(cable.Top.Clear.x + 5.0f, cable.Top.Clear.z - 5.5f, 1.7f);
                const glm::vec3 target = end == 0 ? point(cable.Bottom.Mark.x - 0.5f, cable.Bottom.Mark.z - 2.0f, 1.3f + cable.Bottom.Mark.y)
                                                  : point(cable.Top.HalfGauge, -1.0f, 1.5f);
                Aim(*scene, camera, eye, target);
            };
            const auto overlook = [&](const RampView& view)
            {
                const auto& cable = GuestCrowd::LiftFrame(*scene)->Lines.at(record);
                const auto point = [&](const glm::vec3& at)
                { return cable.Stations[0].PointAt({ { at.x, 0.0f, at.z }, 0.0f, 0.0f }, cable.Yaw) + glm::vec3(0.0f, at.y, 0.0f); };
                Aim(*scene, camera, point(view.Eye), point(view.Target));
            };
            GuestCrowd::Present(*scene, 0.0f, true);
            look();
            for (int i = 0; i < kWarmupFrames; ++i)
            {
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     {
                    Show(*scene, 0.0f);
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
            }
            // Nobody is shown at work until the camera is near the station, and the crowd takes the eye from the
            // last picture drawn: from the warm-up's, not from the opening view's.
            if (portrait)
                ASSERT_NO_FATAL_FAILURE(portray(kViews[0]));
            // Resumed without a command: applying one updates the scene, which now renders, outside a frame.
            clock.Pacing.Speed = Clock::kWatchSpeed;
            ASSERT_TRUE(Clock::IsWatching(clock));
            ASSERT_NO_FATAL_FAILURE(CheckLiftModels(*scene, *GuestCrowd::LiftFrame(*scene)));
            const f64 first = GuestCrowd::PresentationSeconds(*scene);
            std::set<u64> before, boarded, off;
            const u32 frames = portrait ? kViewFrames * static_cast<u32>(kViews.size()) : ramp ? kRampFrames * static_cast<u32>(rampViews.size())
                                                                                      : clip   ? static_cast<u32>(*clip) * 30u
                                                                                               : kFrames;
            for (u32 i = 0; i < frames; ++i)
            {
                const auto& view = kViews[std::min<sizet>(i / kViewFrames, kViews.size() - 1)];
                if (portrait)
                {
                    ASSERT_NO_FATAL_FAILURE(portray(view));
                }
                if (ramp)
                    overlook(rampViews[i / kRampFrames]);
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     {
                    Show(*scene, step);
                    scene->OnUpdateRuntime(Timestep{ step }); }));
                for (const auto& [id, pose] : GuestCrowd::LiftFrame(*scene)->Riders)
                {
                    if (i == 0)
                        (pose.Grip >= 0 ? before : off).insert(id);
                    else if (pose.Grip < 0)
                        off.insert(id);
                    else if (!before.contains(id))
                        boarded.insert(id);
                }
                std::string still;
                if (const auto at = std::ranges::find(kStillFrames, i % kViewFrames); portrait && at != kStillFrames.end())
                    still = std::format("attendant_{}_{}.png", view.Key, at - kStillFrames.begin() + 1);
                if (const auto at = std::ranges::find(kRampStills, i % kRampFrames); ramp && at != kRampStills.end())
                    still = std::format("ramp_{}_{}.png", rampViews[i / kRampFrames].Key, at - kRampStills.begin() + 1);
                const auto pixels = still.empty() ? ReadUIComposite() : CaptureUIComposite(directory / still);
                ASSERT_FALSE(pixels.empty());
                ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:04}.jpg", posed ? of : station, i), pixels));
            }
            std::cout << "[LiftFilm] " << (directory / (posed ? of : station)).string() << " frames=" << frames << " got_on=" << boarded.size() << " got_off=" << off.size()
                      << " attendants=" << GuestCrowd::LiftFrame(*scene)->Attendants.Num() << " looks_ahead=" << GuestCrowd::LookAheadRuns(*scene) << '\n';
            EXPECT_NEAR(GuestCrowd::PresentationSeconds(*scene) - first, frames * static_cast<f64>(step), 0.2) << "a second is a second";
            if (!posed && !clip) // too short to look ahead three times
            {
                EXPECT_GE(GuestCrowd::LookAheadRuns(*scene), 3u) << "the film shows what the watch speed shows";
                EXPECT_GE(boarded.size(), 20u);
                EXPECT_GE(off.size(), 20u);
            }
        }
    } // namespace
} // namespace Kestrel::Tests
