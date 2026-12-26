// OLO_TEST_LAYER: L6

// A windy day with snowfall in KestrelStart.olo's valley (#2281), windowless 1920x1080 captures in a process
// of their own with OLO_KESTREL_PAUSE_VISUAL=gl or vulkan. No window is shown.
//   1. The player's pause: two pictures a second apart are the same, where a running game's are not. Clouds,
//      their shadows, fog, snowfall and trees stand still.
//   2. The snow's drift with the wind blowing away from the camera, as the scene limits it and without a
//      limit, on a windy day and in a storm: a picture of the flakes' ways over half a second, for the owner to look at. With
//      OLO_KESTREL_PAUSE_FILM=1 the frames are kept too:
//          ffmpeg -framerate 30 -i DriftLimited_50_%04d.jpg -pix_fmt yuv420p drift.mp4
//
// Pictures: OloEditor/assets/tests/visual/KestrelPause_<Backend>_*.png (git-ignored).

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Precipitation/PrecipitationSystem.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr f32 kStep = 1.0f / 30.0f;
        constexpr u32 kSecond = 30;
        constexpr f32 kWind = 5.0f; // m/s, and gusts of more than twice that
        constexpr f32 kGust = 12.0f;
        constexpr u32 kVisible = 12; // levels of 255 that show as a change

        // The share of pixels that changed by more than kVisible.
        f64 Changed(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            if (a.empty() || a.size() != b.size())
            {
                ADD_FAILURE() << "no two pictures to compare";
                return 1.0;
            }
            u64 changed = 0;
            for (sizet at = 0; at < a.size(); at += 4)
            {
                u32 most = 0;
                for (sizet channel = 0; channel < 3; ++channel)
                    most = std::max(most, static_cast<u32>(std::abs(static_cast<i32>(a[at + channel]) - static_cast<i32>(b[at + channel]))));
                changed += most > kVisible ? 1u : 0u;
            }
            return static_cast<f64>(changed) / (static_cast<f64>(a.size()) / 4.0);
        }

        void WritePicture(const std::filesystem::path& file, const std::vector<u8>& pixels)
        {
            ASSERT_NE(stbi_write_png(file.string().c_str(), kCaptureWidth, kCaptureHeight, 4, pixels.data(), kCaptureWidth * 4), 0) << file;
        }

        TEST(KestrelPauseVisualEvidence, NothingMovesInAPauseAndTheWindCarriesNoFlakeUpTheScreen)
        {
            const auto mode = Env::Get("OLO_KESTREL_PAUSE_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_PAUSE_VISUAL=vulkan or gl, in a process of its own";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string backend = *mode == "vulkan" ? "Vulkan" : "OpenGL";
            const bool film = Env::Get("OLO_KESTREL_PAUSE_FILM").value_or("") == "1";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL pause"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, 10, 11));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace
            auto* weather = Weather::Find(*scene);
            ASSERT_NE(weather, nullptr);
            const auto blow = [&](f32 wind, f32 gust, f32 snowfall)
            {
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->WindMetresPerSecond = wind;
                    sky->GustMetresPerSecond = gust;
                    sky->PrecipitationMm = snowfall;
                    sky->CloudFraction = 0.7f;
                }
            };
            blow(kWind, kGust, 20.0f);
            weather->Today.PrecipitationStartHour = 0;
            weather->Today.PrecipitationHours = 24;

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            f32 now = Time::GetTime();
            const auto frames = [&](u32 count)
            {
                for (u32 i = 0; i < count; ++i)
                {
                    now += kStep;
                    Time::SetMockTime(now);
                    device.Frame([&]()
                                 {
                        WinterLook::Present(*scene, kStep);
                        scene->OnUpdateRuntime(Timestep{ kStep }); });
                }
            };
            const auto choose = [&](u32 speed)
            {
                const auto receipt = scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
                ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            };
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual";
            std::filesystem::create_directories(directory);

            // Down the wind over the valley, the forest in the picture.
            const glm::vec3 base = FirstDescent::OverlookTarget();
            const auto look = [&](f32 tiltDegrees)
            {
                const auto& wind = scene->GetWindSettings().Direction;
                const glm::vec3 away = glm::normalize(glm::vec3(wind.x, 0.0f, wind.z));
                const f32 tilt = glm::radians(tiltDegrees);
                Aim(*scene, camera, base + 260.0f * (glm::vec3(0.0f, std::sin(tilt), 0.0f) - std::cos(tilt) * away), base);
            };

            ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
            frames(1);
            look(35.0f);
            frames(kWarmupFrames);
            EXPECT_NEAR(scene->GetWindSettings().Speed, kWind, 1.5f) << "the picture is not of the day that was set"; // the valley adds its own
            ASSERT_TRUE(scene->GetPrecipitationSettings().Enabled) << "it does not snow";
            const auto running = ReadUIComposite();
            frames(kSecond);
            const auto later = ReadUIComposite();
            ASSERT_NO_FATAL_FAILURE(choose(0));
            frames(kSecond / 2); // what the picture averages over time comes to rest
            const auto paused = ReadUIComposite();
            frames(kSecond);
            const auto still = ReadUIComposite();
            const f64 moved = Changed(running, later);
            const f64 rest = Changed(paused, still);
            std::cout << "[Pause] " << backend << " changed in a second: running " << 100.0 * moved << " %, paused " << 100.0 * rest << " %\n";
            ASSERT_NO_FATAL_FAILURE(WritePicture(directory / std::format("KestrelPause_{}_Paused.png", backend), paused));
            ASSERT_NO_FATAL_FAILURE(WritePicture(directory / std::format("KestrelPause_{}_PausedASecondLater.png", backend), still));
            // Measured on both backends: 0.3 % and 0.
            EXPECT_GT(moved, 0.001) << "control: a running game's picture moves";
            EXPECT_LT(rest, 0.0001) << "something moves in a pause";

            ASSERT_NO_FATAL_FAILURE(choose(Clock::kWatchSpeed));
            const f32 limit = scene->GetPrecipitationSettings().WindDriftLimit;
            EXPECT_GT(limit, 0.0f) << "KestrelStart.olo limits how far the wind carries a flake";
            if (film)
                std::filesystem::create_directories(directory / "pausefilm" / *mode);
            struct Shot
            {
                f32 Tilt;
                bool Storm;
            };
            for (const auto [tilt, storm] : { Shot{ 26.0f, false }, Shot{ 50.0f, false }, Shot{ 26.0f, true } })
            {
                if (storm)
                    blow(9.3f, 21.0f, 40.0f);
                for (const bool limited : { false, true })
                {
                    scene->GetPrecipitationSettings().WindDriftLimit = limited ? limit : 0.0f;
                    look(tilt);
                    frames(16 * kSecond); // longer than a flake lives: all of them fell this way
                    const std::string name = std::format("Drift{}_{:.0f}{}", limited ? "Limited" : "Free", tilt, storm ? "_Storm" : "");
                    std::vector<u8> ways = ReadUIComposite();
                    ASSERT_FALSE(ways.empty());
                    const auto air = PrecipitationSystem::GetStatistics();
                    std::cout << "[Drift] " << name << " wind=" << scene->GetWindSettings().Speed << " intensity=" << scene->GetPrecipitationSettings().Intensity
                              << " near=" << air.NearFieldAlive << " far=" << air.FarFieldAlive << '\n';
                    for (u32 i = 0; i < (film ? 6 * kSecond : kSecond / 2); ++i)
                    {
                        frames(1);
                        const auto pixels = ReadUIComposite();
                        ASSERT_EQ(pixels.size(), ways.size());
                        if (i < kSecond / 2)
                            std::ranges::transform(pixels, ways, ways.begin(), [](u8 a, u8 b)
                                                   { return std::max(a, b); });
                        if (film)
                            ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / "pausefilm" / *mode / std::format("{}_{:04}.jpg", name, i), pixels));
                    }
                    ASSERT_NO_FATAL_FAILURE(WritePicture(directory / std::format("KestrelPause_{}_{}.png", backend, name), ways));
                }
            }
        }
    } // namespace
} // namespace Kestrel::Tests
