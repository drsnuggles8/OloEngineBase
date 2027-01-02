// OLO_TEST_LAYER: L6

// Which way the snow goes over the picture in KestrelStart.olo's valley (#2308, #2281): still, panned, zoomed,
// tilted and turned with the player's own camera rig, at the watch speed, 10 and 3600 seconds a second and in a
// pause, near the ground and from the map view. Every flake in the picture is followed from frame to frame.
// Windowless 1920x1080 in a process of its own with OLO_KESTREL_SNOWFALL=gl or vulkan. No window is shown.
//   OLO_KESTREL_SNOWFALL_SAVE=<file>   the player's resort in place of the empty valley
//   OLO_KESTREL_SNOWFALL_FILM=1        the frames of each case of NoFlakeClimbsThePicture as JPEGs
//   OLO_KESTREL_SNOWFALL_FILM=Before or Now   only five seconds of snowfall, storm and rain in that look of
//                                      NoFlakeSeemsToClimbAtAnyFrameRate, before trees without snow
//   OLO_KESTREL_SNOWFALL_HALF=1 or 2   only that half of the cases of NoFlakeSeemsToClimbAtAnyFrameRate
// Output: OloEditor/assets/tests/visual/snowfall/<backend>/ (git-ignored): a picture per case and the ways of its
// flakes over eight frames as a CSV (x0,y0,x1,y1 in pixels, radius in pixels).
//
// Three strengths of snowfall (#2308) are a run of their own, OLO_KESTREL_STORMS=gl or vulkan:
//   OLO_KESTREL_STORMS_HOUR=<11>       the hour of the day; 16 for dusk
//   OLO_KESTREL_STORMS_STILLS=1        only a picture of each strength and of a clear day, at 2560x1440
//                                      2: of a snowfall and a storm alone, near and from 300 m
//   OLO_KESTREL_STORMS_COST=1          only what a storm costs on the graphics card, with and without what #2308 added, and a clear day
// Output: OloEditor/assets/tests/visual/storms/<backend>/.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "Kestrel/Simulation/FirstDescentLab.h"

