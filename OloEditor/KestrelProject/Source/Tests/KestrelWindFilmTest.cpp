// OLO_TEST_LAYER: L6

// A windy, snowy day in KestrelStart.olo's valley (#2094): the forest, the falling snow, a double chair's
// chairs and its cable in one wind. For the owner's judgement, so the test says what it filmed and never
// that it looks right.
//
//     set OLO_WIND_FILM=vulkan                (or gl)
//     set OLO_WIND_FILM_SHOT=lift             (or valley)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelWindFilm.*
//
// Windowless, one shot a process. The film runs on a clock of its own, thirty frames a second whatever the
// machine takes for one. Frames go to the git-ignored OloEditor/assets/tests/visual/windfilm/<backend>/:
//
//     ffmpeg -framerate 30 -i lift_%04d.jpg -pix_fmt yuv420p lift.mp4

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <array>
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
        constexpr u32 kFrames = 480; // more than one gust from trough to trough
        constexpr f32 kWind = 5.0f;  // m/s, sustained, and a gust more than twice that
        constexpr f32 kGust = 12.0f;
        constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };

        TEST(KestrelWindFilm, OneWindOverForestSnowAndLift)
        {
            const auto mode = Env::Get("OLO_WIND_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_WIND_FILM=vulkan or gl to film a windy day";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string shot = Env::Get("OLO_WIND_FILM_SHOT").value_or("lift");
            ASSERT_TRUE(shot == "lift" || shot == "valley") << shot;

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
                sky->WindMetresPerSecond = kWind;
                sky->GustMetresPerSecond = kGust;
                sky->PrecipitationMm = 20.0f;
                sky->CloudFraction = 0.7f;
            }
            weather->Today.PrecipitationStartHour = 0;
            weather->Today.PrecipitationHours = 24;

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            if (shot == "lift") // the valley is filmed from where the game starts
            {
                // Beside the line and a little above the chairs, down it and into the forest.
                const auto& layout = GuestCrowd::LiftFrame(*scene)->Lines.at(record).Layout;
                const auto& middle = layout.Supports[layout.Supports.Num() / 2];
                const auto at = layout.PointAt(middle.Distance);
                const glm::vec3 cable(static_cast<f32>(at.x), static_cast<f32>(middle.Ground + middle.Height), static_cast<f32>(at.y));
                const auto along = glm::vec2(layout.Direction());
                Aim(*scene, camera, cable + glm::vec3(28.0f * along.y - 22.0f * along.x, 3.0f, -28.0f * along.x - 22.0f * along.y), cable + glm::vec3(0.0f, -3.0f, 0.0f));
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
            for (u32 i = 0; i < kFrames; ++i)
            {
                ASSERT_NO_FATAL_FAILURE(frame());
                const auto pixels = ReadUIComposite();
                ASSERT_FALSE(pixels.empty());
                ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:04}.jpg", shot, i), pixels));
            }
            const auto& wind = scene->GetWindSettings();
            std::cout << "[WindFilm] " << (directory / shot).string() << " frames=" << kFrames << " wind=" << wind.Speed
                      << " gust_strength=" << wind.GustStrength << " gust_hz=" << wind.GustFrequency << '\n';
            EXPECT_TRUE(wind.Enabled);
            EXPECT_NEAR(wind.Speed, kWind, 0.5f) << "the picture is not of the day that was set";
        }
    } // namespace
} // namespace Kestrel::Tests
