// OLO_TEST_LAYER: L6

// Diagnostic, visual evidence, and contract test for #2359 (cloudy-day sky shade on snow).
//
// Answers the issue's first question with a real GPU measurement (whether GTAO runs in
// KestrelStart.olo and is applied to the computed sky's light), measures cloudy-day shade
// contrast under trees / at the hut / at the lift tower feet vs open snow, captures
// 1920x1080 PNGs for CloudyNoon, Snowfall, and ClearNoon, and records frame-time percentiles
// (median, 95%, 99%) plus GTAOPass GPU time.
//
//     set OLO_CLOUDY_SHADE_VISUAL=vulkan   (or gl)
//     set OLO_CLOUDY_SHADE_TAG=before      (or after)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelCloudyShade.*

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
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

        constexpr glm::vec2 kLiftBottom{ 3545.0f, -2805.0f };
        constexpr glm::vec2 kLiftTop{ 3437.0f, -3084.0f };
        constexpr f32 kStep = 1.0f / 30.0f;
        constexpr std::array<u16, 3> kSkills{ 100, 400, 700 };

        struct Percentiles
        {
            f64 Median = 0.0;
            f64 P95 = 0.0;
            f64 P99 = 0.0;
        };

        Percentiles ComputePercentiles(std::vector<f64> samples)
        {
            if (samples.empty())
                return {};
            std::sort(samples.begin(), samples.end());
            const auto at = [&](f64 q)
            {
                const sizet idx = std::min(samples.size() - 1, static_cast<sizet>(std::floor(q * static_cast<f64>(samples.size() - 1))));
                return samples[idx];
            };
            return { at(0.50), at(0.95), at(0.99) };
        }

        f64 PatchLuminance(const std::vector<u8>& pixels, glm::vec2 center, i32 halfW, i32 halfH)
        {
            const u32 x0 = static_cast<u32>(std::clamp(static_cast<i32>(std::round(center.x)) - halfW, 0, static_cast<i32>(kCaptureWidth - 1)));
            const u32 y0 = static_cast<u32>(std::clamp(static_cast<i32>(std::round(center.y)) - halfH, 0, static_cast<i32>(kCaptureHeight - 1)));
            const u32 x1 = static_cast<u32>(std::clamp(static_cast<i32>(std::round(center.x)) + halfW, static_cast<i32>(x0 + 1), static_cast<i32>(kCaptureWidth)));
            const u32 y1 = static_cast<u32>(std::clamp(static_cast<i32>(std::round(center.y)) + halfH, static_cast<i32>(y0 + 1), static_cast<i32>(kCaptureHeight)));
            return MeanLuminance(pixels, x0, y0, x1, y1);
        }

        TEST(KestrelCloudyShade, MeasureAndVerifyCloudySnowShade)
        {
            const auto mode = Env::Get("OLO_CLOUDY_SHADE_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_CLOUDY_SHADE_VISUAL=vulkan or gl to run the cloudy-shade measurement";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            const std::string backend = vulkan ? "Vulkan" : "OpenGL";
            const std::string tag = Env::Get("OLO_CLOUDY_SHADE_TAG").value_or("current");

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL cloudy shade"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            u64 record = 0;
            ASSERT_NO_FATAL_FAILURE(OpenLift(*scene, Shaped(*scene, C::Kind::Lift, "kestrel.lift.double_chair", { kLiftBottom, kLiftTop }, 3.5f), record));
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            ASSERT_NO_FATAL_FAILURE(FillLift(*scene, *built, 40, kSkills, 120));

            // Noon sun for clear/cloudy/snowfall comparison.
            auto suns = scene->GetAllEntitiesWith<TimeOfDayComponent, ProceduralSkyComponent>();
            ASSERT_NE(suns.begin(), suns.end());
            auto& day = suns.get<TimeOfDayComponent>(*suns.begin());
            auto* clock = Clock::Find(*scene);
            ASSERT_NE(clock, nullptr);
            clock->DriveTimeOfDay = false;
            day.m_Paused = true;
            day.m_DayOfYear = 50;
            day.m_TimeOfDayHours = 12.0f;

            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);

            const auto& layout = GuestCrowd::LiftFrame(*scene)->Lines.at(record).Layout;
            const auto& middle = layout.Supports[layout.Supports.Num() / 2];
            const auto at = layout.PointAt(middle.Distance);
            const glm::vec3 cable(static_cast<f32>(at.x), static_cast<f32>(middle.Ground + middle.Height), static_cast<f32>(at.y));
            const glm::vec3 towerFoot(static_cast<f32>(at.x), static_cast<f32>(middle.Ground), static_cast<f32>(at.y));
            const auto along = glm::vec2(layout.Direction());
            Aim(*scene, camera,
                cable + glm::vec3(28.0f * along.y - 22.0f * along.x, 3.0f, -28.0f * along.x - 22.0f * along.y),
                cable + glm::vec3(0.0f, -3.0f, 0.0f));

            const auto setWeather = [&](f32 precipitationMm, f32 cloudFraction)
            {
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->WindMetresPerSecond = 2.0f;
                    sky->GustMetresPerSecond = 4.0f;
                    sky->PrecipitationMm = precipitationMm;
                    sky->CloudFraction = cloudFraction;
                }
                weather->Today.PrecipitationStartHour = 0;
                weather->Today.PrecipitationHours = 24;
            };

            struct RestoreClock
            {
                ~RestoreClock()
                {
                    Time::ClearMockTime();
                }
            } restoreClock;
            f32 now = Time::GetTime();
            const auto stepFrame = [&]() -> f64
            {
                now += kStep;
                Time::SetMockTime(now);
                const auto t0 = std::chrono::steady_clock::now();
                device.Frame([&]()
                             {
                    Show(*scene, kStep);
                    scene->OnUpdateRuntime(Timestep{ kStep }); });
                const auto t1 = std::chrono::steady_clock::now();
                return std::chrono::duration<f64, std::milli>(t1 - t0).count();
            };

            // Report active AO configuration after SceneTransition::ApplySceneRenderSettings.
            const auto& pp = Renderer3D::GetPostProcessSettings();
            std::cout << std::format(
                "[CloudyShade] backend={} tag={} ActiveAOTechnique={} GTAOEnabled={} SSAOEnabled={} GTAORadius={:.2f} GTAOWideRadius={:.2f} GTAOPower={:.2f} GTAODenoisePasses={} SphereProxyAOEnabled={}\n",
                backend, tag, static_cast<int>(pp.ActiveAOTechnique), pp.GTAOEnabled, pp.SSAOEnabled,
                pp.GTAORadius, pp.GTAOWideRadius, pp.GTAOPower, pp.GTAODenoisePasses, pp.SphereProxyAOEnabled);

            const auto outDir = ProjectDirectory().parent_path() / "assets/tests/visual/cloudy_shade";
            std::filesystem::create_directories(outDir);

            // 1. Cloudy noon (overcast, no snowfall) — primary measurement & timing cell.
            setWeather(0.0f, 0.95f);
            for (int i = 0; i < kWarmupFrames; ++i)
                (void)stepFrame();

            std::vector<f64> frameMs;
            std::vector<f64> gtaoGpuMs;
            std::vector<f64> wholeGpuMs;
            constexpr int kMeasureFrames = 40;
            frameMs.reserve(kMeasureFrames);
            for (int i = 0; i < kMeasureFrames; ++i)
            {
                frameMs.push_back(stepFrame());
                const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                if (!timings.IsStale() && timings.Frame.IsValid())
                    wholeGpuMs.push_back(timings.Frame.GpuMs);
                for (const auto& pass : timings.Passes)
                {
                    if (pass.Name == "GTAOPass" && pass.Sample.IsValid())
                        gtaoGpuMs.push_back(pass.Sample.GpuMs);
                }
            }

            const auto cloudyOn = CaptureUIComposite(outDir / std::format("CloudyShade_{}_{}_CloudyNoon.png", backend, tag));
            ASSERT_FALSE(cloudyOn.empty());

            // Measure whether GTAO is applied to the computed sky on this cloudy frame:
            // toggle GTAO off for 15 frames and compare against GTAO on.
            const bool savedGtao = Renderer3D::GetPostProcessSettings().GTAOEnabled;
            Renderer3D::GetPostProcessSettings().GTAOEnabled = false;
            Renderer3D::ApplyRendererSettings();
            for (int i = 0; i < 15; ++i)
                (void)stepFrame();
            const auto cloudyOff = ReadUIComposite();
            ASSERT_FALSE(cloudyOff.empty());
            Renderer3D::GetPostProcessSettings().GTAOEnabled = savedGtao;
            Renderer3D::ApplyRendererSettings();
            for (int i = 0; i < 15; ++i)
                (void)stepFrame();

            const u64 aoDiffPixels = DifferingPixels(cloudyOn, cloudyOff);
            const f64 openSnowOn = MeanLuminance(cloudyOn, 1100, 780, 1500, 980);
            const f64 openSnowOff = MeanLuminance(cloudyOff, 1100, 780, 1500, 980);

            // Sample snow right beside the lift tower foot (projected), around the hut base, and along the near forest edge.
            const auto towerPx = PixelOf(*scene, towerFoot);
            ASSERT_TRUE(towerPx.has_value());
            const f64 towerBaseOn = PatchLuminance(cloudyOn, *towerPx + glm::vec2(0.0f, 10.0f), 45, 18);
            const f64 towerBaseOff = PatchLuminance(cloudyOff, *towerPx + glm::vec2(0.0f, 10.0f), 45, 18);
            // Hut base snow strip right below the stone foundation in this fixed camera pose.
            const f64 hutBaseOn = MeanLuminance(cloudyOn, 480, 485, 650, 515);
            const f64 hutBaseOff = MeanLuminance(cloudyOff, 480, 485, 650, 515);
            // Snow directly under the foreground-left spruce canopy.
            const f64 underTreeOn = MeanLuminance(cloudyOn, 360, 760, 520, 920);
            const f64 underTreeOff = MeanLuminance(cloudyOff, 360, 760, 520, 920);
            // Snow strip along the midground forest edge (just below the spruce line).
            const f64 forestEdgeOn = MeanLuminance(cloudyOn, 1060, 325, 1360, 365);
            const f64 forestEdgeOff = MeanLuminance(cloudyOff, 1060, 325, 1360, 365);

            const auto wallP = ComputePercentiles(frameMs);
            const auto gpuP = ComputePercentiles(wholeGpuMs);
            const auto gtaoP = ComputePercentiles(gtaoGpuMs);

            std::cout << std::format(
                "[CloudyShade] {} {} CloudyNoon: GTAO_on_vs_off_diff_px={} | openSnow={:.1f} (off={:.1f}) hutBase={:.1f} (off={:.1f}) towerBase={:.1f} (off={:.1f}) underTree={:.1f} (off={:.1f}) forestEdge={:.1f} (off={:.1f})\n",
                backend, tag, aoDiffPixels, openSnowOn, openSnowOff, hutBaseOn, hutBaseOff,
                towerBaseOn, towerBaseOff, underTreeOn, underTreeOff, forestEdgeOn, forestEdgeOff);
            std::cout << std::format(
                "[CloudyShade] {} {} Timing(ms): wall med={:.2f} p95={:.2f} p99={:.2f} | gpu med={:.2f} p95={:.2f} p99={:.2f} | GTAOPass med={:.3f} p95={:.3f} (n={})\n",
                backend, tag, wallP.Median, wallP.P95, wallP.P99, gpuP.Median, gpuP.P95, gpuP.P99,
                gtaoP.Median, gtaoP.P95, gtaoGpuMs.size());

            // 2. Snowfall (same pose, heavy snow, overcast).
            setWeather(40.0f, 1.0f);
            for (int i = 0; i < 90; ++i)
                (void)stepFrame();
            const auto snowfall = CaptureUIComposite(outDir / std::format("CloudyShade_{}_{}_Snowfall.png", backend, tag));
            ASSERT_FALSE(snowfall.empty());

            // 3. Clear noon (same pose, sunny day — must not change visibly).
            setWeather(0.0f, 0.10f);
            for (int i = 0; i < 90; ++i)
                (void)stepFrame();
            const auto clearNoon = CaptureUIComposite(outDir / std::format("CloudyShade_{}_{}_ClearNoon.png", backend, tag));
            ASSERT_FALSE(clearNoon.empty());
            const f64 clearOpenSnow = MeanLuminance(clearNoon, 1100, 780, 1500, 980);
            std::cout << std::format("[CloudyShade] {} {} ClearNoon: openSnow={:.1f}\n", backend, tag, clearOpenSnow);

            // Contract assertions for #2359:
            // 1. Open snow keeps its approved cloudy brightness and is not darkened by AO.
            EXPECT_GT(openSnowOn, 165.0) << "open snow on a cloudy day dropped below approved brightness";
            EXPECT_LT(openSnowOn, 235.0) << "open snow on a cloudy day blew out";
            EXPECT_NEAR(openSnowOn, openSnowOff, 4.0) << "AO must not darken flat open snow";
            // 2. Sky occlusion visibly shades the snow at the hut base, tower foot, and forest edge
            //    (baseline GTAO at 0.5 m gave only 0.9 / 2.0 / 1.1 luma delta and 512k diff px).
            EXPECT_GE(hutBaseOff - hutBaseOn, 3.0) << "GTAO does not visibly shade the snow beside the lift hut";
            EXPECT_GE(towerBaseOff - towerBaseOn, 4.0) << "GTAO does not visibly shade the snow around the lift tower feet";
            EXPECT_GE(forestEdgeOff - forestEdgeOn, 2.0) << "GTAO does not visibly shade the snow along the forest edge";
            EXPECT_GE(openSnowOn - hutBaseOn, 20.0) << "no visible sky shade on the snow beside the lift hut";
            EXPECT_GE(openSnowOn - forestEdgeOn, 57.0) << "no visible sky shade on the snow along the forest edge";
            EXPECT_GT(aoDiffPixels, 650'000u) << "GTAO is not visibly shading the cloudy-day sky light";
        }
    } // namespace
} // namespace Kestrel::Tests
