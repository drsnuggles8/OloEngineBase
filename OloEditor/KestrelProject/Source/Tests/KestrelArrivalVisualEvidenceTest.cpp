// OLO_TEST_LAYER: L6

// The way into the start valley and out of it as the game shows it (#2209): the road with its
// gallery, a coach at the stop, the village, people on foot and somebody hurt on the sled, on a
// clear winter morning of First Descent.
// Run in its own process with OLO_KESTREL_ARRIVAL=vulkan or gl. Nothing is shown on screen.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/arrival/.
// OLO_KESTREL_ARRIVAL_FILM=morning or afternoon writes numbered frames of one coach at the stop
// instead, 15 a second: "far" four times as fast as the watch speed, about 70 s, "near" its doors twice as fast; "gathering" only the people at the stop, 17 s;
// "queue" the full queue at the tow in the morning, 55 s;
// "evening" the way home in four scenes, about 37 s. With OLO_KESTREL_ARRIVAL=dry it is played without a card and without
// pictures: who is in view, and that nobody jumps.
// OLO_KESTREL_ARRIVAL_ONLY=levels: only the coach at the stop from five distances, with and without its simpler levels (#2354).

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/LookAhead.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        namespace A = Arrival;

        constexpr u64 kDay = 24 * 3'600;
        constexpr u64 kFirstDay = 55; // from 6 January 1960
        constexpr int kWarmupFrames = 90;

        struct View
        {
            std::string Name;
            glm::vec3 Eye{ 0.0f };
            glm::vec3 Target{ 0.0f };
        };

        // From the middle of the circle to where the first coach's door and the people beside it are.
        constexpr glm::vec2 kDoorsFrom{ -11.0f, 9.0f };

        glm::vec2 Metres(A::Point point)
        {
            return glm::vec2(static_cast<f32>(point.X), static_cast<f32>(point.Z)) * 0.01f;
        }
    } // namespace

    TEST(KestrelArrivalEvidence, RoadStopVillageAndPeopleInTheStartValley)
    {
        const auto mode = Env::Get("OLO_KESTREL_ARRIVAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_ARRIVAL=vulkan or gl to capture the arrival in the start valley";
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl" || *mode == "dry") << *mode;
        const bool vulkan = *mode == "vulkan", dry = *mode == "dry";
        const auto film = Env::Get("OLO_KESTREL_ARRIVAL_FILM").value_or("");
        ASSERT_TRUE(film.empty() || film == "morning" || film == "afternoon" || film == "gathering" || film == "evening" || film == "queue" || film == "office") << film;

        ASSERT_TRUE(!dry || film == "evening" || film == "queue");
        // A new game as it begins, on 1 November, and the same views once snow lies.
        const bool autumn = Env::Get("OLO_KESTREL_ARRIVAL_ONLY").value_or("") == "autumn";

        VisualCaptureDevice device;
        if (!dry)
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL arrival in the start valley"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        // The HUD's scripts do not run here, so its canvases would only show placeholders.
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        scene->PinGameContent();
        auto& start = Clock::Ensure(*scene);
        start.StartYear = autumn ? 1950 : 1960;
        start.StartMonth = autumn ? 11 : 1;
        start.StartDay = autumn ? 1 : 6;
        scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        u64 today = 0;
        if (!autumn)
        {
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kMorning, 0));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
            const auto* site = C::Find(*scene);
            const auto built = LiftTool::FindBuilt(*scene, site->Records.Last().Id);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
            const u64 piste = site->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ built->Record }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + site->TestDurationSeconds, 0));
            for (const u64 id : { built->Record, piste })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ id }));

            // A clear day, seen at 11:17 while a coach stands at the stop.
            for (u64 day = kFirstDay; day < kFirstDay + 40 && today == 0; ++day)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + 11 * 3'600, 0));
                const auto sky = Weather::Sample(*scene, { FirstDescent::Metres(FirstDescent::kBase).x, 0.0f, FirstDescent::Metres(FirstDescent::kBase).y });
                ASSERT_TRUE(sky);
                if (sky->CloudFraction < 0.2f && Climate::Kind(*sky) == Climate::Precipitation::None)
                    today = day * kDay;
            }
            ASSERT_NE(today, 0u) << "no clear morning in 40 days";
        }

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        if (!dry)
        {
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(*scene);
        }
        // Time passes, and orders are given, without a picture: what a step draws or bakes outside
        // the device's frame is lost on Vulkan (the far trees' atlas came out empty).
        const auto unseen = [&](const auto& what)
        {
            scene->SetRenderingEnabled(false);
            what();
            scene->SetRenderingEnabled(!dry);
        };
        const auto advance = [&](u64 when)
        { unseen([&]
                 { ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, when, 0)); }); };
        const auto order = [&](std::string_view command, const auto& payload)
        { unseen([&]
                 { ASSERT_NO_FATAL_FAILURE(Apply(*scene, command, payload)); }); };
        scene->SetRenderingEnabled(!dry);

        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto frame = [&](const View& view, f32 step)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(view.Eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
            GuestCrowd::Present(*scene, step, true);
            WinterLook::Present(*scene, step); // the simulation's snow on the ground
            if (const auto* lifts = GuestCrowd::LiftFrame(*scene))
            {
                for (const auto& [id, cable] : lifts->Lines)
                {
                    // These are HUD.
                    if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol)))
                    {
                        entity->GetComponent<UIImageComponent>().m_IconName.clear();
                        entity->GetComponent<UIImageComponent>().m_Color.a = 0.0f; // or a plain square is left
                        entity->GetComponent<UIPanelComponent>() = {};
                        entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                    }
                }
            }
            scene->OnUpdateRuntime(Timestep{ step });
        };
        const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/arrival";
        const auto shoot = [&](const View& view, const std::string& suffix)
        {
            for (int i = 0; i < kWarmupFrames; ++i)
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { frame(view, 1.0f / 60.0f); }));
            const auto file = directory / (view.Name + suffix + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
            const auto pixels = CaptureUIComposite(file);
            ASSERT_FALSE(pixels.empty()) << view.Name;
            const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
            std::cout << "[Arrival] " << file.string() << " mean_luminance=" << luminance << '\n';
            EXPECT_GT(luminance, 20.0) << view.Name << " is black";
            EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
        };

        const auto groundAt = [&](glm::vec2 at)
        { return C::GroundHeight(*scene, at).value_or(0.0f); };
        const auto onGround = [&](glm::vec2 at)
        { return glm::vec3(at.x, groundAt(at), at.y); };
        // As a person sees it, `distance` metres away towards `from`, and as the player does.
        const auto standing = [&](std::string name, glm::vec3 target, glm::vec2 from, f32 distance)
        {
            const glm::vec2 at = glm::vec2(target.x, target.z) + distance * glm::normalize(from);
            return View{ std::move(name), onGround(at) + glm::vec3(0.0f, 1.8f, 0.0f), target + glm::vec3(0.0f, 1.5f, 0.0f) };
        };
        const auto strategy = [&](std::string name, glm::vec3 focus, f32 distance)
        { return View{ std::move(name), focus + distance * glm::vec3(0.0f, std::sin(0.7f), std::cos(0.7f)), focus }; };

        const glm::vec3 stop = onGround(Metres(A::Places::kStop));
        if (film == "office")
        {
            // Place and open a ticket office on clear ground between the coach stop and lift station.
            const auto* net = PisteNetwork::Find(*scene);
            ASSERT_NE(net, nullptr);
            A::Point station{};
            for (const auto& [id, node] : net->GetNodes())
            {
                if (node.Kind == PisteNetwork::NodeKind::LiftStation)
                {
                    station = node.Position;
                    break;
                }
            }
            const glm::vec2 stop2 = Metres(A::Places::kStop);
            const glm::vec2 station2 = Metres(station);
            bool placed = false;
            // Away from the road, where their feet follow the snow.
            ValleyVisuals::World road;
            ValleyVisuals::Refresh(*scene, road);
            for (const f32 frac : { 0.75f, 0.85f, 0.65f, 0.90f })
            {
                const glm::vec2 base = glm::mix(stop2, station2, frac);
                for (const glm::vec2 off : { glm::vec2{ 0.0f, 0.0f }, glm::vec2{ 16.0f, 0.0f }, glm::vec2{ -16.0f, 0.0f }, glm::vec2{ 0.0f, 16.0f }, glm::vec2{ 0.0f, -16.0f } })
                {
                    auto cmd = C::BuildingAt(ContentRef::FromId(A::kTicketOffice), 0, base.x + off.x, base.y + off.y);
                    const auto quote = C::QuotePlacement(*scene, cmd);
                    if (quote.Verdict.Accepted && ValleyVisuals::OffRoad(road, { base.x + off.x, 0.0f, base.y + off.y + 3.25f }) >= 1.0f)
                    {
                        cmd.QuotedCost = quote.Cost;
                        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, cmd));
                        placed = true;
                        break;
                    }
                }
                if (placed)
                    break;
            }
            ASSERT_TRUE(placed);
            const auto* site = C::Find(*scene);
            const u64 officeId = site->Records.Last().Id;
            const glm::vec3 officeCenter = site->Records.Last().Center;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ officeId }));

            const auto* valley = A::Of(*scene);
            ASSERT_NE(valley, nullptr);
            const auto door = A::OfficeOnTheWay(*scene, *valley, A::Places::kStop, station);
            ASSERT_TRUE(door.has_value());
            const u64 place = A::Pack(*door);

            // Four who come one after the other, and a coachload in the same second. Each walks up, pays and goes on.
            const u64 baseNow = Clock::Now(*scene);
            const u64 there = *A::WalkSeconds(*valley, A::Places::kStop, *door), on = *A::WalkSeconds(*valley, *door, station);
            const auto people = [&](f64 now)
            {
                auto& guests = Guests::Ensure(*scene);
                guests.Present.Reset();
                for (u32 i = 0; i < 28; ++i)
                {
                    const u64 arrives = baseNow + (i < 4 ? 5 * i : 24);
                    Guests::Guest g{};
                    g.Id = Lifts::kGuestRiderBit | (500 + i);
                    const bool comes = now < static_cast<f64>(arrives), pays = !comes && now < static_cast<f64>(arrives + A::Tuning::kPaySeconds);
                    g.Act = pays ? Guests::Activity::Waiting : Guests::Activity::Walking;
                    g.About = comes ? Guests::Errand::Office : pays ? Guests::Errand::Paying
                                                                    : Guests::Errand::Station;
                    g.Where = comes ? A::Pack(A::Places::kStop) : place;
                    g.Destination = comes ? place : pays ? 0
                                                         : A::Pack(station);
                    g.Since = comes ? arrives - there : pays ? arrives
                                                             : arrives + A::Tuning::kPaySeconds;
                    g.WakeAt = comes ? arrives : pays ? arrives + A::Tuning::kPaySeconds
                                                      : arrives + A::Tuning::kPaySeconds + on;
                    guests.Present.Add(g);
                }
                ++guests.Revision;
            };

            // Before its windows, as the player looks at them: a little from the side and from above.
            const auto before = [&](f32 x, f32 z)
            { return glm::vec2(officeCenter.x + x, officeCenter.z + z); };
            const View officeView{ "Office", onGround(before(9.0f, 15.0f)) + glm::vec3(0.0f, 4.5f, 0.0f), onGround(before(0.0f, 4.0f)) + glm::vec3(0.0f, 1.2f, 0.0f) };

            C::DrawBuildings(*scene); // the application does it for the game
            auto& clk = Clock::Ensure(*scene);
            std::filesystem::create_directories(directory / "office");
            // First the walk up, then thirty seconds at the windows, then the way on.
            constexpr std::array<f64, 16> kSeconds{ -6.0, 2.0, 12.0, 20.0, 26.0, 28.5, 31.0, 33.5, 36.0, 38.5, 41.0, 43.5, 46.0, 60.0, 82.0, 90.0 };
            f64 shown = kSeconds[0] - 1.0;
            for (sizet f = 0; f < kSeconds.size(); ++f)
            {
                // The seconds between two pictures pass, as they do in the game.
                for (shown = std::max(shown, kSeconds[f] - 1.0); shown < kSeconds[f] + 0.05; shown += 0.1)
                {
                    const f64 now = static_cast<f64>(baseNow) + std::min(shown, kSeconds[f]);
                    const u64 tick = static_cast<u64>(now) / 60 * 60;
                    clk.State.Now = tick;
                    clk.Pacing.OwedMicroseconds = static_cast<u64>((now - static_cast<f64>(tick)) * 1'000'000.0);
                    clk.Pacing.Speed = 0;
                    clk.Pacing.LastRunningSpeed = Clock::kWatchSpeed;
                    people(now);
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         { frame(officeView, 0.1f); }));
                }
                const auto file = directory / "office" / std::format("{:02}.png", f);
                const auto pixels = CaptureUIComposite(file);
                ASSERT_FALSE(pixels.empty()) << file.string();
            }
            return;
        }
        if (film == "evening" || film == "queue")
        {
            // Skis off at the lift, home to a house of the village, into the coach, and the coaches leave. When and where
            // somebody does it is asked of the game, a minute or two ahead.
            constexpr f32 kStep = 2.0f / 15.0f;
            u32 number = 0;
            const auto watch = [&](u64 minute)
            {
                ASSERT_NO_FATAL_FAILURE(order(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
                ASSERT_NO_FATAL_FAILURE(advance(minute));
                ASSERT_NO_FATAL_FAILURE(order(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            };
            const auto take = [&](const View& view, f64 from, f64 to)
            {
                const u32 first = number;
                std::map<u64, glm::vec3> before;
                std::set<u64> inView;
                f32 longest = 0.0f;
                for (u32 i = 0; i < 2'000 && GuestCrowd::PresentationSeconds(*scene) < to; ++i)
                {
                    const bool kept = GuestCrowd::PresentationSeconds(*scene) >= from;
                    // The picture settles over two seconds; the time before that passes unseen.
                    if (dry || GuestCrowd::PresentationSeconds(*scene) < from - 2.0)
                        unseen([&]
                               { frame(view, kStep); });
                    else
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             { frame(view, kStep); }));
                    // Within the picture: 60 degrees high, a little less than what the camera shows across.
                    std::map<u64, glm::vec3> now;
                    for (const auto& body : GuestCrowd::Members(*scene))
                    {
                        for (const auto& member : body)
                            now.emplace(member.StableID, scene->RebasedToAbsolute(glm::vec3(member.Transform[3])));
                    }
                    for (const auto& [id, at] : now)
                    {
                        const auto was = before.find(id);
                        const glm::vec3 to = at - view.Eye;
                        if (!kept || glm::dot(glm::normalize(to), glm::normalize(view.Target - view.Eye)) < 0.85f || glm::length(to) > 90.0f)
                            continue;
                        inView.insert(id);
                        if (was != before.end())
                            longest = std::max(longest, glm::distance(at, was->second));
                    }
                    before = std::move(now);
                    if (kept && !dry)
                        ASSERT_FALSE(CaptureUIComposite(directory / film / std::format("{:05}.png", number)).empty());
                    number += kept ? 1 : 0;
                }
                std::cout << "[Arrival] " << view.Name << ": frames " << first << " to " << number << ", from second " << from << ", " << inView.size() << " people in view, the longest step " << longest << " m\n";
                EXPECT_LT(longest, GuestCrowd::kWatchMetresPerSecond * kStep) << "somebody jumps in " << view.Name;
                EXPECT_GT(number, first + 60) << view.Name;
            };
            // The morning's full queue at the tow, from above and lower down: who joins it, and who comes down to it (#2377).
            if (film == "queue")
            {
                // The first time so many wait there.
                constexpr u32 kFull = 30;
                u64 begins = today + kDay + 9 * 3'600;
                u32 waiting = 0;
                for (; waiting < kFull && begins < today + kDay + 15 * 3'600; begins += 120)
                {
                    ASSERT_NO_FATAL_FAILURE(watch(begins));
                    waiting = 0;
                    for (const auto& lift : Lifts::Find(*scene)->Operated)
                        waiting = std::max(waiting, lift.QueueLength());
                    if (begins % 1'200 == 0)
                        std::cout << "[Arrival] " << (begins % kDay) / 60 << " minutes: " << waiting << " wait\n";
                }
                begins = Clock::Now(*scene);
                ASSERT_GE(waiting, kFull) << "no full queue that day";
                std::cout << "[Arrival] " << waiting << " wait at minute " << (begins % kDay) / 60 << "\n";
                unseen([&]
                       { frame(strategy("Queue", stop, 40.0f), kStep); });
                const auto* lifts = GuestCrowd::LiftFrame(*scene);
                ASSERT_TRUE(lifts && !lifts->Lines.empty());
                const auto& line = lifts->Lines.begin()->second;
                const glm::vec3 foot = line.Stations[0].Origin, up(std::sin(line.Yaw), 0.0f, std::cos(line.Yaw)), side(up.z, 0.0f, -up.x);
                const auto above = [&](std::string name, const glm::vec3& eye, f32 over, const glm::vec3& target)
                { return View{ std::move(name), glm::vec3(eye.x, onGround({ eye.x, eye.z }).y + over, eye.z), onGround({ target.x, target.z }) + glm::vec3(0.0f, 1.0f, 0.0f) }; };
                const auto first = above("QueueAbove", foot + 26.0f * side - 8.0f * up, 17.0f, foot + 4.0f * side - 6.0f * up);
                const auto second = above("QueueNear", foot + 17.0f * side - 17.0f * up, 4.0f, foot + 3.0f * side - 4.0f * up);
                ASSERT_NO_FATAL_FAILURE(take(first, static_cast<f64>(begins) + 4.0, static_cast<f64>(begins) + 34.0));
                ASSERT_NO_FATAL_FAILURE(take(second, static_cast<f64>(begins) + 38.0, static_cast<f64>(begins) + 63.0));
                const auto third = above("QueueBoarding", foot + 8.0f * side + 5.0f * up, 2.6f, foot + 1.6f * side + 1.0f * up);
                ASSERT_NO_FATAL_FAILURE(take(third, static_cast<f64>(begins) + 67.0, static_cast<f64>(begins) + 82.0));
                return;
            }
            struct Moment
            {
                f64 At = 0.0;
                u64 Place = 0;
            };
            // The next moment `wanted` names: at once if two of them are close together, else the first one after ten minutes.
            const auto seek = [&](u64 from, const auto& wanted) -> std::optional<Moment>
            {
                for (u64 minute = from; minute < from + 40 * 60; minute += 60)
                {
                    watch(minute);
                    LookAhead::State ahead;
                    unseen([&]
                           { LookAhead::Refresh(*scene, ahead); });
                    std::vector<Moment> moments;
                    for (const auto& guest : Guests::Find(*scene)->Present)
                        wanted(guest, false, moments);
                    for (const auto& act : ahead.Known())
                        wanted(act.After, true, moments);
                    std::erase_if(moments, [&](const Moment& moment)
                                  { return moment.At < static_cast<f64>(minute + 10) || moment.At > static_cast<f64>(minute + 100); });
                    std::ranges::sort(moments, {}, &Moment::At);
                    for (sizet i = 0; i < moments.size(); ++i)
                    {
                        const bool company = i + 1 < moments.size() && moments[i + 1].Place == moments[i].Place && moments[i + 1].At < moments[i].At + 12.0;
                        if (company || minute >= from + 10 * 60)
                            return moments[i];
                    }
                }
                return std::nullopt;
            };
            const auto isHouse = [](u64 place)
            { return std::ranges::find(A::Places::kHouses, A::Unpack(place), &A::Places::House::At) != A::Places::kHouses.end(); };
            // The last coaches wait for everybody after the lifts have closed.
            const auto last = A::RunAt(today + (16 * 60 + 35) * 60, Clock::ConfigOf(clock));
            ASSERT_TRUE(last) << "the coaches of the evening";
            const u64 run = last->At;

            const auto sets = seek(today + (16 * 60 + 5) * 60, [&](const Guests::Guest& guest, bool coming, std::vector<Moment>& out)
                                   {
                if (coming && guest.Act == Guests::Activity::Walking && guest.About == Guests::Errand::Home && !isHouse(guest.Where))
                    out.push_back({ static_cast<f64>(guest.Since), guest.Where }); });
            ASSERT_TRUE(sets) << "nobody sets off home from the lift";
            const glm::vec3 lift = onGround(Metres(A::Unpack(sets->Place)));
            ASSERT_NO_FATAL_FAILURE(take(strategy("Lift", lift, 20.0f), sets->At - 1.5, sets->At + 15.0));

            const auto gets = seek(Clock::Now(*scene) / 60 * 60 + 60, [&](const Guests::Guest& guest, bool, std::vector<Moment>& out)
                                   {
                if (guest.Act == Guests::Activity::Walking && guest.About == Guests::Errand::Home && isHouse(guest.Destination))
                    out.push_back({ static_cast<f64>(guest.WakeAt), guest.Destination }); });
            ASSERT_TRUE(gets) << "nobody comes home to the village";
            const auto& house = *std::ranges::find(A::Places::kHouses, A::Unpack(gets->Place), &A::Places::House::At);
            const f32 yaw = static_cast<f32>(house.Yaw) * 0.001f;
            const glm::vec3 out(std::sin(yaw), 0.0f, std::cos(yaw)), side(out.z, 0.0f, -out.x), home = onGround(Metres(house.At));
            const glm::vec3 eye = home + 27.0f * out + 9.0f * side;
            ASSERT_NO_FATAL_FAILURE(take({ "House", glm::vec3(eye.x, std::max(groundAt({ eye.x, eye.z }), home.y) + 9.0f, eye.z), home + 8.0f * out + glm::vec3(0.0f, 1.0f, 0.0f) },
                                         gets->At - 14.0, gets->At + 0.5));

            ASSERT_LT(Clock::Now(*scene), run) << "too late for the coach";
            ASSERT_NO_FATAL_FAILURE(watch(run + 60));
            ASSERT_NO_FATAL_FAILURE(take(strategy("Coach", onGround(Metres(A::Places::kStop) + kDoorsFrom), 25.0f), static_cast<f64>(run + 100), static_cast<f64>(run + 127)));
            ASSERT_LT(Clock::Now(*scene), last->Leaves - 60) << "too late to see it leave";
            ASSERT_NO_FATAL_FAILURE(watch(last->Leaves / 60 * 60 - 60));
            ASSERT_NO_FATAL_FAILURE(take(strategy("Leaving", stop, 60.0f), static_cast<f64>(last->Leaves) - 3.0, static_cast<f64>(last->Leaves) + 15.0));
            return;
        }
        if (!film.empty())
        {
            // One coach from the forest's edge to the last of its passengers, and how it leaves; then its
            // doors from near by, half as fast.
            const u64 stops = today + kDay + (film == "afternoon" ? (14 * 60 + 35) * 60 : (8 * 60 + 55) * 60);
            struct Shot
            {
                std::string Name;
                f32 Distance, Step;
                std::vector<std::pair<u64, u64>> Parts;
            };
            std::vector shots{ Shot{ "far", 95.0f, 4.0f / 15.0f, { { stops - 40, stops + 165 }, { stops + 290, stops + 370 } } },
                               Shot{ "near", 27.0f, 2.0f / 15.0f, { { stops - 14, stops + 125 } } } };
            // Or only the moment when most people stand there.
            if (film == "gathering")
                shots = { Shot{ "near", 27.0f, 2.0f / 15.0f, { { stops + 35, stops + 70 } } } };
            u64 later = 0;
            for (const Shot& shot : shots)
            {
                const View view = strategy("Film", shot.Distance < 50.0f ? onGround(Metres(A::Places::kStop) + kDoorsFrom) : stop, shot.Distance);
                u32 number = 0;
                for (const auto& [from, to] : shot.Parts)
                {
                    ASSERT_NO_FATAL_FAILURE(order(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
                    ASSERT_NO_FATAL_FAILURE(advance((later + from) / 60 * 60));
                    ASSERT_NO_FATAL_FAILURE(order(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
                    for (u32 i = 0; i < 1'500 && GuestCrowd::PresentationSeconds(*scene) < static_cast<f64>(later + to); ++i)
                    {
                        // Up to its first second nothing is kept: the picture settles.
                        const bool kept = GuestCrowd::PresentationSeconds(*scene) >= static_cast<f64>(later + from);
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             { frame(view, shot.Step); }));
                        if (kept)
                            ASSERT_FALSE(CaptureUIComposite(directory / film / shot.Name / std::format("{:05}.png", number++)).empty());
                    }
                }
                EXPECT_GT(number, 200u) << shot.Name;
                later += A::Tuning::kEverySeconds; // the next shot is of the next coach
            }
            return;
        }

        // Only the people who wait in the evening, from above and from the ground, and the yard at the village road's end.
        if (Env::Get("OLO_KESTREL_ARRIVAL_ONLY").value_or("") == "waiting")
        {
            ASSERT_NO_FATAL_FAILURE(advance(today + (16 * 60 + 36) * 60));
            const glm::vec3 waiting = onGround(Metres(A::Places::kStop) + 1.9f * kDoorsFrom);
            ASSERT_NO_FATAL_FAILURE(shoot(strategy("Waiting_Above", onGround(Metres(A::Places::kStop) + kDoorsFrom), 25.0f), ""));
            ASSERT_NO_FATAL_FAILURE(shoot(standing("Waiting_EyeHeight", waiting, { -1.0f, 0.5f }, 17.0f), ""));
            const auto& street = A::Places::kRoad;
            const glm::vec3 yard = onGround(Metres(street.back()));
            ASSERT_NO_FATAL_FAILURE(shoot(strategy("Yard_Above", yard, 24.0f), ""));
            // The house by the yard, from where the evening's film sees it.
            const auto& house = *std::ranges::min_element(A::Places::kHouses, {}, [&](const auto& one)
                                                          { return glm::distance(Metres(one.At), Metres(street.back())); });
            const f32 yaw = static_cast<f32>(house.Yaw) * 0.001f;
            const glm::vec3 out(std::sin(yaw), 0.0f, std::cos(yaw)), side(out.z, 0.0f, -out.x), home = onGround(Metres(house.At));
            const glm::vec3 eye = home + 27.0f * out + 9.0f * side;
            ASSERT_NO_FATAL_FAILURE(shoot({ "Yard_House", glm::vec3(eye.x, std::max(onGround({ eye.x, eye.z }).y, home.y) + 9.0f, eye.z), home + 8.0f * out + glm::vec3(0.0f, 1.0f, 0.0f) }, ""));
            ASSERT_NO_FATAL_FAILURE(shoot(standing("Yard_EyeHeight", yard, Metres(street[street.size() - 4]) - Metres(street.back()), 14.0f), ""));
            return;
        }

        if (autumn)
        {
            const auto look = [&](const std::string& suffix)
            {
                const glm::vec3 village = onGround(Metres(A::Places::kGate));
                const auto& street = A::Places::kRoad;
                ASSERT_NO_FATAL_FAILURE(shoot({ "Start_Opening", FirstDescent::kOverlook, FirstDescent::OverlookTarget() }, suffix));
                ASSERT_NO_FATAL_FAILURE(shoot(strategy("Start_Stop35m", stop, 35.0f), suffix));
                ASSERT_NO_FATAL_FAILURE(shoot(strategy("Start_Village220m", village, 220.0f), suffix));
                ASSERT_NO_FATAL_FAILURE(shoot(standing("Start_VillageEyeHeight", village, Metres(street[street.size() - 6]) - Metres(A::Places::kGate), 34.0f), suffix));
            };
            const auto lies = [&]
            { return Snow::DepthAt(*scene, Metres(A::Places::kStop)); };
            ASSERT_NO_FATAL_FAILURE(advance(11 * 3'600));
            std::cout << "[Arrival] 1 November: " << lies() << " m of snow at the stop\n";
            EXPECT_LT(lies(), 0.02f) << "a green meadow";
            ASSERT_NO_FATAL_FAILURE(look("_November"));
            u64 day = 1;
            for (; day < 110 && lies() < 0.15f; ++day)
                ASSERT_NO_FATAL_FAILURE(advance(day * kDay + 11 * 3'600));
            std::cout << "[Arrival] " << day << " days later: " << lies() << " m of snow at the stop\n";
            ASSERT_GE(lies(), 0.15f);
            ASSERT_NO_FATAL_FAILURE(look("_Snow"));
            return;
        }

        ASSERT_NO_FATAL_FAILURE(advance(today + (11 * 60 + 17) * 60));
        // The coach at the stop from near to far, from its closest level and from the level it takes (#2354), and
        // the first again: what moves by itself.
        if (Env::Get("OLO_KESTREL_ARRIVAL_ONLY").value_or("") == "levels")
        {
            const bool before = Levers::InstancedFullDetail();
            for (const f32 metres : { 12.0f, 25.0f, 45.0f, 135.0f, 400.0f })
            {
                const View view = strategy(std::format("Levels_{:.0f}m", metres), metres < 50.0f ? onGround(Metres(A::Places::kStop) + kDoorsFrom) : stop, metres);
                std::array<std::vector<u8>, 3> pictures;
                for (const auto& [arm, name, full] : { std::tuple{ 0, "_Full", true }, std::tuple{ 1, "_Levels", false }, std::tuple{ 2, "_Full2", true } })
                {
                    Levers::SetInstancedFullDetail(full);
                    shoot(view, name);
                    pictures[static_cast<sizet>(arm)] = ReadUIComposite();
                }
                Levers::SetInstancedFullDetail(before);
                if (::testing::Test::HasFatalFailure())
                    return;
                std::cout << "[Arrival] " << view.Name << " levels change " << DifferingPixels(pictures[0], pictures[1]) << " pixels, moving things "
                          << DifferingPixels(pictures[0], pictures[2]) << "\n";
            }
            return;
        }
        std::vector<View> views;
        views.push_back({ "Opening", FirstDescent::kOverlook, FirstDescent::OverlookTarget() });
        views.push_back(strategy("Stop_Strategy120m", stop, 120.0f));
        views.push_back(strategy("Stop_Strategy35m", stop, 35.0f));
        const glm::vec3 village = onGround(Metres(A::Places::kGate));
        views.push_back(strategy("Village_Strategy220m", village, 220.0f));
        views.push_back(standing("Stop_EyeHeight", stop, { 1.0f, 0.6f }, 26.0f));
        const auto& road = A::Places::kRoad;
        const auto along = [&](sizet index)
        { return onGround(Metres(road[index])); };
        const auto way = [&](sizet index)
        { return Metres(road[index + 1]) - Metres(road[index]); };
        views.push_back(strategy("Road_Strategy300m", along(30), 300.0f));
        views.push_back(strategy("Road_Strategy900m", along(30), 900.0f));
        views.push_back(standing("Road_EyeHeight", along(30), way(30), 22.0f));
        views.push_back(standing("Gallery_EyeHeight", along(1), way(1), 45.0f));
        // From the road, where no tree stands in the way.
        views.push_back(standing("Village_EyeHeight", village, Metres(road[road.size() - 6]) - Metres(A::Places::kGate), 34.0f));
        for (const View& view : views)
            ASSERT_NO_FATAL_FAILURE(shoot(view, ""));
        // The other rendering paths, for the stop with its coach.
        const RenderingPath authored = scene->GetRenderingPath();
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            scene->SetRenderingPath(path);
            SceneTransition::ApplySceneRenderSettings(*scene);
            ASSERT_NO_FATAL_FAILURE(shoot(views[2], std::string("_") + std::string(ToToken(path))));
        }
        scene->SetRenderingPath(authored);
        SceneTransition::ApplySceneRenderSettings(*scene);

        const auto& guests = *Guests::Find(*scene);
        const auto minute = [&]
        { ASSERT_NO_FATAL_FAILURE(advance(Clock::Now(*scene) / 60 * 60 + 60)); };
        // As the crowd draws them now, or nothing.
        const auto drawn = [&](u64 guest) -> std::optional<glm::mat4>
        {
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                {
                    if (member.StableID == (guest & ~Lifts::kGuestRiderBit))
                        return member.Transform;
                }
            }
            return std::nullopt;
        };

        // Somebody on the way to the lift with the skis, close by: from ahead and from the side the skis are on (#2292).
        std::optional<glm::mat4> carries;
        for (u32 i = 0; i < 180 && !carries; ++i)
        {
            ASSERT_NO_FATAL_FAILURE(minute());
            ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                 { frame(views[1], 1.0f / 60.0f); }));
            for (const auto& guest : guests.Present)
            {
                // On the way for a while, and not at its end, where they put the skis on.
                const u64 now = Clock::Now(*scene);
                if (!carries && guest.Act == Guests::Activity::Walking && guest.About == Guests::Errand::Station && guest.Since + 5 < now && guest.WakeAt > now + 15)
                    carries = drawn(guest.Id);
            }
        }
        ASSERT_TRUE(carries) << "nobody walks to the lift";
        {
            const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3((*carries)[3]));
            const glm::vec2 ahead = glm::normalize(glm::vec2((*carries)[2].x, (*carries)[2].z));
            const glm::vec2 right(-ahead.y, ahead.x);
            ASSERT_NO_FATAL_FAILURE(shoot(standing("Carrying_Ahead", at - glm::vec3(0.0f, 0.4f, 0.0f), ahead + 0.35f * right, 3.4f), ""));
            ASSERT_NO_FATAL_FAILURE(shoot(standing("Carrying_Side", at - glm::vec3(0.0f, 0.4f, 0.0f), right + 0.2f * ahead, 3.4f), ""));
        }

        // Somebody falls; the patrol brings them down the run, and a sled goes on to the stop.
        const auto skier = [&]() -> u64
        {
            for (const auto& guest : guests.Present)
            {
                if (guest.Act == Guests::Activity::Skiing && guest.Day.Injured == 0 && guest.WakeAt > Clock::Now(*scene) + 30)
                    return guest.Where;
            }
            return 0;
        };
        for (u32 i = 0; i < 120 && skier() == 0; ++i)
            ASSERT_NO_FATAL_FAILURE(minute());
        ASSERT_NE(skier(), 0u);
        ASSERT_NO_FATAL_FAILURE(order(Guests::kInjureSkierCommand, Guests::InjureSkierCommand{ skier() }));
        const auto brought = [&]() -> const Guests::Guest*
        {
            for (const auto& guest : guests.Present)
            {
                if (guest.Act == Guests::Activity::Brought)
                    return &guest;
            }
            return nullptr;
        };
        for (u32 i = 0; i < 120 && !brought(); ++i)
            ASSERT_NO_FATAL_FAILURE(minute());
        ASSERT_TRUE(brought()) << "nobody is on a sled";
        for (int i = 0; i < 4; ++i)
            ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                 { frame(views[1], 1.0f / 60.0f); }));
        const auto rider = drawn(brought()->Id);
        ASSERT_TRUE(rider) << "whoever is on the sled is drawn";
        const glm::vec3 sled = scene->RebasedToAbsolute(glm::vec3((*rider)[3]));
        ASSERT_NO_FATAL_FAILURE(shoot(strategy("Sled_Strategy25m", sled, 25.0f), ""));
        ASSERT_NO_FATAL_FAILURE(shoot(standing("Sled_EyeHeight", sled, { 1.0f, 0.5f }, 6.0f), ""));
    }
} // namespace Kestrel::Tests
