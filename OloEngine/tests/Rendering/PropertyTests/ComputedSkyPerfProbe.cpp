// OLO_TEST_LAYER: L6
// =============================================================================
// ComputedSkyPerfProbe.cpp — what the computed sky costs (issue #2190).
//
// Prints, for the cube-map sizes KESTREL (128) and the default (256) use:
//   - GPU time of a whole picture, of one face, and of the three stages of a
//     keyframe (sky, irradiance, prefilter) and one ambient blend;
//   - processor time of a new slice, of a mix, and of a frame's Present at a
//     standing clock and at KESTREL's speeds 1, 3 and 4, from noon, through dusk
//     and at night, with the faces, blends and bakes it took. The sky is the
//     game's: its sun, moon, stars and the fade between them come from the clock.
//     The bake that starts a presenter is not counted.
//
// It has no baseline and asserts no time, so it cannot fail for reasons of the
// machine. It RUNS ONLY WHEN A FILTER NAMES IT: a full suite skips it. Run it in
// RELEASE, alone on the GPU, on both backends:
//
//   OloEngine-Tests --gtest_filter=ComputedSkyPerfProbe.*
//   (add --olo-rhi=vulkan for Vulkan)
//
// On the RX 5600 XT, OpenGL only (its driver cannot host the Vulkan backend):
//   gh workflow run gpu-conformance-amd.yml --ref <branch> -f gtest_filter=ComputedSkyPerfProbe.*
// The lines [ComputedSkyPerf] are in the test step's log and in gpu_amd.log.
//
// To compare with the sky before #2190, run it on that commit's parent with
// AtmosphereSky::ComputeUBO's old signature: the picture is the same six faces.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Atmosphere/Ephemeris.h"
#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Renderer/AtmosphereSky.h"
#include "OloEngine/Renderer/EnvironmentMap.h"
#include "OloEngine/Renderer/IBLPrecompute.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ShaderBindingLayout.h"
#include "OloEngine/Renderer/SkyCubemapBake.h"
#include "OloEngine/Renderer/TextureCubemap.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Renderer/UniformBuffer.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        [[nodiscard]] AtmosphereSkyParameters SunAt(f32 degrees)
        {
            AtmosphereSkyParameters params;
            params.SunDirection = glm::vec3(std::cos(glm::radians(degrees)), std::sin(glm::radians(degrees)), 0.0f);
            params.Air = { .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            return params;
        }

        // The sky of a clock at 47 N on a day in March, as Scene.cpp asks for it.
        [[nodiscard]] AtmosphereSkyParameters SkyAtHour(f64 hours)
        {
            EphemerisInputs inputs;
            inputs.TimeOfDayHours = static_cast<f32>(std::fmod(hours, 24.0));
            inputs.DayOfYear = 80;
            inputs.LatitudeDegrees = 47.0f;
            const SunMoonState state = Ephemeris::ComputeSunMoon(inputs);
            AtmosphereSkyParameters params;
            params.SunDirection = state.SunDirection;
            params.SunStrength = TimeOfDaySystem::SunStrength(4.5f, state.SunElevationRadians);
            params.Air = { .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            params.MoonDirection = state.MoonDirection;
            params.MoonIlluminatedFraction = state.MoonIlluminatedFraction;
            params.NightBlendFactor = Ephemeris::NightBlend(state.SunElevationRadians);
            params.StarRotationRadians = inputs.TimeOfDayHours / 24.0f * glm::two_pi<f32>();
            return params;
        }

        [[nodiscard]] f64 Median(std::vector<f64> values)
        {
            if (values.empty())
                return -1.0;
            std::ranges::sort(values);
            return values[values.size() / 2u];
        }

        [[nodiscard]] f64 MillisecondsOf(const std::function<void()>& work)
        {
            const auto start = std::chrono::steady_clock::now();
            work();
            return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
        }
    } // namespace

    class ComputedSkyPerfProbe : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override {}

        // GPU milliseconds of one `work`, from timestamps round eight of them; the
        // median of nine frames.
        [[nodiscard]] f64 GpuMilliseconds(const std::function<void()>& work)
        {
            constexpr u32 kRepeats = 8;
            std::vector<f64> samples;
            for (u32 round = 0; round < 9; ++round)
            {
                std::array<RHI::ResourceHandle, 2> queries{};
                RenderCommand::CreateQueries(RHI::QueryType::Timestamp, queries);
                bool stamped = false;
                RunInFrame([&]()
                           {
                    stamped = RenderCommand::WriteTimestamp(queries[0]);
                    for (u32 i = 0; i < kRepeats; ++i)
                        work();
                    stamped = RenderCommand::WriteTimestamp(queries[1]) && stamped; });
                RenderCommand::WaitForDeviceIdle();
                if (stamped)
                {
                    const u64 begin = RenderCommand::GetQueryResultU64(queries[0]);
                    const u64 end = RenderCommand::GetQueryResultU64(queries[1]);
                    if (end > begin)
                        samples.push_back(static_cast<f64>(end - begin) * 1.0e-6 / kRepeats);
                }
                RenderCommand::DeleteQueries(queries);
            }
            return Median(samples);
        }
    };

    TEST_F(ComputedSkyPerfProbe, WhatAPictureAKeyframeAndAFrameCost)
    {
        if (!GTEST_FLAG_GET(filter).contains("ComputedSkyPerfProbe"))
            GTEST_SKIP() << "a measurement, not a check: name it in --gtest_filter to run it";
        OLO_ENSURE_GPU_OR_SKIP();
        const char* backend = TestRenderBackend::IsVulkanProcess() ? "Vulkan" : "OpenGL";
        std::cout << "[ComputedSkyPerf] " << backend << '\n';

        // ---- Processor: the tables ----
        {
            // Heights no test and no scene asks for, so every slice is new.
            std::vector<f64> slices;
            for (const f32 height : { 4.0f, 5.0f, 6.0f, 8.0f, 10.0f })
            {
                (void)ClearAir::MixSkyTable({ .Haze = 90.5f, .HeightKm = height }, glm::radians(20.0f)); // the even glow, once
                const u64 before = ClearAir::GetSliceBuildCount();
                const f64 ms = MillisecondsOf([&]()
                                              { (void)ClearAir::MixSkyTable({ .Haze = 90.5f, .HeightKm = height }, glm::radians(42.0f)); });
                if (const u64 built = ClearAir::GetSliceBuildCount() - before; built > 0)
                    slices.push_back(ms / static_cast<f64>(built));
            }
            const AtmosphereSkyParameters params = SunAt(33.0f);
            (void)AtmosphereSky::ComputeUBO(params, 128);
            const f64 mixes = MillisecondsOf([&]()
                                             {
                for (u32 i = 0; i < 1000; ++i)
                    (void)AtmosphereSky::ComputeUBO(params, 128); });
            std::cout << "[ComputedSkyPerf] processor: a new slice " << Median(slices) << " ms, a mix into the uniform block " << mixes << " us\n";
        }

        for (const u32 resolution : { 128u, 256u })
        {
            Ref<TextureCubemap> sky;
            Ref<TextureCubemap> irradiance;
            Ref<TextureCubemap> irradianceB;
            Ref<TextureCubemap> prefilter;
            Ref<TextureCubemap> prefilterB;
            Ref<UniformBuffer> camera;
            Ref<UniformBuffer> block;
            SkyBake::RenderTargets targets;
            IBLPrecompute::CubemapBlendTargets blendA;
            IBLPrecompute::CubemapBlendTargets blendB;
            IBLConfiguration config;
            config.Recurring = true;
            const AtmosphereSkyUBO data = AtmosphereSky::ComputeUBO(SunAt(33.0f), resolution);
            const auto cube = [](u32 size, bool mips)
            {
                CubemapSpecification spec;
                spec.Width = size;
                spec.Height = size;
                spec.Format = ImageFormat::RGBA32F;
                spec.GenerateMips = mips;
                return TextureCubemap::Create(spec);
            };
            ShaderLibrary& library = Renderer3D::GetShaderLibrary();
            const auto paint = [&](u32 first, u32 count, bool mips)
            {
                block->SetData(&data, sizeof(AtmosphereSkyUBO));
                (void)SkyBake::RenderSkyFaces(sky, library.Get("AtmosphereSky"), camera, block, targets, first, count, mips);
            };
            RunInFrame([&]()
                       {
                sky = cube(resolution, true);
                irradiance = cube(config.IrradianceResolution, false);
                irradianceB = cube(config.IrradianceResolution, false);
                prefilter = cube(config.PrefilterResolution, true);
                prefilterB = cube(config.PrefilterResolution, true);
                camera = UniformBuffer::Create(ShaderBindingLayout::CameraUBO::GetSize(), ShaderBindingLayout::UBO_CAMERA, "CameraMatrices", "Camera");
                block = UniformBuffer::Create(sizeof(AtmosphereSkyUBO), ShaderBindingLayout::UBO_ATMOSPHERE_SKY);
                paint(0, 6, true);
                IBLPrecompute::GenerateIrradianceMapAdvanced(sky, irradiance, library, config);
                IBLPrecompute::GeneratePrefilterMapAdvanced(sky, prefilter, library, config); });
            ASSERT_TRUE(sky && irradiance && prefilter && camera && block);

            const f64 whole = GpuMilliseconds([&]()
                                              { paint(0, 6, true); });
            const f64 face = GpuMilliseconds([&]()
                                             { paint(2, 1, false); });
            const f64 diffuse = GpuMilliseconds([&]()
                                                { IBLPrecompute::GenerateIrradianceMapAdvanced(sky, irradiance, library, config); });
            const f64 glossy = GpuMilliseconds([&]()
                                               { IBLPrecompute::GeneratePrefilterMapAdvanced(sky, prefilter, library, config); });
            const f64 blend = GpuMilliseconds([&]()
                                              {
                (void)IBLPrecompute::BlendCubemaps(irradiance, irradiance, 0.5f, irradianceB, 1, library, blendA);
                (void)IBLPrecompute::BlendCubemaps(prefilter, prefilter, 0.5f, prefilterB, IBLPrecompute::PrefilterMipLevels, library, blendB); });
            std::cout << "[ComputedSkyPerf] GPU at " << resolution << ": picture " << whole << " ms, one face " << face << " ms, irradiance " << diffuse
                      << " ms, prefilter " << glossy << " ms, ambient blend " << blend << " ms\n";
        }

        // ---- A frame, as the game runs it ----
        struct Speed
        {
            const char* Name;
            f64 Rate;
        };
        for (const Speed& speed : { Speed{ "standing", 0.0 }, Speed{ "speed 1 (60x)", 60.0 }, Speed{ "900x", 900.0 }, Speed{ "speed 4 (3600x)", 3600.0 } })
        {
            for (const f64 from : { 12.0, 17.5, 23.0 }) // noon, a sun of 5 degrees with the night before it, the night itself
            {
                Ref<TimeOfDaySky> presenter = Ref<TimeOfDaySky>::Create();
                TimeOfDaySky::Frame frame;
                frame.MinSpanHours = 10.0 / 60.0;
                frame.InputsHash = 1;
                frame.Resolution = 128;
                constexpr u32 kFrames = 300;
                std::vector<f64> times;
                u64 facesBefore = 0;
                u64 blendsBefore = 0;
                u64 bakesBefore = 0;
                for (u32 i = 0; i <= kFrames; ++i)
                {
                    frame.PhysicalFrame = i + 1;
                    frame.RealSeconds = i / 60.0;
                    frame.ClockHours = from + frame.RealSeconds * speed.Rate / 3600.0;
                    f64 ms = 0.0;
                    RunInFrame([&]()
                               { ms = MillisecondsOf([&]()
                                                     { (void)presenter->Present(frame, SkyAtHour); }); });
                    if (i > 0)
                    {
                        times.push_back(ms);
                        continue;
                    }
                    // Neither its time nor its bake belongs to a frame of the game.
                    facesBefore = presenter->GetPaintedFaceCount();
                    blendsBefore = presenter->GetBlendCount();
                    bakesBefore = presenter->GetBakeCount();
                }
                const auto perFrame = [](u64 now, u64 before)
                { return static_cast<f64>(now - before) / kFrames; };
                if (speed.Rate <= 0.0)
                {
                    EXPECT_EQ(presenter->GetBakeCount(), bakesBefore) << "a standing clock bakes nothing";
                    EXPECT_EQ(presenter->GetPaintedFaceCount(), facesBefore) << "and paints nothing";
                }
                f64 sum = 0.0;
                for (const f64 ms : times)
                    sum += ms;
                std::cout << "[ComputedSkyPerf] " << speed.Name << ", from " << from << " h to " << frame.ClockHours << " h: processor mean " << sum / kFrames << " ms, median "
                          << Median(times) << " ms, most " << *std::ranges::max_element(times) << " ms; per frame " << perFrame(presenter->GetPaintedFaceCount(), facesBefore)
                          << " faces, " << perFrame(presenter->GetBlendCount(), blendsBefore) << " blends, " << perFrame(presenter->GetBakeCount(), bakesBefore)
                          << " bakes\n";
            }
        }
    }
} // namespace OloEngine::Tests
