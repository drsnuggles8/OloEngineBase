// OLO_TEST_LAYER: L6

// A windy, snowy day in KestrelStart.olo's valley (#2094): the forest, the falling snow, a double chair's
// chairs and its cable in one wind. For the owner's judgement, so the test says what it filmed and never
// that it looks right.
//
//     set OLO_WIND_FILM=vulkan                (or gl)
//     set OLO_WIND_FILM_SHOT=lift             (or valley)
//     set OLO_WIND_FILM_WIND=strong           (or light)
//     set OLO_WIND_FILM_POSE=x,y,z,x,y,z      (optional: another camera and what it looks at, absolute metres)
//     set OLO_WIND_FILM_FRAMES=300            (optional: 1 for a still)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelWindFilm.*
//
// Windowless, one shot a process. The film runs on a clock of its own, thirty frames a second whatever the
// machine takes for one. Frames go to the git-ignored OloEditor/assets/tests/visual/windfilm/<backend>/:
//
//     ffmpeg -framerate 30 -i lift_strong_%04d.jpg -pix_fmt yuv420p lift_strong.mp4

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr glm::vec2 kLiftBottom{ 3545.0f, -2805.0f }; // in front of the start camera
        constexpr glm::vec2 kLiftTop{ 3437.0f, -3084.0f };
        constexpr f32 kStep = 1.0f / 30.0f;
        constexpr u32 kFrames = 300;

        struct Blow
        {
            f32 Wind; // m/s, sustained
            f32 Gust;
        };
        constexpr Blow kLight{ 2.0f, 4.5f };
        constexpr Blow kStrong{ 8.0f, 18.0f };
        constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };

        // Film::SaveFrame halves the picture; flakes and twigs need all of it.
        void SaveWhole(const std::filesystem::path& file, const std::vector<u8>& pixels)
        {
            ASSERT_NE(stbi_write_jpg(file.string().c_str(), static_cast<int>(kCaptureWidth), static_cast<int>(kCaptureHeight), 4, pixels.data(), 90), 0) << file;
        }

        TEST(KestrelWindFilm, OneWindOverForestSnowAndLift)
        {
            const auto mode = Env::Get("OLO_WIND_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_WIND_FILM=vulkan or gl to film a windy day";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string shot = Env::Get("OLO_WIND_FILM_SHOT").value_or("lift");
            ASSERT_TRUE(shot == "lift" || shot == "valley") << shot;
            const std::string strength = Env::Get("OLO_WIND_FILM_WIND").value_or("strong");
            ASSERT_TRUE(strength == "light" || strength == "strong") << strength;
            const Blow& blow = strength == "light" ? kLight : kStrong;
            const u32 frames = std::max(1u, static_cast<u32>(std::strtoul(Env::Get("OLO_WIND_FILM_FRAMES").value_or(std::to_string(kFrames)).c_str(), nullptr, 10)));

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL wind film"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(OpenLift(*scene, Shaped(*scene, C::Kind::Lift, "kestrel.lift.double_chair", { kLiftBottom, kLiftTop }, 3.5f), record));
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *built, 40, kSkills, 120));

            auto* weather = Weather::Find(*scene);
            ASSERT_NE(weather, nullptr);
            for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
            {
                sky->WindMetresPerSecond = blow.Wind;
                sky->GustMetresPerSecond = blow.Gust;
                sky->PrecipitationMm = 40.0f; // of water a day: heavy
                sky->CloudFraction = 1.0f;
            }
            weather->Today.PrecipitationStartHour = 0;
            weather->Today.PrecipitationHours = 24;

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            if (const auto pose = Env::Get("OLO_WIND_FILM_POSE"); pose && !pose->empty())
            {
                glm::vec3 eye(0.0f), target(0.0f);
                ASSERT_EQ(std::sscanf(pose->c_str(), "%f,%f,%f,%f,%f,%f", &eye.x, &eye.y, &eye.z, &target.x, &target.y, &target.z), 6) << *pose;
                ASSERT_GT(glm::distance(eye, target), 0.1f) << *pose;
                Aim(*scene, camera, eye, target);
            }
            else if (shot == "lift") // the valley is filmed from where the game starts
            {
                // Beside the line and a little above the chairs, down it and into the forest.
                const auto& layout = GuestCrowd::LiftFrame(*scene)->Lines.at(record).Layout;
                const auto& middle = layout.Supports[layout.Supports.Num() / 2];
                const auto at = layout.PointAt(middle.Distance);
                const glm::vec3 cable(static_cast<f32>(at.x), static_cast<f32>(middle.Ground + middle.Height), static_cast<f32>(at.y));
                const auto along = glm::vec2(layout.Direction());
                Aim(*scene, camera, cable + glm::vec3(28.0f * along.y - 22.0f * along.x, 3.0f, -28.0f * along.x - 22.0f * along.y), cable + glm::vec3(0.0f, -3.0f, 0.0f));
            }

            const auto& placed = camera.GetComponent<TransformComponent>();
            const glm::vec3 eye = scene->RebasedToAbsolute(placed.Translation);
            const glm::vec3 ahead = placed.GetRotation() * glm::vec3(0.0f, 0.0f, -1.0f);
            std::cout << std::format("[WindFilm] camera {:.1f},{:.1f},{:.1f} looks along {:.2f},{:.2f},{:.2f}\n", eye.x, eye.y, eye.z, ahead.x, ahead.y, ahead.z);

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
                    Show(*scene, kStep);
                    scene->OnUpdateRuntime(Timestep{ kStep }); });
            };

            auto& clock = *Clock::Find(*scene);
            clock.Pacing.Speed = Clock::kWatchSpeed;
            ASSERT_TRUE(Clock::IsWatching(clock));
            for (int i = 0; i < kWarmupFrames; ++i)
                ASSERT_NO_FATAL_FAILURE(frame());

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/windfilm" / *mode;
            std::filesystem::create_directories(directory);
            for (u32 i = 0; i < frames; ++i)
            {
                ASSERT_NO_FATAL_FAILURE(frame());
                const auto pixels = ReadUIComposite();
                ASSERT_FALSE(pixels.empty());
                ASSERT_NO_FATAL_FAILURE(SaveWhole(directory / std::format("{}_{}_{:04}.jpg", shot, strength, i), pixels));
            }
            const auto& wind = scene->GetWindSettings();
            std::cout << "[WindFilm] " << (directory / (shot + "_" + strength)).string() << " frames=" << frames << " wind=" << wind.Speed
                      << " gust_strength=" << wind.GustStrength << " gust_hz=" << wind.GustFrequency << '\n';
            const auto& falling = Renderer3D::GetPrecipitationSettings();
            std::cout << "[WindFilm] precipitation enabled=" << falling.Enabled << " type=" << static_cast<int>(falling.Type) << " intensity=" << falling.Intensity
                      << " near_size=" << falling.NearFieldParticleSize << " wind_influence=" << falling.WindInfluence << '\n';
            const auto flakes = PrecipitationSystem::GetStatistics();
            std::cout << "[WindFilm] flakes near=" << flakes.NearFieldAlive << " far=" << flakes.FarFieldAlive << " emitted_per_second=" << flakes.EffectiveEmissionRate
                      << " gpu_ms=" << flakes.GPUTimeMs << '\n';
            EXPECT_TRUE(falling.Enabled) << "no snow falls in the picture";
            EXPECT_TRUE(wind.Enabled);
            // The valley floor's wind: up to a fifth more or less with its exposure.
            EXPECT_NEAR(wind.Speed, blow.Wind, 0.25f * blow.Wind) << "the picture is not of the day that was set";
        }
    } // namespace
} // namespace Kestrel::Tests