#include "../../../../OloEngine/tests/Rendering/SnowfallDirection.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Snow/SnowEjectaSystem.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;
        using OloEngine::Tests::SnowfallDirection;
        using OloEngine::Tests::SnowfallReading;
        using OloEngine::Tests::SnowfallWays;

        constexpr f32 kStep = 1.0f / 30.0f;
        constexpr u32 kFilmFrames = 30;
        constexpr f32 kAspect = static_cast<f32>(kCaptureWidth) / static_cast<f32>(kCaptureHeight);

        struct Case
        {
            const char* Name;
            f32 Distance;
            f32 Tilt; // degrees; the rig's own for the distance, unless the player tilted it
            StrategyCameraIntent Intent;
            u32 Speed = Clock::kWatchSpeed;
            bool Sideways = false; // a turn sweeps the picture: counted, not judged
        };

        StrategyCameraIntent Pan(f32 right, f32 forward)
        {
            StrategyCameraIntent intent;
            intent.PanRate = { right, forward };
            return intent;
        }

        StrategyCameraIntent Zoom(f32 rate)
        {
            StrategyCameraIntent intent;
            intent.ZoomRate = rate;
            return intent;
        }

        StrategyCameraIntent TiltBy(f32 radiansASecond)
        {
            StrategyCameraIntent intent;
            intent.Gesture = StrategyCameraGesture::Turn;
            intent.Turn = { 0.0f, radiansASecond * kStep };
            return intent;
        }

        StrategyCameraIntent TurnBy(f32 rate)
        {
            StrategyCameraIntent intent;
            intent.TurnRate = rate;
            return intent;
        }

        // The look of the game is the scene's: both keep the snow falling down the picture.
        TEST(KestrelSnowfall, TheGamesScenesKeepTheSnowFallingDownThePicture)
        {
            for (const char* name : { "KestrelStart.olo", "KestrelShell.olo", "KestrelStress.olo" })
            {
                auto scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes" / name));
                EXPECT_TRUE(scene->GetPrecipitationSettings().FallsDownTheScreen) << name;
                if (std::string_view(name) == "KestrelStress.olo")
                    continue; // a measure of speed, without the fog that draws a storm
                // And a storm looks like one (#2308).
                EXPECT_GT(scene->GetPrecipitationSettings().StormFlakeSize, 1.0f) << name;
                EXPECT_GT(scene->GetPrecipitationSettings().StormVeil, 0.0f) << name;
                EXPECT_GT(scene->GetPrecipitationSettings().StormHaze, 0.0f) << name;
            }
        }

        TEST(KestrelSnowfallVisualEvidence, NoFlakeClimbsThePicture)
        {
            const auto mode = Env::Get("OLO_KESTREL_SNOWFALL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_SNOWFALL=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool film = Env::Get("OLO_KESTREL_SNOWFALL_FILM").value_or("") == "1";
            const auto save = Env::Get("OLO_KESTREL_SNOWFALL_SAVE");
            const bool resort = save && !save->empty();

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL snowfall"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            if (resort)
            {
                std::vector<u8> payload;
                ASSERT_TRUE(SaveGameFile::ReadPayload(*save, payload)) << *save;
                ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, payload));
            }
            else
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, 10, 11));
                for (int i = 0; i < 12; ++i)
                    scene->OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace
            }
            const auto snow = [&]()
            {
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = -6.0f;
                    sky->WindMetresPerSecond = 5.0f;
                    sky->GustMetresPerSecond = 12.0f;
                    sky->PrecipitationMm = 20.0f;
                    sky->CloudFraction = 0.8f;
                }
                weather->Today.PrecipitationStartHour = 0;
                weather->Today.PrecipitationHours = 24;
            };
            ASSERT_NO_FATAL_FAILURE(snow());

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& lens = camera.GetComponent<CameraComponent>().Camera;
            const f32 tanHalfFov = std::tan(0.5f * lens.GetPerspectiveVerticalFOV());
            {
                const auto& saved = camera.GetComponent<TransformComponent>();
                std::cout << "[Snowfall] the scene's own camera looks down by " << glm::degrees(-saved.GetRotationEuler().x) << " degrees at y " << saved.Translation.y << '\n';
            }
            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            f32 now = Time::GetTime();
            const auto frame = [&]()
            {
                now += kStep;
                Time::SetMockTime(now);
                device.Frame([&]()
                             {
                    WinterLook::Present(*scene, kStep);
                    scene->OnUpdateRuntime(Timestep{ kStep }); });
            };
            const auto choose = [&](u32 speed)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            };
            const auto view = [&]()
            {
                const auto& at = camera.GetComponent<TransformComponent>();
                return PrecipitationView::FromMatrices(at.Translation, glm::inverse(at.GetTransform()), lens.GetProjection());
            };

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/snowfall" / *mode;
            std::filesystem::create_directories(directory);

            // The rig, as the player's keys and mouse drive it, over level ground at the height of the place.
            const glm::vec3 focus = scene->AbsoluteToRebased(FirstDescent::OverlookTarget());
            StrategyCameraWorld world;
            world.Ground = [&](glm::vec2, f32 radius) -> std::optional<f32>
            { return focus.y + radius; };
            world.Ray = [&](const glm::vec3& origin, const glm::vec3& direction) -> std::optional<f32>
            { return direction.y < -1e-4f && origin.y > focus.y ? std::optional((focus.y - origin.y) / direction.y) : std::nullopt; };
            const StrategyCameraSettings limits{ glm::vec2(-4990.0f), glm::vec2(4990.0f) };
            StrategyCameraLens rigLens;
            rigLens.TanHalfFov = tanHalfFov;
            rigLens.Aspect = kAspect;
            // Down the wind: what drifts away from the camera climbs the most.
            const auto& wind = scene->GetWindSettings().Direction;
            const f32 yaw = std::atan2(-wind.x, -wind.z);

            constexpr u32 k10 = 1; // 10 seconds a second
            const Case cases[] = {
                { "Still_30m", 30.0f, 27.0f, {} },
                { "Still_30m_10", 30.0f, 27.0f, {}, k10 },
                { "Still_30m_3600", 30.0f, 27.0f, {}, Clock::kMaxSpeed },
                { "Still_300m", 300.0f, 47.0f, {} },
                { "Still_1000m", 1000.0f, 62.0f, {} },
                { "Still_3000m", 3000.0f, 73.0f, {} },
                { "Still_300m_TiltedDown", 300.0f, 80.0f, {} },
                { "PanBack_30m", 30.0f, 27.0f, Pan(0.0f, -1.0f) },
                { "PanBack_300m", 300.0f, 47.0f, Pan(0.0f, -1.0f) },
                { "PanForward_300m", 300.0f, 47.0f, Pan(0.0f, 1.0f) },
                { "PanSide_300m", 300.0f, 47.0f, Pan(1.0f, 0.0f) },
                { "ZoomOut", 60.0f, 30.0f, Zoom(1.0f) },
                { "ZoomIn", 600.0f, 55.0f, Zoom(-1.0f) },
                { "TiltDown_100m", 100.0f, 30.0f, TiltBy(0.6f) },
                { "Turn_100m", 100.0f, 36.0f, TurnBy(1.0f), Clock::kWatchSpeed, true },
                { "Paused_Still_300m", 300.0f, 47.0f, {}, 0 },
                { "Paused_PanBack_300m", 300.0f, 47.0f, Pan(0.0f, -1.0f), 0 },
            };
            EXPECT_EQ(Clock::RateOf(Clock::Ensure(*scene), k10), 10u);
            EXPECT_EQ(Clock::RateOf(Clock::Ensure(*scene), Clock::kMaxSpeed), 3600u);
            for (int i = 0; i < kWarmupFrames; ++i)
                frame();
            for (const bool kept : { false, true })
            {
                u32 risingInAll = 0;
                for (const auto& shot : cases)
                {
                    ASSERT_NO_FATAL_FAILURE(snow());
                    // At 3600 seconds a second the day is over in 24 seconds: the snow gathers before.
                    ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
                    StrategyCameraRig rig;
                    rig.LookFrom(limits, focus, yaw, glm::radians(shot.Tilt), shot.Distance);
                    const auto show = [&]()
                    {
                        auto& at = camera.GetComponent<TransformComponent>();
                        at.Translation = rig.GetPose().Position;
                        at.SetRotationEuler(rig.GetPose().Rotation);
                    };
                    show();
                    scene->GetPrecipitationSettings().FallsDownTheScreen = kept;
                    for (u32 i = 0; i < 12 * 30; ++i) // as long as a flake lives
                        frame();
                    ASSERT_TRUE(scene->GetPrecipitationSettings().Enabled) << "it does not snow";
                    ASSERT_NO_FATAL_FAILURE(choose(shot.Speed));
                    for (u32 i = 0; i < 3; ++i)
                        frame();

                    const std::string name = std::format("{}{}_{}", resort ? "Resort_" : "", shot.Name, kept ? "Now" : "Before");
                    std::ofstream csv(directory / (name + ".csv"));
                    SnowfallDirection direction;
                    auto before = SnowfallReading::Take(view(), kAspect);
                    for (u32 i = 0; i < kFilmFrames; ++i)
                    {
                        (void)rig.Step(kStep, shot.Intent, rigLens, world);
                        show();
                        frame();
                        if (i < 8 || i >= kFilmFrames - 8)
                        {
                            auto read = SnowfallReading::Take(view(), kAspect);
                            if (i > 0 && i != kFilmFrames - 8)
                            {
                                const auto ways = SnowfallWays(before, read);
                                direction.Count(ways);
                                constexpr f32 half = 0.5f * static_cast<f32>(kCaptureHeight);
                                if (i >= kFilmFrames - 8)
                                {
                                    for (const auto& way : ways)
                                        csv << std::format("{:.1f},{:.1f},{:.1f},{:.1f},{:.2f}\n", (way.From.x + kAspect) * half, (1.0f - way.From.y) * half,
                                                           (way.To.x + kAspect) * half, (1.0f - way.To.y) * half, 0.5f * way.Size / (way.To.z * tanHalfFov) * half);
                                }
                            }
                            before = std::move(read);
                        }
                        if (film)
                            ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:03}.jpg", name, i), ReadUIComposite()));
                    }
                    const f32 highest = direction.Highest * 0.5f * static_cast<f32>(kCaptureHeight);
                    const auto air = PrecipitationSystem::GetStatistics();
                    (void)CaptureUIComposite(directory / (name + ".png"));
                    std::cout << std::format("[Snowfall] {} {} tilt {:.0f} snowfall {:.2f}: {} of {} ways go up ({:.1f} %), at most {:.1f} pixels a frame; {} near, {} far in the air, {:.2f} ms\n", *mode, name,
                                             glm::degrees(-rig.GetPose().Rotation.x), scene->GetPrecipitationSettings().Intensity, direction.Rising, direction.Seen,
                                             100.0 * direction.Rising / std::max(direction.Seen, 1u), highest, air.NearFieldAlive, air.FarFieldAlive, air.GPUTimeMs);
                    EXPECT_GT(direction.Seen, 100u) << name << ": too few flakes in the picture to tell";
                    if (kept && !shot.Sideways)
                        EXPECT_EQ(direction.Rising, 0u) << name;
                    risingInAll += direction.Rising;
                }
                if (!kept)
                    EXPECT_GT(risingInAll, 1000u) << "control: as it was, snow climbs";
            }
        }

        // The real guard of what is up and what is down: it looks for the particle in the picture. The tests around
        // it follow flakes by their positions, which were right all the while Vulkan drew them upside down.
        TEST(KestrelSnowfallVisualEvidence, AParticleIsDrawnWhereItIsAndFallsDownThePicture)
        {
            const auto mode = Env::Get("OLO_KESTREL_SNOWFALL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_SNOWFALL=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL one particle"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, 10, 11));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f });
            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const f32 tanHalfFov = std::tan(0.5f * camera.GetComponent<CameraComponent>().Camera.GetPerspectiveVerticalFOV());
            const glm::vec3 focus = scene->AbsoluteToRebased(FirstDescent::OverlookTarget());
            StrategyCameraRig rig;
            rig.LookFrom({ glm::vec2(-4990.0f), glm::vec2(4990.0f) }, focus, 0.0f, glm::radians(27.0f), 60.0f);
            auto& at = camera.GetComponent<TransformComponent>();
            at.Translation = rig.GetPose().Position;
            at.SetRotationEuler(rig.GetPose().Rotation);
            const auto frame = [&](const f32 step)
            {
                device.Frame([&]()
                             {
                    WinterLook::Present(*scene, step);
                    scene->OnUpdateRuntime(Timestep{ step }); });
            };
            for (int i = 0; i < kWarmupFrames; ++i)
                frame(kStep);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 })); // in a pause the snow hangs still

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/snowfall" / *mode;
            std::filesystem::create_directories(directory);
            const glm::mat4 pose = at.GetTransform();
            constexpr f32 kAhead = 20.0f;
            constexpr f32 kUp = 0.5f; // of half the picture's height
            const glm::vec3 place = glm::vec3(pose * glm::vec4(0.3f * kAhead * tanHalfFov, kUp * kAhead * tanHalfFov, -kAhead, 1.0f));
            // The magenta in the picture: how much of it, and its middle in pixels from the top left.
            struct Found
            {
                u32 Pixels = 0;
                glm::vec2 Middle{};
            };
            const auto find = [&](const std::vector<u8>& pixels)
            {
                Found found;
                for (u32 y = 0; y < kCaptureHeight; ++y)
                {
                    for (u32 x = 0; x < kCaptureWidth; ++x)
                    {
                        const u8* pixel = pixels.data() + (static_cast<sizet>(y) * kCaptureWidth + x) * 4;
                        if (pixel[0] < pixel[1] + 60 || pixel[2] < pixel[1] + 60)
                            continue;
                        ++found.Pixels;
                        found.Middle += glm::vec2(static_cast<f32>(x), static_cast<f32>(y));
                    }
                }
                found.Middle /= static_cast<f32>(std::max(found.Pixels, 1u));
                return found;
            };
            ASSERT_EQ(find(ReadUIComposite()).Pixels, 0u) << "the valley is magenta without any particle";

            for (const bool onTheCard : { false, true })
            {
                const char* name = onTheCard ? "moved on the card" : "moved by the processor";
                Entity entity = scene->CreateEntity("A particle");
                entity.GetComponent<TransformComponent>().Translation = place;
                auto& system = entity.AddComponent<ParticleSystemComponent>().System;
                system.UseGPU = onTheCard;
                system.Looping = false;
                system.WindInfluence = 0.0f;
                system.Emitter.RateOverTime = 0.0f;
                system.Emitter.Bursts.Add({ 0.0f, 1, 1.0f });
                system.Emitter.InitialSpeed = 0.0f;
                system.Emitter.LifetimeMin = system.Emitter.LifetimeMax = 60.0f;
                system.Emitter.InitialSize = 0.8f;
                system.Emitter.InitialColor = { 1.0f, 0.0f, 1.0f, 1.0f };
                for (int i = 0; i < 3; ++i)
                    frame(kStep);
                const auto still = find(CaptureUIComposite(directory / std::format("OneParticle_{}.png", onTheCard ? "Card" : "Processor")));
                system.GravityModule.Enabled = true;
                system.GravityModule.Gravity = { 0.0f, -2.0f, 0.0f };
                for (int i = 0; i < 30; ++i)
                    frame(kStep);
                const auto fallen = find(ReadUIComposite());
                std::cout << std::format("[Snowfall] {} one particle {}: {} pixels around {:.0f}, {:.0f}; a second later {} around {:.0f}, {:.0f}\n", *mode, name, still.Pixels, still.Middle.x, still.Middle.y,
                                         fallen.Pixels, fallen.Middle.x, fallen.Middle.y);
                EXPECT_GT(still.Pixels, 100u) << name;
                EXPECT_NEAR(still.Middle.x, 0.5f * kCaptureWidth + 0.3f * 0.5f * kCaptureHeight, 4.0f) << name;
                EXPECT_NEAR(still.Middle.y, (1.0f - kUp) * 0.5f * kCaptureHeight, 4.0f) << name << ": not at its height in the picture";
                EXPECT_GT(fallen.Pixels, 100u) << name;
                EXPECT_GT(fallen.Middle.y, still.Middle.y + 15.0f) << name << ": what falls does not go down in the picture";
                scene->DestroyEntity(entity);
                for (int i = 0; i < 3; ++i)
                    frame(kStep);
                ASSERT_EQ(find(ReadUIComposite()).Pixels, 0u) << name;
            }

            // For the eye: smoke that rises from the ground, and snow thrown up by something in it.
            {
                Entity entity = scene->CreateEntity("Smoke");
                entity.GetComponent<TransformComponent>().Translation = focus + glm::vec3(-6.0f, 1.0f, 0.0f);
                auto& system = entity.AddComponent<ParticleSystemComponent>().System;
                system.LODDistance1 = 500.0f;
                system.LODMaxDistance = 1000.0f;
                system.SoftParticlesEnabled = true;
                system.Emitter.RateOverTime = 12.0f;
                system.Emitter.InitialSpeed = 0.3f;
                system.Emitter.LifetimeMin = system.Emitter.LifetimeMax = 6.0f;
                system.Emitter.InitialSize = 1.5f;
                system.Emitter.InitialColor = { 0.12f, 0.12f, 0.13f, 0.5f };
                system.GravityModule.Enabled = true;
                system.GravityModule.Gravity = { 0.15f, 0.6f, 0.0f };
                auto& ejecta = Renderer3D::GetSnowEjectaSettings();
                ejecta.Enabled = true;
                ejecta.ParticlesPerDeform = 40;
                ejecta.InitialSize = 0.25f;
                ejecta.EjectaSpeed = 7.0f;
                ejecta.Color = { 0.1f, 0.3f, 0.9f, 1.0f }; // blue, or nobody sees snow on snow
                ejecta.GroundY = focus.y - 20.0f;
                // In the air before the trees, where it is seen: 12 m ahead, a little under the middle.
                const glm::vec3 spray = glm::vec3(pose * glm::vec4(4.0f, -1.0f, -12.0f, 1.0f));
                for (int i = 0; i < 180; ++i)
                {
                    device.Frame([&]()
                                 {
                        SnowEjectaSystem::EmitAt(spray, glm::vec3(3.0f, 0.0f, 0.0f), 0.5f, 0.5f, ejecta);
                        WinterLook::Present(*scene, kStep);
                        scene->OnUpdateRuntime(Timestep{ kStep }); });
                }
                (void)CaptureUIComposite(directory / "SmokeAndSpray.png");
                ejecta = {};
            }
        }

        // What falls, as the eye has it: a spot or a streak, in pixels from the picture's middle, y up.
        struct Shape
        {
            glm::vec2 Tail{};
            glm::vec2 Head{};
            f32 Across = 0.0f;
            sizet Slot = 0; // its place in the buffer, to tell afterwards what a wrong pair was
        };

        std::vector<Shape> ShapesOf(const SnowfallReading& reading, const f32 streakSeconds)
        {
            constexpr f32 kSmallest = 1.5f; // pixels across; smaller ones nobody follows
            constexpr f32 kHalf = 0.5f * static_cast<f32>(kCaptureHeight);
            std::vector<Shape> shapes;
            for (sizet slot = 0; slot < reading.Flakes.size(); ++slot)
            {
                const auto& flake = reading.Flakes[slot];
                const auto head = reading.OnScreen(flake);
                if (!head)
                    continue;
                const f32 across = flake.InitialVelocitySize.w * kHalf / (head->z * reading.View.TanHalfFov);
                if (across < kSmallest)
                    continue;
                // Drawn in its own plane (ParticleBillboardGPUVertex.glsl).
                const glm::vec3 way = glm::vec3(flake.VelocityMaxLifetime) * streakSeconds;
                const glm::vec2 course = glm::vec2(glm::dot(way, reading.View.Right), glm::dot(way, reading.View.Up)) * (kHalf / (head->z * reading.View.TanHalfFov));
                const glm::vec2 at = glm::vec2(*head) * kHalf;
                shapes.push_back({ at - course, at, across, slot });
            }
            return shapes;
        }

        // The eye takes the nearest shape of the next picture for the one it followed (apparent motion): a
        // spot for the nearest spot, a streak for the one that begins where it ended.
        struct Followed
        {
            u32 Seen = 0;
            u32 Rising = 0;
            u32 Itself = 0; // of the rising: the same flake, carried up
            u32 Gone = 0;   // the flake is not in the next picture: a neighbour stands in for it
            u32 SeenByMiddle = 0;
            u32 RisingByMiddle = 0; // the harder question: whatever is nearest, streak or not

            void Count(const std::vector<Shape>& before, const std::vector<Shape>& now)
            {
                constexpr f32 kUp = 1.0f; // pixels
                const auto middle = [](const Shape& shape)
                { return 0.5f * (shape.Tail + shape.Head); };
                // One goes to one: a flake that melts or leaves the picture does not become a neighbour that
                // already has one of its own, it is gone.
                const auto count = [&](const auto& end, const auto& begin, u32& rising)
                {
                    const auto nearest = [](const glm::vec2 from, const std::vector<Shape>& among, const auto& place)
                    {
                        sizet best = 0;
                        for (sizet i = 1; i < among.size(); ++i)
                            best = glm::distance(from, place(among[i])) < glm::distance(from, place(among[best])) ? i : best;
                        return best;
                    };
                    u32 seen = 0;
                    for (sizet i = 0; i < before.size() && !now.empty(); ++i)
                    {
                        const sizet next = nearest(end(before[i]), now, begin);
                        if (nearest(begin(now[next]), before, end) != i)
                            continue;
                        ++seen;
                        if (middle(now[next]).y - middle(before[i]).y <= kUp)
                            continue;
                        ++rising;
                        if (&rising != &Rising)
                            continue;
                        Itself += now[next].Slot == before[i].Slot ? 1u : 0u;
                        Gone += std::ranges::find(now, before[i].Slot, &Shape::Slot) == now.end() ? 1u : 0u;
                    }
                    return seen;
                };
                Seen += count([](const Shape& shape)
                              { return shape.Head; }, [](const Shape& shape)
                              { return shape.Tail; }, Rising);
                SeenByMiddle += count(middle, middle, RisingByMiddle);
            }
        };

        // Positions say where a flake should be drawn, only the picture says where it is: Vulkan drew them upside
        // down, and every flake that fell climbed (owner, 1 January 2027).
        // How much brighter the picture is at the flakes' places than the same places without them, in grey levels.
        f32 BrighterAt(const std::vector<Shape>& shapes, const std::vector<u8>& with, const std::vector<u8>& without, const f32 up, const i32 lower = 0)
        {
            f64 sum = 0.0;
            u32 count = 0;
            for (const auto& shape : shapes)
            {
                const glm::vec2 middle = 0.5f * (shape.Tail + shape.Head);
                const i32 x = static_cast<i32>(std::lround(middle.x)) + static_cast<i32>(kCaptureWidth / 2);
                const i32 y = static_cast<i32>(kCaptureHeight / 2) - static_cast<i32>(std::lround(up * middle.y)) + lower;
                if (shape.Across < 3.0f || x < 0 || y < 0 || x >= static_cast<i32>(kCaptureWidth) || y >= static_cast<i32>(kCaptureHeight))
                    continue;
                const sizet pixel = (static_cast<sizet>(y) * kCaptureWidth + static_cast<sizet>(x)) * 4;
                sum += static_cast<f64>(with[pixel + 1]) - static_cast<f64>(without[pixel + 1]);
                ++count;
            }
            return count == 0 ? 0.0f : static_cast<f32>(sum / count);
        }

        // The middle of the picture at its full size: half as large, a flake is gone.
        void SaveMiddle(const std::filesystem::path& file, const std::vector<u8>& pixels)
        {
            constexpr u32 width = kCaptureWidth / 2;
            constexpr u32 height = kCaptureHeight / 2;
            std::vector<u8> middle;
            middle.reserve(static_cast<sizet>(width) * height * 3);
            for (u32 y = height / 2; y < height / 2 + height; ++y)
            {
                for (u32 x = width / 2; x < width / 2 + width; ++x)
                {
                    const auto pixel = pixels.begin() + (static_cast<std::ptrdiff_t>(y) * kCaptureWidth + x) * 4;
                    middle.insert(middle.end(), pixel, pixel + 3);
                }
            }
            ASSERT_NE(stbi_write_jpg(file.string().c_str(), width, height, 3, middle.data(), 92), 0) << file;
        }

        // Whether the eye can follow a flake at the owner's 16 to 30 pictures a second: one that jumps farther than its
        // neighbours are away is lost, and another taken for it. The test above follows each flake by its place in the
        // buffer, which no eye can. Each case also looks for its flakes in the picture.
        TEST(KestrelSnowfallVisualEvidence, NoFlakeSeemsToClimbAtAnyFrameRate)
        {
            const auto mode = Env::Get("OLO_KESTREL_SNOWFALL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_SNOWFALL=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string film = Env::Get("OLO_KESTREL_SNOWFALL_FILM").value_or("");
            const std::string half = Env::Get("OLO_KESTREL_SNOWFALL_HALF").value_or("");

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL snowfall at a low frame rate"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, 10, 11));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f });

            struct Sky
            {
                const char* Name;
                f32 TemperatureC;
                f32 Millimetres;
                f32 Wind;
                f32 Gust;
            };
            constexpr Sky kLight{ "Light", -6.0f, 3.0f, 3.0f, 6.0f };
            constexpr Sky kSnowfall{ "Snowfall", -6.0f, 11.0f, 5.0f, 12.0f };
            constexpr Sky kStorm{ "Storm", -6.0f, 30.0f, 20.0f, 32.0f };
            constexpr Sky kSleet{ "Sleet", 1.0f, 11.0f, 5.0f, 12.0f };
            constexpr Sky kRain{ "Rain", 6.0f, 11.0f, 5.0f, 12.0f };
            enum class When
            {
                Watched,
                AfterAnAdvance,
                Paused
            };
            struct Case
            {
                const Sky* Weather;
                u32 PicturesASecond;
                When At = When::Watched;
                f32 Distance = 100.0f;
                f32 Tilt = 36.0f;
            };
            const Case cases[] = {
                { &kLight, 30 },
                { &kLight, 18 },
                { &kSnowfall, 60 },
                { &kSnowfall, 30 },
                { &kSnowfall, 18 },
                { &kStorm, 60 },
                { &kSnowfall, 240 },
                { &kStorm, 240 },
                { &kStorm, 30 },
                { &kStorm, 18 },
                { &kSleet, 30 },
                { &kSleet, 18 },
                { &kRain, 30 },
                { &kRain, 18 },
                { &kSnowfall, 30, When::AfterAnAdvance },
                { &kStorm, 18, When::AfterAnAdvance },
                { &kSnowfall, 30, When::Paused },
                { &kStorm, 18, When::Paused },
                { &kSnowfall, 30, When::Watched, 1000.0f, 62.0f },
                { &kStorm, 18, When::Watched, 30.0f, 27.0f },
            };
            const auto blow = [&](const Sky& wanted)
            {
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = wanted.TemperatureC;
                    sky->WindMetresPerSecond = wanted.Wind;
                    sky->GustMetresPerSecond = wanted.Gust;
                    sky->PrecipitationMm = wanted.Millimetres;
                    sky->CloudFraction = 0.8f;
                }
                weather->Today.PrecipitationStartHour = 0;
                weather->Today.PrecipitationHours = 24;
            };

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& lens = camera.GetComponent<CameraComponent>().Camera;
            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            f32 now = Time::GetTime();
            const auto frame = [&](const f32 step)
            {
                now += step;
                Time::SetMockTime(now);
                device.Frame([&]()
                             {
                    WinterLook::Present(*scene, step);
                    scene->OnUpdateRuntime(Timestep{ step }); });
            };
            const auto choose = [&](u32 speed)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            };
            const auto view = [&]()
            {
                const auto& at = camera.GetComponent<TransformComponent>();
                return PrecipitationView::FromMatrices(at.Translation, glm::inverse(at.GetTransform()), lens.GetProjection());
            };
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/snowfall" / *mode;
            std::filesystem::create_directories(directory);
            const glm::vec3 focus = scene->AbsoluteToRebased(FirstDescent::OverlookTarget());
            const StrategyCameraSettings limits{ glm::vec2(-4990.0f), glm::vec2(4990.0f) };
            const auto& wind = scene->GetWindSettings().Direction;
            const f32 yaw = std::atan2(-wind.x, -wind.z);
            for (int i = 0; i < kWarmupFrames; ++i)
                frame(kStep);

            const auto authored = scene->GetPrecipitationSettings();
            ASSERT_GT(authored.SnowFallSpeed, 0.0f);
            ASSERT_TRUE(authored.MotionStreaks);
            u32 snowRisingBefore = 0;
            // As it was, slower only, and as the scene has it: slower and as streaks.
            enum class Look
            {
                Before,
                Slow,
                Now
            };
            for (const Look look : { Look::Before, Look::Slow, Look::Now })
            {
                const bool mended = look == Look::Now;
                const char* label = look == Look::Before ? "Before" : look == Look::Slow ? "Slow"
                                                                                         : "Now";
                for (const auto& shot : std::span(cases).subspan(half == "2" ? 10 : 0, half.empty() ? std::size(cases) : 10))
                {
                    // Slower only is for comparison: what the owner sees, a snowfall and a storm.
                    if (look == Look::Slow && (shot.At != When::Watched || shot.PicturesASecond > 30 || (shot.Weather != &kSnowfall && shot.Weather != &kStorm) || shot.Distance > 500.0f))
                        continue;
                    const bool filmed = !film.empty() && film == label && shot.PicturesASecond == 30 && shot.At == When::Watched && shot.Distance < 500.0f &&
                                        (shot.Weather == &kSnowfall || shot.Weather == &kStorm || shot.Weather == &kRain);
                    if (!film.empty() && !filmed)
                        continue;
                    if (filmed)
                        Renderer3D::GetSnowSettings().Surface.TreeSnow = 0.0f;
                    const f32 step = 1.0f / static_cast<f32>(shot.PicturesASecond);
                    ASSERT_NO_FATAL_FAILURE(blow(*shot.Weather));
                    ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
                    StrategyCameraRig rig;
                    rig.LookFrom(limits, focus, yaw, glm::radians(shot.Tilt), shot.Distance);
                    auto& at = camera.GetComponent<TransformComponent>();
                    at.Translation = rig.GetPose().Position;
                    at.SetRotationEuler(rig.GetPose().Rotation);
                    scene->GetPrecipitationSettings().SnowFallSpeed = look == Look::Before ? 0.0f : authored.SnowFallSpeed;
                    scene->GetPrecipitationSettings().MotionStreaks = mended;
                    for (u32 i = 0; i < 18 * 10; ++i) // as long as a flake lives
                        frame(0.1f);
                    if (shot.At == When::AfterAnAdvance)
                    {
                        const u64 tomorrow = (Clock::Now(*scene) / kSecondsPerDay + 1) * kSecondsPerDay + 11 * 3600;
                        const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ tomorrow, 0, 0 });
                        ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
                        for (u32 i = 0; i < 600 && Clock::Now(*scene) < tomorrow; ++i)
                            frame(step);
                        ASSERT_GE(Clock::Now(*scene), tomorrow);
                        ASSERT_NO_FATAL_FAILURE(blow(*shot.Weather));
                        ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed)); // an advance ends in a pause
                    }
                    if (shot.At == When::Paused)
                        ASSERT_NO_FATAL_FAILURE(choose(0));
                    for (u32 i = 0; i < 3; ++i)
                        frame(step);

                    const auto& falling = scene->GetPrecipitationSettings();
                    ASSERT_TRUE(falling.Enabled) << shot.Weather->Name << ": nothing falls";
                    const char* when = shot.At == When::Paused ? "_Paused" : shot.At == When::AfterAnAdvance ? "_AfterAnAdvance"
                                                                                                             : "";
                    const std::string name = std::format("Eye_{}_{}{}_{:.0f}m_{}", shot.Weather->Name, shot.PicturesASecond, when, shot.Distance, label);
                    const f32 streak = falling.MotionStreaks ? step : 0.0f;
                    Followed followed;
                    sizet shapes = 0;
                    auto before = ShapesOf(SnowfallReading::Take(view(), kAspect), streak);
                    std::vector<Shape> pictured;
                    std::vector<u8> picture;
                    std::vector<u8> next;
                    f32 upright = 0.0f;
                    f32 mirrored = 0.0f;
                    i32 sank = 0;               // rows the flakes went down in the picture within one frame
                    std::array<u32, 9> where{}; // the picture in three by three parts, from the top left
                    std::ofstream places(directory / (name + ".csv"));
                    places << "picture,tail_x,tail_y,head_x,head_y,across,slot\n";
                    for (u32 i = 0; i < (filmed ? 150u : 60u); ++i)
                    {
                        frame(step);
                        if (i < 60 && i % 6 < 2) // two pictures in a row, ten times in the 60
                        {
                            auto seen = ShapesOf(SnowfallReading::Take(view(), kAspect), streak);
                            for (const auto& shape : seen)
                                places << i << ',' << shape.Tail.x << ',' << shape.Tail.y << ',' << shape.Head.x << ',' << shape.Head.y << ',' << shape.Across << ',' << shape.Slot << '\n';
                            if (i % 6 == 1)
                            {
                                followed.Count(before, seen);
                                shapes += seen.size();
                                for (const auto& shape : seen)
                                {
                                    const glm::vec2 at = glm::clamp((shape.Head * glm::vec2(1.0f, -1.0f) + 0.5f * glm::vec2(kCaptureWidth, kCaptureHeight)) * 3.0f / glm::vec2(kCaptureWidth, kCaptureHeight), 0.0f, 2.99f);
                                    ++where[static_cast<sizet>(at.y) * 3 + static_cast<sizet>(at.x)];
                                }
                            }
                            if (i == 30)
                            {
                                pictured = seen;
                                picture = ReadUIComposite();
                            }
                            before = std::move(seen);
                        }
                        if (i == 31)
                            next = ReadUIComposite();
                        if (i == 50)
                        {
                            const auto later = ReadUIComposite();
                            upright = BrighterAt(pictured, picture, later, 1.0f);
                            mirrored = BrighterAt(pictured, picture, later, -1.0f);
                            f32 best = 0.0f;
                            const f32 drawn = upright >= mirrored ? 1.0f : -1.0f;
                            for (i32 rows = -40; rows <= 40; ++rows)
                            {
                                const f32 there = BrighterAt(pictured, next, later, drawn, rows);
                                if (there > best)
                                {
                                    best = there;
                                    sank = rows;
                                }
                            }
                        }
                        if (filmed)
                            ASSERT_NO_FATAL_FAILURE(SaveMiddle(directory / std::format("{}_{:03}.jpg", name, i), ReadUIComposite()));
                    }
                    (void)CaptureUIComposite(directory / (name + ".png"));
                    const auto air = PrecipitationSystem::GetStatistics();
                    const auto percent = [](u32 of, u32 seen)
                    { return 100.0 * of / std::max(seen, 1u); };
                    std::cout << std::format("[Snowfall] {} {} type {} strength {:.2f}: {} shapes in the picture; {:.2f} % of {} seem to rise, {} of them carried up, {} gone ({:.2f} % by their middles); {} near, {} far, {:.2f} ms; where: {} {} {} / {} {} {} / {} {} {}; in the picture: {:.1f} brighter at the flakes, {:.1f} mirrored, {} rows down in a frame\n", *mode, name,
                                             static_cast<u32>(falling.Type), falling.Intensity, shapes / 10, percent(followed.Rising, followed.Seen), followed.Seen, followed.Itself, followed.Gone, percent(followed.RisingByMiddle, followed.SeenByMiddle), air.NearFieldAlive, air.FarFieldAlive, air.GPUTimeMs, where[0], where[1], where[2], where[3], where[4], where[5], where[6], where[7], where[8], upright, mirrored, sank);
                    EXPECT_GT(followed.Seen, 50u) << name;
                    // In a pause the flakes hang still: there is no picture without them to compare with.
                    if (falling.Type == PrecipitationType::Snow && shot.At != When::Paused)
                    {
                        EXPECT_GT(upright, 4.0f) << name << ": the flakes are not where they should be in the picture";
                        EXPECT_GT(upright, 2.0f * std::abs(mirrored)) << name << ": the flakes are drawn upside down";
                        // What moves farther in a frame than its neighbour is away has no one way to find.
                        if (mended && shot.PicturesASecond >= 30)
                            EXPECT_GE(sank, 0) << name << ": the flakes climb in the picture";
                    }
                    // At 240 a second a flake moves far less than its neighbour is away, so what rises there is the count's
                    // own error: 0 or 1 of some 5,000, as its neighbour stands in for a flake that left the picture.
                    // The limit is that error and as much again. Of the few drops of rain such a one is 1 of 350.
                    // At the old 6 m/s it is up to 6.
                    const u32 error = !mended ? 12u : falling.Type == PrecipitationType::Rain ? 3u
                                                                                              : 2u;
                    if (mended || shot.PicturesASecond == 240)
                        EXPECT_LE(followed.Rising, error) << name;
                    else if (look == Look::Before && falling.Type == PrecipitationType::Snow && shot.At != When::Paused)
                        snowRisingBefore += followed.Rising;
                    if (look == Look::Before && shot.Weather == &kStorm && shot.PicturesASecond < 240 && shot.At != When::Paused)
                        EXPECT_GT(followed.Rising, 15u) << "control: " << name;
                }
            }
            if (film.empty())
                EXPECT_GT(snowRisingBefore, 500u) << "control: at 6 m/s and without streaks the snow seems to rise";
        }

        // The brightness of every second pixel of the picture's middle, row by row from the top.
        struct Middle
        {
            static constexpr u32 kColumns = 500;
            static constexpr u32 kRows = 300;
            std::vector<f32> Light = std::vector<f32>(static_cast<sizet>(kColumns) * kRows, 0.0f);

            [[nodiscard]] static Middle Of(const std::vector<u8>& pixels)
            {
                Middle middle;
                if (pixels.size() != static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4)
                {
                    ADD_FAILURE() << "no picture";
                    return middle;
                }
                for (u32 row = 0; row < kRows; ++row)
                {
                    for (u32 column = 0; column < kColumns; ++column)
                    {
                        const u32 x = kCaptureWidth / 2 - kColumns + 2 * column;
                        const u32 y = kCaptureHeight / 2 - kRows + 2 * row;
                        const auto* at = &pixels[(static_cast<sizet>(y) * kCaptureWidth + x) * 4];
                        middle.Light[static_cast<sizet>(row) * kColumns + column] = 0.25f * at[0] + 0.6f * at[1] + 0.15f * at[2];
                    }
                }
                return middle;
            }

            [[nodiscard]] Middle Without(const Middle& other) const
            {
                Middle rest = *this;
                for (sizet i = 0; i < Light.size(); ++i)
                    rest.Light[i] -= other.Light[i];
                return rest;
            }

            // How well this picture is `earlier` moved down by `down` rows and `right` columns: a correlation, 1 at most.
            [[nodiscard]] f64 Matches(const Middle& earlier, i32 down, i32 right) const
            {
                constexpr i32 kEdge = 20;
                f64 sumA = 0.0, sumB = 0.0, sumAA = 0.0, sumBB = 0.0, sumAB = 0.0, count = 0.0;
                for (i32 row = kEdge; row < static_cast<i32>(kRows) - kEdge; ++row)
                {
                    for (i32 column = kEdge; column < static_cast<i32>(kColumns) - kEdge; ++column)
                    {
                        const f64 a = Light[static_cast<sizet>(row) * kColumns + static_cast<sizet>(column)];
                        const f64 b = earlier.Light[static_cast<sizet>(row - down) * kColumns + static_cast<sizet>(column - right)];
                        sumA += a;
                        sumB += b;
                        sumAA += a * a;
                        sumBB += b * b;
                        sumAB += a * b;
                        count += 1.0;
                    }
                }
                const f64 spread = (sumAA - sumA * sumA / count) * (sumBB - sumB * sumB / count);
                return spread > 0.0 ? (sumAB - sumA * sumB / count) / std::sqrt(spread) : 0.0;
            }
        };

        // The mean difference of two pictures, in levels of 255.
        f64 Apart(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            if (a.empty() || a.size() != b.size())
            {
                ADD_FAILURE() << "no two pictures to compare";
                return 0.0;
            }
            u64 sum = 0;
            for (sizet i = 0; i < a.size(); ++i)
                sum += static_cast<u64>(std::abs(static_cast<i32>(a[i]) - static_cast<i32>(b[i])));
            return static_cast<f64>(sum) / (0.75 * static_cast<f64>(a.size())); // alpha never differs
        }

        // A few flakes, a steady snowfall and a storm from the same cameras: near the ground, from 300 m and from where
        // the game starts (#2308). Anybody can put the films in the right order; this test does it by how much falls: how far
        // each picture is from the one two frames later.
        TEST(KestrelSnowfallVisualEvidence, ThreeStrengthsOfSnowfallAreThreePictures)
        {
            const auto mode = Env::Get("OLO_KESTREL_STORMS");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_STORMS=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const u64 hour = std::strtoull(Env::Get("OLO_KESTREL_STORMS_HOUR").value_or("11").c_str(), nullptr, 10);
            ASSERT_TRUE(hour > 0 && hour < 24) << hour;
            const std::string wantedStills = Env::Get("OLO_KESTREL_STORMS_STILLS").value_or("");
            const bool stills = wantedStills == "1" || wantedStills == "2";
            const u32 width = stills ? 2560 : kCaptureWidth;
            const u32 height = stills ? 1440 : kCaptureHeight;
            const bool costOnly = Env::Get("OLO_KESTREL_STORMS_COST").value_or("") == "1";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL storms", width, height));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            // What a storm must leave readable: a chairlift with guests and its piste, on the slope where the game starts.
            const glm::vec2 bottom = FirstDescent::Metres(FirstDescent::kBase);
            const glm::vec2 top = FirstDescent::Metres(FirstDescent::kTowTop);
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(OpenLift(*scene, Shaped(*scene, C::Kind::Lift, "kestrel.lift.double_chair", { bottom, top }, 3.5f), record));
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ C::Find(*scene)->Records.Last().Id }));
            if (const u64 then = Clock::Now(*scene) / kDay * kDay + hour * 3600; then > Clock::Now(*scene))
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, then, 0));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace
            constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };
            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *built, 40, kSkills, 120));

            struct Strength
            {
                const char* Name;
                f32 Millimetres;
                f32 Wind;
                f32 Gust;
                f32 Clouds = 0.9f;
            };
            constexpr Strength kClear{ "0_Clear", 0.0f, 3.0f, 6.0f, 0.05f };
            // The same skies as in NoFlakeSeemsToClimbAtAnyFrameRate.
            constexpr Strength kStrengths[] = { { "1_Light", 3.0f, 3.0f, 6.0f }, { "2_Snowfall", 11.0f, 5.0f, 12.0f }, { "3_Storm", 30.0f, 20.0f, 32.0f } };
            const auto blow = [&](const Strength& wanted)
            {
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = -6.0f;
                    sky->WindMetresPerSecond = wanted.Wind;
                    sky->GustMetresPerSecond = wanted.Gust;
                    sky->PrecipitationMm = wanted.Millimetres;
                    sky->CloudFraction = wanted.Clouds;
                }
                weather->Today.PrecipitationStartHour = 0;
                weather->Today.PrecipitationHours = 24;
            };

            StartPicture(*scene);
            scene->OnViewportResize(width, height);
            Renderer3D::OnWindowResize(width, height);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            const glm::vec3 startPosition = camera.GetComponent<TransformComponent>().Translation;
            const glm::vec3 startRotation = camera.GetComponent<TransformComponent>().GetRotationEuler();
            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            f32 now = Time::GetTime();
            const auto frames = [&](u32 count, f32 step)
            {
                for (u32 i = 0; i < count; ++i)
                {
                    now += step;
                    Time::SetMockTime(now);
                    device.Frame([&]()
                                 {
                        Show(*scene, step);
                        scene->OnUpdateRuntime(Timestep{ step }); });
                }
            };
            const auto choose = [&](u32 speed)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            };
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/storms" / *mode;
            std::filesystem::create_directories(directory);

            struct Place
            {
                const char* Name;
                f32 Distance; // from what it looks at; 0: where the game starts
                f32 Tilt;
                f32 Up; // how far up the lift it looks: 0 its bottom station, 1 its top
            };
            constexpr Place kPlaces[] = { { "Near", 45.0f, 20.0f, 0.1f }, { "300m", 300.0f, 35.0f, 0.5f }, { "Start", 0.0f, 0.0f, 0.0f } };
            const StrategyCameraSettings limits{ glm::vec2(-4990.0f), glm::vec2(4990.0f) };
            // All three look the way the game starts looking.
            const auto stand = [&](const Place& place, f32 turned)
            {
                auto& at = camera.GetComponent<TransformComponent>();
                if (place.Distance <= 0.0f)
                {
                    at.Translation = startPosition;
                    at.SetRotationEuler(startRotation + glm::vec3(0.0f, turned, 0.0f));
                    return;
                }
                StrategyCameraRig rig;
                const auto& layout = GuestCrowd::LiftFrame(*scene)->Lines.at(record).Layout;
                const auto& support = layout.Supports[static_cast<i32>(std::lround(place.Up * static_cast<f32>(layout.Supports.Num() - 1)))];
                const auto on = layout.PointAt(support.Distance);
                rig.LookFrom(limits, scene->AbsoluteToRebased(glm::vec3(static_cast<f32>(on.x), static_cast<f32>(support.Ground), static_cast<f32>(on.y))), FirstDescent::kOverlookYaw + turned, glm::radians(place.Tilt), place.Distance);
                at.Translation = rig.GetPose().Position;
                at.SetRotationEuler(rig.GetPose().Rotation);
            };
            constexpr f32 kLives = 18.0f;     // seconds: longer than a flake
            constexpr f32 kSettleStep = 0.1f; // the longest the renderer takes for one frame
            const auto settle = [&](f32 seconds)
            { frames(static_cast<u32>(seconds / kSettleStep), kSettleStep); };
            ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
            for (int i = 0; i < kWarmupFrames; ++i)
                frames(1, kStep);

            const auto authored = scene->GetPrecipitationSettings();
            auto& falling = scene->GetPrecipitationSettings();
            const auto asAuthored = [&](bool storm)
            {
                falling.BaseEmissionRate = authored.BaseEmissionRate;
                falling.StormFlakeSize = storm ? authored.StormFlakeSize : 1.0f;
                falling.StormVeil = storm ? authored.StormVeil : 0.0f;
                falling.StormHaze = storm ? authored.StormHaze : 0.0f;
            };

            if (stills)
            {
                for (const auto& place : kPlaces)
                {
                    if (wantedStills == "2" && place.Distance <= 0.0f)
                        continue;
                    stand(place, 0.0f);
                    for (const auto& strength : { kClear, kStrengths[0], kStrengths[1], kStrengths[2] })
                    {
                        if (wantedStills == "2" && strength.Millimetres < 5.0f)
                            continue;
                        ASSERT_NO_FATAL_FAILURE(blow(strength));
                        settle(kLives);
                        frames(4, kStep);
                        ASSERT_FALSE(CaptureUIComposite(directory / std::format("Still_{}_{:02}h_{}.png", place.Name, hour, strength.Name), width, height).empty());
                    }
                }
                return;
            }

            if (costOnly)
            {
                // A clear day, a storm without and with what #2308 added, and back; a run counts only on a quiet computer.
                struct Arm
                {
                    const char* Name;
                    bool Snows;
                    bool Storm;
                };
                constexpr Arm kClearDay{ "clear day", false, true };
                constexpr Arm kWithout{ "storm without", true, false };
                constexpr Arm kWith{ "storm with", true, true };
                for (const auto& place : kPlaces)
                {
                    stand(place, 0.0f);
                    for (const auto& arm : { kClearDay, kWithout, kWith, kWith, kWithout, kClearDay })
                    {
                        ASSERT_NO_FATAL_FAILURE(blow(arm.Snows ? kStrengths[2] : kClear));
                        asAuthored(arm.Storm);
                        settle(kLives);
                        auto& pool = GPUPassTimerPool::GetInstance();
                        std::vector<f64> whole, fog, particles;
                        u64 last = 0;
                        for (u32 i = 0; i < 400; ++i)
                        {
                            frames(1, 1.0f / 60.0f);
                            const auto timings = pool.GetLastFrameTimings();
                            if (timings.FrameNumber == last || !timings.Frame.IsValid())
                                continue;
                            last = timings.FrameNumber;
                            whole.push_back(timings.Frame.GpuMs);
                            for (const auto& pass : timings.Passes)
                            {
                                if (pass.IsSubPass || !pass.Sample.IsValid())
                                    continue;
                                if (pass.Name == "FogPass")
                                    fog.push_back(pass.Sample.GpuMs);
                                else if (pass.Name == "ParticlePass")
                                    particles.push_back(pass.Sample.GpuMs);
                            }
                        }
                        const auto at = [](std::vector<f64>& values, f64 share)
                        {
                            if (values.empty())
                                return -1.0;
                            std::ranges::sort(values);
                            return values[static_cast<sizet>(share * static_cast<f64>(values.size() - 1))];
                        };
                        EXPECT_GT(whole.size(), 200u);
                        EXPECT_FALSE(fog.empty()) << "the fog pass has another name";
                        EXPECT_TRUE(!arm.Snows || !particles.empty()) << "the particle pass has another name";
                        std::cout << std::format("[StormCost] {} {} {}: frame {:.3f} / {:.3f} / {:.3f} ms (median, 95 %, 99 %), fog {:.3f}, particles {:.3f}, precipitation's simulation {:.3f}, {} frames\n", *mode, place.Name,
                                                 arm.Name, at(whole, 0.5), at(whole, 0.95), at(whole, 0.99), at(fog, 0.5), at(particles, 0.5), PrecipitationSystem::GetStatistics().GPUTimeMs, whole.size());
                    }
                }
                return;
            }

            for (const auto& place : kPlaces)
            {
                stand(place, 0.0f);
                f64 last = 0.0;
                for (const bool storm : { false, true })
                {
                    for (const auto& strength : kStrengths)
                    {
                        if (!storm && &strength != &kStrengths[2])
                            continue; // before: the storm alone
                        ASSERT_NO_FATAL_FAILURE(blow(strength));
                        asAuthored(storm);
                        settle(kLives);
                        ASSERT_TRUE(falling.Enabled && falling.Type == PrecipitationType::Snow) << strength.Name;
                        const std::string name = std::format("{}_{:02}h_{}{}", place.Name, hour, strength.Name, storm ? "" : "_Before");
                        // A film strip: a picture every four seconds, as long as it takes a bank to pass.
                        f64 apart = 0.0;
                        constexpr u32 kPictures = 8;
                        for (u32 i = 0; i < kPictures; ++i)
                        {
                            settle(4.0f - 4.0f * kStep);
                            frames(4, kStep); // drawn with the streaks of 30 pictures a second
                            const auto pixels = ReadUIComposite();
                            frames(2, kStep); // what falls has moved on, and nothing else much
                            apart += Apart(pixels, ReadUIComposite()) / kPictures;
                            ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{}.jpg", name, i), pixels));
                            if (i == 0)
                                (void)CaptureUIComposite(directory / (name + ".png"));
                        }
                        const auto air = PrecipitationSystem::GetStatistics();
                        std::cout << std::format("[Storms] {} {} strength {:.2f}: {:.2f} levels from the picture two frames later; {} near, {} far in the air\n", *mode, name, falling.Intensity, apart, air.NearFieldAlive, air.FarFieldAlive);
                        if (!storm)
                            continue;
                        EXPECT_GT(apart, 1.25 * last) << name << ": no stronger than the one before";
                        last = apart;
                    }
                }

                // In the storm: everything stands in a pause, and then the camera turns.
                ASSERT_NO_FATAL_FAILURE(choose(0));
                frames(15, kStep); // what the picture averages over time comes to rest
                const auto paused = ReadUIComposite();
                frames(30, kStep);
                const auto later = ReadUIComposite();
                const f64 stirred = Apart(paused, later);
                std::cout << std::format("[Storms] {} {} paused: {:.4f} levels in a second\n", *mode, place.Name, stirred);
                EXPECT_LT(stirred, 0.05) << place.Name << ": something moves in a pause";
                for (u32 i = 0; i < 8; ++i)
                {
                    for (u32 j = 0; j < 4; ++j)
                    {
                        stand(place, glm::radians(1.5f * static_cast<f32>(4 * i + j + 1)));
                        frames(1, kStep);
                    }
                    ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:02}h_Turning_{}.jpg", place.Name, hour, i), ReadUIComposite()));
                }
                stand(place, 0.0f);
                ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
            }

            // Which way the sheets of snow in the middle distance go, seen in the pictures themselves: what changed from one
            // picture to the next, compared with what changed from there to a third. What stands is in neither. No
            // particles and no banks of haze.
            stand(kPlaces[1], 0.0f);
            asAuthored(true);
            falling.BaseEmissionRate = 0;
            falling.StormHaze = 0.0f;
            settle(kLives);
            std::array<std::vector<u8>, 3> pictures;
            for (u32 i = 0; i < pictures.size(); ++i)
            {
                frames(6, kStep);
                pictures[i] = ReadUIComposite();
                ASSERT_NO_FATAL_FAILURE(SaveMiddle(directory / std::format("Sheets_{:02}h_{}.jpg", hour, i), pictures[i]));
            }
            const auto before = Middle::Of(pictures[1]).Without(Middle::Of(pictures[0]));
            const auto after = Middle::Of(pictures[2]).Without(Middle::Of(pictures[1]));
            i32 moved = 0;
            i32 aside = 0;
            f64 best = -1.0;
            for (i32 down = -12; down <= 12; ++down)
            {
                for (i32 right = -12; right <= 12; ++right)
                {
                    if (const f64 match = after.Matches(before, down, right); match > best)
                    {
                        best = match;
                        moved = down;
                        aside = right;
                    }
                }
            }
            std::cout << std::format("[Storms] {} the sheets moved {} pixels down the picture and {} to the right in a fifth of a second (match {:.3f}, unmoved {:.3f})\n", *mode, 2 * moved, 2 * aside, best, after.Matches(before, 0, 0));
            EXPECT_GT(moved, 0) << "the falling snow in the middle distance climbs or stands";
            EXPECT_GT(best, 0.2) << "the two pictures do not show the same snow";
            asAuthored(true);
        }
    } // namespace
} // namespace Kestrel::Tests
