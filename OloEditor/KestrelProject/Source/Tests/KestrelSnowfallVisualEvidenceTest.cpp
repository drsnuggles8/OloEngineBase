// OLO_TEST_LAYER: L6

// Which way the snow goes over the picture in KestrelStart.olo's valley (#2308, #2281): still, panned, zoomed,
// tilted and turned with the player's own camera rig, at the watch speed, 10 and 3600 seconds a second and in a
// pause, near the ground and from the map view. Every flake in the picture is followed from frame to frame.
// Windowless 1920x1080 in a process of its own with OLO_KESTREL_SNOWFALL=gl or vulkan. No window is shown.
//   OLO_KESTREL_SNOWFALL_SAVE=<file>   the player's resort in place of the empty valley
//   OLO_KESTREL_SNOWFALL_FILM=1        the frames of each case as JPEGs
// Output: OloEditor/assets/tests/visual/snowfall/<backend>/ (git-ignored): a picture per case and the ways of its
// flakes over eight frames as a CSV (x0,y0,x1,y1 in pixels, radius in pixels).

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "../../../../OloEngine/tests/Rendering/SnowfallDirection.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <string>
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
    } // namespace
} // namespace Kestrel::Tests
