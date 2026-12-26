// OLO_TEST_LAYER: L8

// The generic cable fixture uses a single red grip to measure screen-space
// travel independently of background pixels, temporal jitter and the cable.
// Run in both test processes. OLO_LIFT_MATRIX=1 adds the other two views,
// upscale requests, Deferred MSAA and fallback rows to the native side view.

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Commands/CommandBucket.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GBuffer.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Instancing/RopeRenderer.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Passes/SceneRenderPass.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscalePolicy.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;
        constexpr f64 kTravel = 6.0;
        constexpr f64 kStep = 1.1; // 0.5 s at 2.2 m/s, on one straight chord
        constexpr f64 kPitch = 12.0;
        constexpr std::array<glm::dvec3, 5> kSamples{
            glm::dvec3(-20, 6, 0), glm::dvec3(-10, 6, 0), glm::dvec3(0, 10, 0),
            glm::dvec3(10, 9, 0), glm::dvec3(20, 12, 0)
        };

        struct View
        {
            const char* Name;
            glm::vec3 Eye;
            f32 Pitch;
        };
        constexpr View kSide{ "Side", { 0, 10, 34 }, 0.10f };
        constexpr View kStation{ "Station", { -14, 9, 14 }, 0.22f };
        constexpr View kOverview{ "Overview", { 0, 40, 28 }, 0.85f };

        using Frame = std::vector<u8>;

        u32 ChangedPixels(const Frame& a, const Frame& b)
        {
            u32 count = 0;
            for (sizet i = 0; i < a.size(); i += 4)
            {
                // A 10 % change in any channel excludes subtle dither.
                if (std::abs(a[i] - b[i]) > 25 || std::abs(a[i + 1] - b[i + 1]) > 25 || std::abs(a[i + 2] - b[i + 2]) > 25)
                    ++count;
            }
            return count;
        }

        // Measure the red silhouette at pixel centres. Weighting by brightness
        // pulls the centroid towards the lit face of the grip in oblique views.
        glm::dvec2 Marker(const Frame& frame)
        {
            glm::dvec2 sum(0);
            u32 count = 0;
            for (sizet i = 0; i < frame.size(); i += 4)
            {
                const int red = frame[i] - std::max(frame[i + 1], frame[i + 2]);
                if (red <= 30)
                    continue;
                sum += glm::dvec2((i / 4) % kWidth, (i / 4) / kWidth) + glm::dvec2(0.5);
                ++count;
            }
            EXPECT_GT(count, 0u) << "Missing red grip";
            return sum / static_cast<f64>(std::max(1u, count));
        }

        void Save(const Frame& pixels, const std::string& name)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            ASSERT_FALSE(ec) << ec.message();
            const std::string file = (dir / (name + ".png")).string();
            constexpr int stride = static_cast<int>(kWidth * 4);
            // RHI readback is bottom row first on both backends.
            Frame topDown(pixels.size());
            for (u32 row = 0; row < kHeight; ++row)
                std::copy_n(pixels.data() + (kHeight - 1 - row) * stride, stride, topDown.data() + row * stride);
            ASSERT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kWidth), static_cast<int>(kHeight), 4, topDown.data(), stride), 0) << file;
        }

        struct Cell
        {
            UpscaleMode Mode = UpscaleMode::Off;
            UpscalerTechnique Technique = UpscalerTechnique::Spatial;
            u32 Samples = 1;
        };
    } // namespace

    class LiftVisualEvidence : public RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            GetScene().SetLightGizmosVisible(false);
            GetScene().SetGridVisible(false);
            GetScene().SetWorldAxisHelperVisible(false);
            Entity sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(0.15f, -0.75f, -1.0f));
            light.m_Intensity = 2.0f;
            light.m_Color = glm::vec3(1.0f);

            m_Owner = GetScene().CreateEntity("Cable");
            auto& batch = m_Owner.AddComponent<InstancedMeshComponent>();
            const auto cube = MeshPrimitives::CreateCube();
            ASSERT_TRUE(cube);
            batch.MeshSource = cube->GetMeshSource();
            batch.UseGPUSceneHistory = true;
            batch.CastShadows = false;
            m_Path = RopePath::Build(kSamples, 4.0);
            ASSERT_GT(m_Path.Outgoing(), 40.0);
            m_Strands = m_Path.Strands(0.09f, glm::vec4(0.4f, 0.45f, 0.5f, 1));
            // Cross the default compute-cull threshold. Put hidden sources
            // before the red grip so a post-cull index used as a source
            // index would send the marker outside every camera's frustum.
            const auto distant = glm::translate(glm::mat4(1), glm::vec3(0, 0, 1000));
            for (i32 i = 0; i < 1024; ++i)
                m_Strands.Add(MakeRopeInstance(static_cast<u64>(m_Strands.Num()) + 1, distant, glm::vec4(1)));
        }

        // Same owner, mesh and IDs throughout. Two runs of cable, a grip,
        // hanger and seat per carrier. Only the leading grip is red.
        void Publish(f64 travel)
        {
            auto& batch = m_Owner.GetComponent<InstancedMeshComponent>();
            auto& members = batch.Instances;
            const CarrierInstances grips(m_Path, kPitch);
            if (members.IsEmpty())
                members = m_Strands;
            i32 slot = m_Strands.Num();
            const auto part = [&](const glm::mat4& grip, glm::vec3 offset, glm::vec3 size, glm::vec4 colour)
            {
                const glm::mat4 model = glm::scale(glm::translate(grip, offset), size);
                const u64 id = static_cast<u64>(slot) + 1;
                if (slot < members.Num())
                    members[slot] = MakeRopeInstance(id, model, colour);
                else
                    members.Add(MakeRopeInstance(id, model, colour));
                ++slot;
            };
            for (i32 i = 0; i < grips.Count(); ++i)
            {
                const glm::mat4 grip = m_Path.Grip(grips.Arc(i, travel));
                constexpr glm::vec4 blue(0.04f, 0.42f, 1, 1);
                part(grip, glm::vec3(0), glm::vec3(0.55f), i == 0 ? glm::vec4(1, 0.01f, 0.01f, 1) : blue);
                part(grip, { 0, -1, 0 }, { 0.11f, 2, 0.11f }, glm::vec4(0.7f, 0.7f, 0.7f, 1));
                part(grip, { 0, -2, 0 }, { 1.2f, 0.25f, 0.7f }, blue);
            }
            batch.InvalidateMergedCache();
        }

        void Capture(const EditorCamera& camera, Frame& pixels)
        {
            RunEditorFrames(camera, 1);
            const auto& members = m_Owner.GetComponent<InstancedMeshComponent>().Instances;
            if (!members.IsEmpty())
            {
                EXPECT_EQ(Renderer3D::GetGPUSceneLinkedDrawCount(), static_cast<u32>(members.Num()));
                EXPECT_EQ(Renderer3D::GetGPUSceneUnlinkedDrawCount(), 0u);
                const auto& stats = Renderer3D::GetStats();
                const u32 consumed = CommandDispatch::GetGPUSceneConsumedDrawCount();
                EXPECT_GT(consumed, 0u);
                if (Renderer3D::UsesGPUInstanceCull(static_cast<sizet>(members.Num()), true))
                    EXPECT_GT(stats.LinkedCullBatches, 0u);
                if (members.Num() > static_cast<i32>(CommandBucketConfig::kMaxDispatchableMeshInstances))
                    EXPECT_GE(consumed, 2u);
                EXPECT_EQ(stats.FallbackCullBatches, 0u);
                EXPECT_EQ(CommandDispatch::GetGPUSceneFallbackDrawCount(), 0u);
            }
            // GPU Scene advances history on the next physical frame.
            RunEditorFrames(camera, Renderer3D::IsTemporalUpscaleActive() ? 11u : 2u);
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, kWidth);
            ASSERT_EQ(height, kHeight);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(width) * height * 4u);
        }

        static EditorCamera ConfigureCamera(RenderingPath path, const View& view, Cell cell)
        {
            auto& settings = Renderer3D::GetRendererSettings();
            settings.Path = path;
            settings.ShowGrid = false;
            settings.Deferred.MSAASampleCount = cell.Samples;
            auto& post = Renderer3D::GetPostProcessSettings();
            post.Upscale = cell.Mode;
            post.Technique = cell.Technique;
            post.AutoExposureEnabled = false;
            post.Exposure = 1.0f;
            post.TAAEnabled = false;
            post.BloomEnabled = false;
            Renderer3D::ApplyRendererSettings();

            EditorCamera camera(45.0f, static_cast<f32>(kWidth) / kHeight, 0.05f, 200.0f);
            camera.SetViewportSize(static_cast<f32>(kWidth), static_cast<f32>(kHeight));
            camera.SetPose(view.Eye, 0.0f, view.Pitch);
            return camera;
        }

        static void CheckUpscaler(Cell cell)
        {
            using namespace TemporalUpscalePolicy;
            const auto& resolution = Renderer3D::GetUpscaleResolution();
            const auto result = resolution.Result;
            const bool temporal = cell.Technique == UpscalerTechnique::Temporal;
            if (cell.Mode == UpscaleMode::Off)
            {
                EXPECT_EQ(result.Resolved, ResolvedUpscaler::Native);
            }
            else if (!temporal || resolution.SceneSampleCount > 1 || TestRenderBackend::IsVulkanProcess())
            {
                EXPECT_EQ(result.Resolved, ResolvedUpscaler::Spatial);
                if (temporal)
                {
                    EXPECT_EQ(result.Fallback, resolution.SceneSampleCount > 1 ? TemporalFallback::MSAAResolved : TemporalFallback::BackendNotOpenGL);
                }
            }
            else if (result.Resolved != ResolvedUpscaler::Temporal)
            {
                EXPECT_EQ(result.Resolved, ResolvedUpscaler::Spatial);
                EXPECT_EQ(result.Fallback, TemporalFallback::UpscalerUnavailable);
            }
        }

        void CheckCell(RenderingPath path, const View& view, Cell cell)
        {
            using namespace TemporalUpscalePolicy;
            constexpr std::array kModes{ "Off", "Quality", "Balanced", "Performance", "UltraPerformance" };
            const bool temporal = cell.Technique == UpscalerTechnique::Temporal;
            const std::string label = std::string(ToToken(path)) + "_" + view.Name + "_" + kModes[static_cast<sizet>(cell.Mode)] +
                                      (temporal ? "_Temporal_" : "_Spatial_") + std::to_string(cell.Samples) + "x_";
            SCOPED_TRACE(label);
            // Both the settings layer and GBuffer::Create can clamp a request.
            const u32 settingLimit = Renderer3D::GetMaxMSAASamples();
            const u32 framebufferLimit = std::max(1u, RenderCommand::GetMaxFramebufferSamples());
            const u32 limit = settingLimit ? std::min(settingLimit, framebufferLimit) : framebufferLimit;
            if (cell.Samples > limit)
            {
                std::cout << "[LiftUnsupported] " << TestRenderBackend::EvidenceName("Lift") << label
                          << " requested=" << cell.Samples << " max=" << limit << '\n';
                return;
            }
            const auto camera = ConfigureCamera(path, view, cell);
            const std::string name = TestRenderBackend::EvidenceName("Lift") + label;
            Frame off, start, moved, held;
            u32 samples = 0;
            const auto capture = [&](Frame& pixels)
            {
                ASSERT_NO_FATAL_FAILURE(Capture(camera, pixels));
                const auto& resolution = Renderer3D::GetUpscaleResolution();
                ASSERT_TRUE(resolution.Latched);
                ASSERT_EQ(resolution.Path, path);
                samples = resolution.SceneSampleCount;
                if (path == RenderingPath::Deferred)
                {
                    const auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                    ASSERT_TRUE(pass && pass->GetGBuffer());
                    samples = pass->GetGBuffer()->GetSampleCount();
                }
                ASSERT_EQ(samples, cell.Samples);
                ASSERT_EQ(resolution.SceneSampleCount, samples);
            };
            auto& batch = m_Owner.GetComponent<InstancedMeshComponent>();
            batch.Instances.Reset();
            batch.InvalidateMergedCache();
            ASSERT_NO_FATAL_FAILURE(capture(off));
            Publish(kTravel);
            ASSERT_NO_FATAL_FAILURE(capture(start));
            Publish(kTravel + kStep);
            ASSERT_NO_FATAL_FAILURE(capture(moved));
            Publish(kTravel + kStep);
            ASSERT_NO_FATAL_FAILURE(capture(held));

            const auto& resolution = Renderer3D::GetUpscaleResolution();
            EXPECT_EQ(resolution.Mode, cell.Mode);
            EXPECT_EQ(resolution.Technique, cell.Technique);
            Save(off, TestRenderBackend::EvidenceName("LiftOff") + label + "Start");
            Save(start, name + "Start");
            Save(moved, name + "Moved");
            Save(held, name + "Held");
            const auto result = resolution.Result;
            CheckUpscaler(cell);
            const auto scene = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
            ASSERT_TRUE(scene);
            const u32 width = scene->GetActiveViewportWidth();
            const u32 height = scene->GetActiveViewportHeight();
            const f32 scale = UpscaleModeToRenderScale(cell.Mode);
            EXPECT_EQ(width, static_cast<u32>(std::floor(kWidth * scale)));
            EXPECT_EQ(height, static_cast<u32>(std::floor(kHeight * scale)));

            // Independent analytic motion. First chord runs along +X at y=6,
            // z=-2. A pitch-only camera leaves X horizontal at fixed depth.
            const auto projected = [&](f64 travel)
            {
                const glm::vec4 clip = camera.GetViewProjection() * glm::vec4(-20.0f + static_cast<f32>(travel), 6, -2, 1);
                return 0.5 * (1.0 + static_cast<f64>(clip.x) / clip.w) * kWidth;
            };
            const u32 coverage = ChangedPixels(start, off);
            const u32 motion = ChangedPixels(moved, start);
            const glm::dvec2 a = Marker(start);
            const glm::dvec2 b = Marker(moved);
            const f64 drift = glm::distance(b, Marker(held));
            const f64 expected = projected(kTravel + kStep) - projected(kTravel);
            std::cout << "[Lift] " << name << " scene=" << width << "x" << height << " display=" << kWidth << "x" << kHeight
                      << " samples=" << samples << " technique=" << ToToken(result.Resolved)
                      << " fallback=" << ToToken(result.Fallback) << " coverage_px=" << coverage << " motion_px=" << motion
                      << " start_x_px=" << a.x << " predicted_x_px=" << projected(kTravel)
                      << " grip_dx_px=" << b.x - a.x << " predicted_dx_px=" << expected << " held_drift_px=" << drift << '\n';
            // Even the overview projects the marker alone to >10 px per
            // side. Allow one coarsest internal texel for jitter/reconstruction
            // at each endpoint, still well below one full step of travel.
            EXPECT_GT(coverage, 100u);
            EXPECT_GT(motion, 50u);
            const f64 texel = 1.0 / scale;
            EXPECT_NEAR(a.x, projected(kTravel), 2.0 * texel);
            EXPECT_NEAR(b.x - a.x, expected, 2.0 * texel);
            EXPECT_LE(drift, texel);
        }

        // Level to the guide wheels at both ends, the return high on the posts between them.
        static RopePath BuildTow()
        {
            constexpr std::array<glm::dvec3, 6> run{ glm::dvec3(0, 1, 16), glm::dvec3(0, 1, 14.65), glm::dvec3(0, 1, 4),
                                                     glm::dvec3(0, 1, -36), glm::dvec3(0, 1, -46.65), glm::dvec3(0, 1, -48) };
            constexpr std::array<f64, 6> rise{ 0.0, 0.0, 1.25, 1.25, 0.0, 0.0 };
            return RopePath::Build(run, 1.8, rise);
        }

        // CP1 base view (#2066). A moving grip can pass its centroid test
        // even when whole spans of the paused tow disappear over snow.
        void CheckPausedTow(RenderingPath path)
        {
            constexpr View base{ "Base", { 0, 50, 32 }, 1.0f };
            const auto tow = BuildTow();
            constexpr f32 width = 0.075f;
            auto snow = GetScene().CreateEntity("Snow");
            auto& ground = snow.AddComponent<InstancedMeshComponent>();
            auto& cable = m_Owner.GetComponent<InstancedMeshComponent>();
            ground.MeshSource = cable.MeshSource;
            ground.CastShadows = false;
            ground.Instances.Add(MakeRopeInstance(1, glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, -1, 0)), glm::vec3(150, 2, 150)), glm::vec4(1)));
            cable.MeshSource = tow.BakeStrands(*ground.MeshSource, {}, width);
            ASSERT_TRUE(cable.MeshSource);
            cable.Instances.Reset();
            cable.Instances.Add(MakeStrandInstance(glm::mat4(1), width, glm::vec4(0.055f, 0.045f, 0.04f, 1)));
            cable.InvalidateMergedCache();
            for (const Cell cell : { Cell{}, Cell{ UpscaleMode::UltraPerformance },
                                     Cell{ UpscaleMode::UltraPerformance, UpscalerTechnique::Temporal } })
            {
                const auto camera = ConfigureCamera(path, base, cell);
                const bool native = cell.Mode == UpscaleMode::Off;
                const bool temporal = cell.Technique == UpscalerTechnique::Temporal;
                const std::string label = TestRenderBackend::EvidenceName("LiftTow") + ToToken(path) +
                                          (native ? "_Native" : temporal ? "_UltraTemporal"
                                                                         : "_UltraSpatial");
                SCOPED_TRACE(label);
                RunEditorFrames(camera, 12);
                const auto& resolution = Renderer3D::GetUpscaleResolution();
                ASSERT_TRUE(resolution.Latched);
                ASSERT_EQ(resolution.Path, path);
                ASSERT_EQ(resolution.Mode, cell.Mode);
                ASSERT_EQ(resolution.Technique, cell.Technique);
                const auto scene = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(scene);
                ASSERT_EQ(scene->GetActiveViewportWidth(), native ? kWidth : 639u);
                ASSERT_EQ(scene->GetActiveViewportHeight(), native ? kHeight : 359u);
                ASSERT_EQ(resolution.SceneSampleCount, 1u);
                CheckUpscaler(cell);
                for (u32 frame = 0; frame < 6; ++frame)
                {
                    RunEditorFrames(camera, 1);
                    Frame pixels;
                    u32 w = 0, h = 0;
                    ASSERT_TRUE(ReadbackComposite(pixels, w, h));
                    ASSERT_EQ(w, kWidth);
                    ASSERT_EQ(h, kHeight);
                    ASSERT_EQ(pixels.size(), static_cast<sizet>(w) * h * 4);
                    if (frame == 0)
                        Save(pixels, label);
                    std::cout << "[LiftTow] " << label << " frame=" << frame << " resolved=" << ToToken(resolution.Result.Resolved)
                              << " fallback=" << ToToken(resolution.Result.Fallback);
                    for (const int x : { 938, 978 })
                    {
                        int gap = 0, longest = 0, visible = 0;
                        for (u32 row = 90; row < 470; ++row)
                        {
                            const auto luma = [&](int column)
                            {
                                const auto i = 4 * ((h - 1 - row) * w + static_cast<u32>(column));
                                return (299 * pixels[i] + 587 * pixels[i + 1] + 114 * pixels[i + 2] + 500) / 1000;
                            };
                            int darkest = 255;
                            for (int i = x - 9; i < x + 9; ++i)
                                darkest = std::min(darkest, luma(i));
                            const bool hit = luma(890) - darkest >= 22;
                            visible += hit ? 1 : 0;
                            gap = hit ? 0 : gap + 1;
                            longest = std::max(longest, gap);
                        }
                        std::cout << " x=" << x << " visible=" << visible << " longest=" << longest;
                        EXPECT_LE(longest, 3) << "frame " << frame << " strand " << x;
                        EXPECT_GE(visible, 375) << "frame " << frame << " strand " << x;
                    }
                    std::cout << '\n';
                }
            }
        }

        void Sweep(RenderingPath path)
        {
            ASSERT_NO_FATAL_FAILURE(CheckCell(path, kSide, {}));
            if (!Env::IsTruthy("OLO_LIFT_MATRIX"))
            {
                ASSERT_NO_FATAL_FAILURE(CheckTowTestRun(path, 1u));
                if (path == RenderingPath::Deferred)
                    ASSERT_NO_FATAL_FAILURE(CheckTowTestRun(path, 4u));
                ASSERT_NO_FATAL_FAILURE(CheckPausedTow(path));
                return;
            }
            ASSERT_NO_FATAL_FAILURE(CheckCell(path, kStation, {}));
            for (const u32 samples : { 1u, 2u, 4u, 8u })
            {
                if (samples > 1 && path != RenderingPath::Deferred)
                    break;
                if (samples > 1)
                {
                    ASSERT_NO_FATAL_FAILURE(CheckCell(path, kSide, { UpscaleMode::Off, UpscalerTechnique::Spatial, samples }));
                }
                for (const auto mode : { UpscaleMode::Quality, UpscaleMode::Balanced, UpscaleMode::Performance, UpscaleMode::UltraPerformance })
                {
                    ASSERT_NO_FATAL_FAILURE(CheckCell(path, kSide, { mode, UpscalerTechnique::Spatial, samples }));
                    ASSERT_NO_FATAL_FAILURE(CheckCell(path, kSide, { mode, UpscalerTechnique::Temporal, samples }));
                }
            }
            AppendFullDraw(m_Strands);
            ASSERT_NO_FATAL_FAILURE(CheckCell(path, kOverview, {}));
            ASSERT_NO_FATAL_FAILURE(CheckTowTestRun(path, 1u));
            if (path == RenderingPath::Deferred)
                ASSERT_NO_FATAL_FAILURE(CheckTowTestRun(path, 4u));
            ASSERT_NO_FATAL_FAILURE(CheckPausedTow(path));
        }

        // Raised-return rope tow test run (#2069): empty carriers advance around the
        // planar tilted bullwheel without losing the rope wrap or carrier motion.
        void CheckTowTestRun(RenderingPath path, u32 samples = 1u)
        {
            const u32 settingLimit = Renderer3D::GetMaxMSAASamples();
            const u32 framebufferLimit = std::max(1u, RenderCommand::GetMaxFramebufferSamples());
            const u32 limit = settingLimit ? std::min(settingLimit, framebufferLimit) : framebufferLimit;
            if (samples > limit)
            {
                std::cout << "[LiftUnsupported] " << TestRenderBackend::EvidenceName("LiftTowTestRun") << ToToken(path)
                          << " requested_msaa=" << samples << " max=" << limit << '\n';
                return;
            }
            constexpr View close{ "TowTestRun", { 2.5f, 3.6f, 21.5f }, 0.35f };
            const auto tow = BuildTow();
            ASSERT_GT(tow.Length(), 120.0);
            const auto cube = MeshPrimitives::CreateCube();
            ASSERT_TRUE(cube);
            auto& batch = m_Owner.GetComponent<InstancedMeshComponent>();
            batch.MeshSource = cube->GetMeshSource();
            const auto strands = tow.Strands(0.075f, glm::vec4(0.15f, 0.14f, 0.13f, 1));
            const CarrierInstances grips(tow, 15.0);
            const auto publish = [&](f64 travel)
            {
                batch.Instances = strands;
                for (i32 i = 0; i < grips.Count(); ++i)
                {
                    const auto grip = tow.Grip(grips.Arc(i, travel));
                    const auto handle = glm::scale(glm::translate(grip, glm::vec3(0.0f, -0.35f, 0.0f)), glm::vec3(0.46f, 0.14f, 0.14f));
                    batch.Instances.Add(MakeRopeInstance(static_cast<u64>(batch.Instances.Num()) + 1, handle,
                                                         i == 0 ? glm::vec4(1.0f, 0.05f, 0.05f, 1.0f) : glm::vec4(0.86f, 0.58f, 0.20f, 1.0f)));
                }
                batch.InvalidateMergedCache();
            };
            const Cell cell{ UpscaleMode::Off, UpscalerTechnique::Spatial, samples };
            const auto camera = ConfigureCamera(path, close, cell);
            const std::string label = TestRenderBackend::EvidenceName("LiftTowTestRun") + ToToken(path) +
                                      (samples > 1u ? ("_" + std::to_string(samples) + "x") : "");
            SCOPED_TRACE(label);
            Frame t0, t1;
            publish(1.5);
            ASSERT_NO_FATAL_FAILURE(Capture(camera, t0));
            const auto& resolution = Renderer3D::GetUpscaleResolution();
            ASSERT_TRUE(resolution.Latched);
            ASSERT_EQ(resolution.SceneSampleCount, samples);
            if (path == RenderingPath::Deferred)
            {
                const auto* pass = static_cast<SceneRenderPass*>(Renderer3D::GetRenderStreamNode(Renderer3D::RenderStreamType::Geometry));
                ASSERT_TRUE(pass && pass->GetGBuffer());
                ASSERT_EQ(pass->GetGBuffer()->GetSampleCount(), samples);
            }
            publish(4.0);
            ASSERT_NO_FATAL_FAILURE(Capture(camera, t1));
            Save(t0, label + "_t0");
            Save(t1, label + "_t1");
            const u32 moved = ChangedPixels(t1, t0);
            std::cout << "[LiftTowTestRun] " << label << " msaa=" << samples << "x motion_px=" << moved << '\n';
            EXPECT_GT(moved, 40u);
        }

        static void AppendFullDraw(TArray<InstanceData>& members)
        {
            // A full draw of in-frustum subpixel cubes ahead of the red grip.
            const auto filler = glm::scale(glm::translate(glm::mat4(1), glm::vec3(0, 5, 0)), glm::vec3(0.001f));
            for (u32 i = 0; i < CommandBucketConfig::kMaxDispatchableMeshInstances; ++i)
                members.Add(MakeRopeInstance(static_cast<u64>(members.Num()) + 1, filler, glm::vec4(1)));
        }

        void CheckSingleMemberTail()
        {
            auto& batch = m_Owner.GetComponent<InstancedMeshComponent>();
            auto& members = batch.Instances;
            AppendFullDraw(members);
            // Only the first member beyond the dispatch limit is red. Give it
            // a distinct pose so reusing the first packet's link also fails.
            const u64 id = static_cast<u64>(members.Num()) + 1;
            const auto pose = glm::scale(m_Path.Grip(kTravel), glm::vec3(0.55f));
            members.Add(MakeRopeInstance(id, pose, glm::vec4(1, 0.01f, 0.01f, 1)));
            ASSERT_EQ(members.Num(), static_cast<i32>(CommandBucketConfig::kMaxDispatchableMeshInstances) + 1);
            batch.InvalidateMergedCache();
            const auto camera = ConfigureCamera(RenderingPath::Forward, kSide, {});
            Frame pixels;
            ASSERT_NO_FATAL_FAILURE(Capture(camera, pixels));
            Save(pixels, TestRenderBackend::EvidenceName("LiftLinkedTail"));
            const glm::vec4 clip = camera.GetViewProjection() * pose[3];
            EXPECT_NEAR(Marker(pixels).x, 0.5 * (1.0 + static_cast<f64>(clip.x) / clip.w) * kWidth, 2.0);
        }

      private:
        Entity m_Owner;
        RopePath m_Path;
        TArray<InstanceData> m_Strands;
    };

    TEST_F(LiftVisualEvidence, LinkedDrawRendersSingleMemberTail)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        CheckSingleMemberTail();
    }

    TEST_F(LiftVisualEvidence, Forward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Sweep(RenderingPath::Forward);
    }

    TEST_F(LiftVisualEvidence, ForwardPlus)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Sweep(RenderingPath::ForwardPlus);
    }

    TEST_F(LiftVisualEvidence, Deferred)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        Sweep(RenderingPath::Deferred);
    }
} // namespace OloEngine::Tests
