// OLO_TEST_LAYER: L6

// The way into the start valley and out of it as the game shows it (#2209): the road with its
// gallery, a coach at the stop, the village, people on foot and somebody hurt on the sled, on a
// clear winter morning of First Descent.
// Run in its own process with OLO_KESTREL_ARRIVAL=vulkan or gl. Nothing is shown on screen.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/arrival/.
// OLO_KESTREL_ARRIVAL_FILM=morning or afternoon writes numbered frames of one coach at the stop
// instead, 15 a second: "far" four times as fast as the watch speed, about 70 s, "near" its doors twice as fast; "gathering" only the people at the stop, 17 s.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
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
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
        const bool vulkan = *mode == "vulkan";
        const auto film = Env::Get("OLO_KESTREL_ARRIVAL_FILM").value_or("");
        ASSERT_TRUE(film.empty() || film == "morning" || film == "afternoon" || film == "gathering") << film;

        VisualCaptureDevice device;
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
        start.StartYear = 1960;
        start.StartMonth = 1;
        start.StartDay = 6;
        scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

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
        u64 today = 0;
        for (u64 day = kFirstDay; day < kFirstDay + 40 && today == 0; ++day)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + 11 * 3'600, 0));
            const auto sky = Weather::Sample(*scene, { FirstDescent::Metres(FirstDescent::kBase).x, 0.0f, FirstDescent::Metres(FirstDescent::kBase).y });
            ASSERT_TRUE(sky);
            if (sky->CloudFraction < 0.2f && Climate::Kind(*sky) == Climate::Precipitation::None)
                today = day * kDay;
        }
        ASSERT_NE(today, 0u) << "no clear morning in 40 days";

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        // Time passes, and orders are given, without a picture: what a step draws or bakes outside
        // the device's frame is lost on Vulkan (the far trees' atlas came out empty).
        const auto unseen = [&](const auto& what)
        {
            scene->SetRenderingEnabled(false);
            what();
            scene->SetRenderingEnabled(true);
        };
        const auto advance = [&](u64 when)
        { unseen([&]
                 { ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, when, 0)); }); };
        const auto order = [&](std::string_view command, const auto& payload)
        { unseen([&]
                 { ASSERT_NO_FATAL_FAILURE(Apply(*scene, command, payload)); }); };
        scene->SetRenderingEnabled(true);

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

        ASSERT_NO_FATAL_FAILURE(advance(today + (11 * 60 + 17) * 60));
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
