// OLO_TEST_LAYER: L6

// Which way the snow goes over the picture in KestrelStart.olo's valley (#2308, #2281): still, panned, zoomed,
// tilted and turned with the player's own camera rig, at the watch speed, 10 and 3600 seconds a second and in a
// pause, near the ground and from the map view. Every flake in the picture is followed from frame to frame.
// Windowless 1920x1080 in a process of its own with OLO_KESTREL_SNOWFALL=gl or vulkan. No window is shown.
//   OLO_KESTREL_SNOWFALL_SAVE=<file>   the player's resort in place of the empty valley
//   OLO_KESTREL_SNOWFALL_FILM=1        the frames of each case as JPEGs
//   OLO_KESTREL_SNOWFALL_HALF=1 or 2   only that half of the cases of NoFlakeSeemsToClimbAtAnyFrameRate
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

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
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

        // What falls, as the eye has it: a spot or a streak, in pixels from the picture's middle, y up.
        struct Shape
        {
            glm::vec2 Tail{};
            glm::vec2 Head{};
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
                if (!head || flake.InitialVelocitySize.w * kHalf / (head->z * reading.View.TanHalfFov) < kSmallest)
                    continue;
                // Drawn in its own plane (ParticleBillboardGPUVertex.glsl).
                const glm::vec3 way = glm::vec3(flake.VelocityMaxLifetime) * streakSeconds;
                const glm::vec2 course = glm::vec2(glm::dot(way, reading.View.Right), glm::dot(way, reading.View.Up)) * (kHalf / (head->z * reading.View.TanHalfFov));
                const glm::vec2 at = glm::vec2(*head) * kHalf;
                shapes.push_back({ at - course, at, slot });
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

        // Every flake fell, and still a tenth of them seemed to rise: at the owner's 16 to 30 pictures a second
        // one jumped farther than its neighbours are away, and the eye took another for it. The test above
        // follows each flake by its place in the buffer, which no eye can (owner, 1 January 2027).
        TEST(KestrelSnowfallVisualEvidence, NoFlakeSeemsToClimbAtAnyFrameRate)
        {
            const auto mode = Env::Get("OLO_KESTREL_SNOWFALL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_SNOWFALL=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool film = Env::Get("OLO_KESTREL_SNOWFALL_FILM").value_or("") == "1";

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
                { &kLight, 30 }, { &kLight, 18 }, { &kSnowfall, 60 }, { &kSnowfall, 30 }, { &kSnowfall, 18 }, { &kStorm, 60 }, { &kSnowfall, 240 }, { &kStorm, 240 }, { &kStorm, 30 }, { &kStorm, 18 },
                { &kSleet, 30 }, { &kSleet, 18 }, { &kRain, 30 }, { &kRain, 18 }, { &kSnowfall, 30, When::AfterAnAdvance }, { &kStorm, 18, When::AfterAnAdvance },
                { &kSnowfall, 30, When::Paused }, { &kStorm, 18, When::Paused }, { &kSnowfall, 30, When::Watched, 1000.0f, 62.0f }, { &kStorm, 18, When::Watched, 30.0f, 27.0f },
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
            for (const bool mended : { false, true })
            {
                for (const auto& shot : std::span(cases).subspan(half == "2" ? 10 : 0, half.empty() ? std::size(cases) : 10))
                {
                    const f32 step = 1.0f / static_cast<f32>(shot.PicturesASecond);
                    ASSERT_NO_FATAL_FAILURE(blow(*shot.Weather));
                    ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
                    StrategyCameraRig rig;
                    rig.LookFrom(limits, focus, yaw, glm::radians(shot.Tilt), shot.Distance);
                    auto& at = camera.GetComponent<TransformComponent>();
                    at.Translation = rig.GetPose().Position;
                    at.SetRotationEuler(rig.GetPose().Rotation);
                    scene->GetPrecipitationSettings().SnowFallSpeed = mended ? authored.SnowFallSpeed : 0.0f;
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
                    const char* when = shot.At == When::Paused ? "_Paused" : shot.At == When::AfterAnAdvance ? "_AfterAnAdvance" : "";
                    const std::string name = std::format("Eye_{}_{}{}_{:.0f}m_{}", shot.Weather->Name, shot.PicturesASecond, when, shot.Distance, mended ? "Now" : "Before");
                    const f32 streak = falling.MotionStreaks ? step : 0.0f;
                    Followed followed;
                    sizet shapes = 0;
                    auto before = ShapesOf(SnowfallReading::Take(view(), kAspect), streak);
                    for (u32 i = 0; i < 60; ++i)
                    {
                        frame(step);
                        if (i % 6 < 2) // two pictures in a row, ten times in the 60
                        {
                            auto seen = ShapesOf(SnowfallReading::Take(view(), kAspect), streak);
                            if (i % 6 == 1)
                            {
                                followed.Count(before, seen);
                                shapes += seen.size();
                            }
                            before = std::move(seen);
                        }
                        if (film && shot.PicturesASecond == 30 && shot.At == When::Watched && shot.Distance < 500.0f)
                            ASSERT_NO_FATAL_FAILURE(SaveMiddle(directory / std::format("{}_{:03}.jpg", name, i), ReadUIComposite()));
                    }
                    (void)CaptureUIComposite(directory / (name + ".png"));
                    const auto air = PrecipitationSystem::GetStatistics();
                    const auto percent = [](u32 of, u32 seen)
                    { return 100.0 * of / std::max(seen, 1u); };
                    std::cout << std::format("[Snowfall] {} {} type {} strength {:.2f}: {} shapes in the picture; {:.2f} % of {} seem to rise, {} of them carried up, {} gone ({:.2f} % by their middles); {} near, {} far, {:.2f} ms\n", *mode, name,
                                             static_cast<u32>(falling.Type), falling.Intensity, shapes / 10, percent(followed.Rising, followed.Seen), followed.Seen, followed.Itself, followed.Gone, percent(followed.RisingByMiddle, followed.SeenByMiddle), air.NearFieldAlive, air.FarFieldAlive, air.GPUTimeMs);
                    EXPECT_GT(followed.Seen, 50u) << name;
                    // At 240 a second a flake moves far less than its neighbour is away, so what rises there is the
                    // count's own error. It is none in some 6,000 flakes of a storm, and none is the limit.
                    if (mended || shot.PicturesASecond == 240)
                        EXPECT_LE(followed.Rising, mended ? 0u : 5u) << name;
                    else if (falling.Type == PrecipitationType::Snow && shot.At != When::Paused)
                        snowRisingBefore += followed.Rising;
                    if (!mended && shot.Weather == &kStorm && shot.PicturesASecond < 240 && shot.At != When::Paused)
                        EXPECT_GT(followed.Rising, 15u) << "control: " << name;
                }
            }
            EXPECT_GT(snowRisingBefore, 500u) << "control: at 6 m/s and without streaks the snow seems to rise";
        }
    } // namespace
} // namespace Kestrel::Tests
