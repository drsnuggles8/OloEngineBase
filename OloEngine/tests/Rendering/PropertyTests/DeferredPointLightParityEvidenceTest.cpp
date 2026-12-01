// OLO_TEST_LAYER: integration
// =============================================================================
// DeferredPointLightParityEvidenceTest.cpp — issue #1457, the frame-level half.
//
// Forward walks the light array; Forward+ and Deferred take point lights from
// the clustered tiles. #1457 measured Deferred shading DDGITest's red point
// light differently from Forward in the live editor. These tests render the
// real pipeline on all three paths and diff the frames:
//
//   * one unshadowed point light, three camera angles, 1024x683;
//   * a shadowed multi-light scene at 1920x1080 (a second tile count);
//   * Deferred with a non-native upscale, and with G-Buffer MSAA;
//   * DDGITest.olo itself, the issue's scene, red light only. Its one
//     over-tolerance pixel (#1874) was the G-Buffer normal: RGBA16F rounded the
//     octahedral pair toward zero, and the pixel sits where the red light and
//     the view both graze (N.L 0.0006, N.V 0.0035), so 0.02 degrees was half the
//     light. include/GBufferNormalEncode.glsl now rounds to the nearest half;
//   * a flat normal-map decal leaves the G-Buffer normal under it alone;
//   * the ATTRIBUTION: with GTAO on, Forward darkens the point light and
//     Deferred does not — the declared approximation #1452, which is what the
//     live measurement in #1457 was seeing. Nothing else differs.
//
// The camera is a scene CameraComponent, not the editor camera, so the editor
// grid — which Forward composites and Deferred writes through the G-Buffer — is
// not in the frame. Its near/far are DDGITest's (0.01 / 1000), the widest
// depth range the Deferred position reconstruction sees in a shipped scene.
//
// Every capture writes DeferredPointLightParity_<Backend>_<Path>_<Case>.png and
// a Forward-vs-path |delta| x 8 heatmap under OloEditor/assets/tests/visual/.
// The DDGITest and decal cases also run in the --olo-rhi=vulkan process; the
// other fixtures need a GL 4.6 context and skip without one.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#ifndef OLO_TEST_EDITOR_ROOT
#error "OLO_TEST_EDITOR_ROOT must be defined by the test target's CMake — see OloEngine/tests/CMakeLists.txt"
#endif

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr f32 kCaptureTime = 4.0f;
        constexpr u32 kFramesPerCapture = 6;

        // Any channel of any pixel further apart than this is a difference.
        // The headless paths agree to 1 level where they agree at all.
        constexpr u32 kTolerance = 2;

        struct ScopedMockTime
        {
            explicit ScopedMockTime(f32 t)
            {
                Time::SetMockTime(t);
            }
            ~ScopedMockTime()
            {
                Time::ClearMockTime();
            }
        };

        struct Frame
        {
            std::vector<u8> Rgba; // rows top-down
            u32 Width = 0;
            u32 Height = 0;
        };

        struct FrameDiff
        {
            u64 Compared = 0;
            u64 OverTolerance = 0;
            u64 BBrighter = 0; // pixels where B is brighter than A by more than the tolerance
            u32 MaxAbs = 0;
            f64 MeanA = 0.0;
            f64 MeanB = 0.0;
        };

        [[nodiscard]] u32 ChannelDelta(const Frame& a, const Frame& b, sizet i, int c)
        {
            return static_cast<u32>(std::abs(static_cast<int>(a.Rgba[i + c]) - static_cast<int>(b.Rgba[i + c])));
        }

        // A pixel whose 3x3 neighbourhood is flat in a frame is an interior: no
        // silhouette, where MSAA legitimately changes the answer.
        [[nodiscard]] bool IsInterior(const Frame& f, u32 x, u32 y)
        {
            for (int c = 0; c < 3; ++c)
            {
                int lo = 255;
                int hi = 0;
                for (int dy = -1; dy <= 1; ++dy)
                {
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const sizet n = ((static_cast<sizet>(y) + dy) * f.Width + (static_cast<sizet>(x) + dx)) * 4u + c;
                        lo = std::min(lo, static_cast<int>(f.Rgba[n]));
                        hi = std::max(hi, static_cast<int>(f.Rgba[n]));
                    }
                }
                if (hi - lo > 6)
                    return false;
            }
            return true;
        }

        [[nodiscard]] FrameDiff Diff(const Frame& a, const Frame& b, bool interiorOnly = false)
        {
            FrameDiff d;
            if (a.Rgba.size() != b.Rgba.size() || a.Width != b.Width)
            {
                ADD_FAILURE() << "frames of different size";
                return d;
            }
            for (u32 y = 1; y + 1 < a.Height; ++y)
            {
                for (u32 x = 1; x + 1 < a.Width; ++x)
                {
                    if (interiorOnly && (!IsInterior(a, x, y) || !IsInterior(b, x, y)))
                        continue;
                    const sizet i = (static_cast<sizet>(y) * a.Width + x) * 4u;
                    u32 worst = 0;
                    int signedSum = 0;
                    for (int c = 0; c < 3; ++c)
                    {
                        worst = std::max(worst, ChannelDelta(a, b, i, c));
                        signedSum += static_cast<int>(b.Rgba[i + c]) - static_cast<int>(a.Rgba[i + c]);
                        d.MeanA += a.Rgba[i + c];
                        d.MeanB += b.Rgba[i + c];
                    }
                    d.MaxAbs = std::max(d.MaxAbs, worst);
                    d.OverTolerance += (worst > kTolerance) ? 1u : 0u;
                    d.BBrighter += (worst > kTolerance && signedSum > 0) ? 1u : 0u;
                    ++d.Compared;
                }
            }
            if (d.Compared > 0)
            {
                d.MeanA /= static_cast<f64>(d.Compared * 3u);
                d.MeanB /= static_cast<f64>(d.Compared * 3u);
            }
            return d;
        }

        void WritePng(const std::string& name, const std::vector<u8>& rgba, u32 width, u32 height)
        {
            const fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            ASSERT_FALSE(ec) << "cannot create " << dir.generic_string();
            const std::string path = (dir / (name + ".png")).string();
            ASSERT_NE(::stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4, rgba.data(),
                                       static_cast<int>(width * 4u)),
                      0)
                << "stbi_write_png failed for " << path;
        }

        // |a - b| x 8 per channel, so a 2-level difference reads as 16.
        void WriteHeatmap(const std::string& name, const Frame& a, const Frame& b)
        {
            std::vector<u8> out(a.Rgba.size(), 255u);
            for (sizet i = 0; i + 3 < a.Rgba.size() && i + 3 < b.Rgba.size(); i += 4)
            {
                for (int c = 0; c < 3; ++c)
                    out[i + c] = static_cast<u8>(std::min(static_cast<int>(ChannelDelta(a, b, i, c)) * 8, 255));
            }
            WritePng(name, out, a.Width, a.Height);
        }

        void Report(const char* what, const FrameDiff& d)
        {
            std::printf("[#1457] %-44s compared %8llu | over %u: %7llu (B brighter %7llu) | max %3u | mean %.2f -> %.2f\n",
                        what, static_cast<unsigned long long>(d.Compared), kTolerance,
                        static_cast<unsigned long long>(d.OverTolerance), static_cast<unsigned long long>(d.BBrighter),
                        d.MaxAbs, d.MeanA, d.MeanB);
        }

        struct Pose
        {
            const char* Name;
            glm::vec3 Position;
            glm::vec3 Rotation; // pitch, yaw, roll (radians)
        };

        constexpr Pose kFront{ "Front", { 0.0f, 2.6f, 6.0f }, { -0.30f, 0.0f, 0.0f } };
        constexpr Pose kLeft{ "Left", { -4.5f, 2.0f, 4.0f }, { -0.20f, -0.75f, 0.0f } };
        constexpr Pose kLow{ "Low", { 1.5f, 0.6f, 3.5f }, { 0.05f, 0.25f, 0.0f } };
    } // namespace

    class DeferredPointLightParityTest : public RendererAttachedTest
    {
      protected:
        static constexpr u32 kWidth = 1024;
        static constexpr u32 kHeight = 683;

        Entity AddMesh(const char* name, MeshPrimitive primitive, const glm::vec3& position, const glm::vec3& scale,
                       const glm::vec3& albedo, f32 roughness)
        {
            Scene& scene = GetScene();
            Entity e = scene.CreateEntity(name);
            auto& tc = e.GetComponent<TransformComponent>();
            tc.Translation = position;
            tc.Scale = scale;
            auto& mc = e.AddComponent<MeshComponent>();
            mc.m_Primitive = primitive;
            Ref<Mesh> mesh = (primitive == MeshPrimitive::Sphere)  ? MeshPrimitives::CreateSphere()
                             : (primitive == MeshPrimitive::Plane) ? MeshPrimitives::CreatePlane()
                                                                   : MeshPrimitives::CreateCube();
            if (mesh)
                mc.m_MeshSource = mesh->GetMeshSource();
            auto& mat = e.AddComponent<MaterialComponent>();
            mat.m_Material.SetBaseColorFactor(glm::vec4(albedo, 1.0f));
            mat.m_Material.SetMetallicFactor(0.0f);
            mat.m_Material.SetRoughnessFactor(roughness);
            return e;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            Scene& scene = GetScene();

            // Screen-space AO off unless a case turns it on: Forward applies it to
            // the composed colour and Deferred to the ambient term (#1452), so an
            // AO inherited from an earlier test would be measured as a path gap.
            // Set here, not in UsePath, so the GTAO case's own setting survives.
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.GTAOEnabled = false;
            pp.SSAOEnabled = false;

            AddMesh("Floor", MeshPrimitive::Plane, { 0.0f, 0.0f, 0.0f }, { 20.0f, 1.0f, 20.0f }, glm::vec3(0.75f), 0.7f);
            AddMesh("Wall", MeshPrimitive::Cube, { 0.0f, 2.5f, -3.0f }, { 12.0f, 5.0f, 0.4f }, glm::vec3(0.75f), 0.5f);
            AddMesh("Box", MeshPrimitive::Cube, { 1.6f, 0.6f, -0.8f }, { 1.2f, 1.2f, 1.2f }, { 0.6f, 0.7f, 0.8f }, 0.35f);
            AddMesh("Ball", MeshPrimitive::Sphere, { -2.2f, 0.7f, 0.2f }, glm::vec3(1.4f), { 0.8f, 0.8f, 0.8f }, 0.25f);

            m_Camera = scene.CreateEntity("Camera");
            auto& cam = m_Camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            cam.Camera.SetPerspectiveNearClip(0.01f);
            cam.Camera.SetPerspectiveFarClip(1000.0f);
            cam.Camera.SetViewportSize(kWidth, kHeight);

            m_Red = scene.CreateEntity("RedPoint");
            m_Red.GetComponent<TransformComponent>().Translation = { -0.8f, 1.4f, -1.2f };
            auto& pl = m_Red.AddComponent<PointLightComponent>();
            pl.m_Color = { 1.0f, 0.25f, 0.2f };
            pl.m_Intensity = 12.0f;
            pl.m_Range = 9.0f;
            pl.m_Attenuation = 1.0f; // DDGITest's red light
            pl.m_CastShadows = false;
        }

        // Four more local lights, every one of them shadowed, plus the red one
        // shadowed too. Five lights stay under the Forward auto-switch threshold
        // (8), so Forward really walks the light array.
        void AddShadowedLights()
        {
            Scene& scene = GetScene();
            m_Red.GetComponent<PointLightComponent>().m_CastShadows = true;
            const struct
            {
                const char* Name;
                glm::vec3 Position;
                glm::vec3 Color;
                f32 Intensity;
                f32 Range;
            } points[] = {
                { "BluePoint", { 3.0f, 2.0f, 0.5f }, { 0.2f, 0.4f, 1.0f }, 10.0f, 7.0f },
                { "WarmPoint", { 0.5f, 3.5f, 2.0f }, { 1.0f, 0.8f, 0.5f }, 6.0f, 12.0f },
                { "GreenPoint", { -3.5f, 0.8f, 1.5f }, { 0.3f, 1.0f, 0.3f }, 5.0f, 5.0f },
            };
            for (const auto& p : points)
            {
                Entity e = scene.CreateEntity(p.Name);
                e.GetComponent<TransformComponent>().Translation = p.Position;
                auto& pl = e.AddComponent<PointLightComponent>();
                pl.m_Color = p.Color;
                pl.m_Intensity = p.Intensity;
                pl.m_Range = p.Range;
                pl.m_CastShadows = true;
            }
            Entity spot = scene.CreateEntity("Spot");
            spot.GetComponent<TransformComponent>().Translation = { 2.0f, 4.0f, 3.0f };
            auto& sl = spot.AddComponent<SpotLightComponent>();
            sl.m_Direction = glm::normalize(glm::vec3(-0.4f, -1.0f, -0.6f));
            sl.m_Color = { 1.0f, 1.0f, 0.9f };
            sl.m_Intensity = 20.0f;
            sl.m_Range = 12.0f;
            sl.m_CastShadows = true;
        }

        void UsePath(RenderingPath path)
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.BloomEnabled = false;
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
        }

        void SetPose(const Pose& pose)
        {
            auto& tc = m_Camera.GetComponent<TransformComponent>();
            tc.Translation = pose.Position;
            tc.SetRotationEuler(pose.Rotation);
        }

        Frame Capture(const std::string& name)
        {
            Frame f;
            RunFrames(kFramesPerCapture);
            std::vector<u8> bottomUp;
            if (!ReadbackComposite(bottomUp, f.Width, f.Height))
            {
                ADD_FAILURE() << "composite readback unavailable for " << name;
                return f;
            }
            f.Rgba.resize(bottomUp.size());
            const sizet rowBytes = static_cast<sizet>(f.Width) * 4u;
            for (u32 y = 0; y < f.Height; ++y)
                std::memcpy(f.Rgba.data() + y * rowBytes, bottomUp.data() + (f.Height - 1u - y) * rowBytes, rowBytes);
            WritePng(name, f.Rgba, f.Width, f.Height);
            return f;
        }

        struct PathFrames
        {
            Frame Forward;
            Frame ForwardPlus;
            Frame Deferred;
        };

        PathFrames CaptureAllPaths(const std::string& tag)
        {
            PathFrames frames;
            UsePath(RenderingPath::Forward);
            frames.Forward = Capture("DeferredPointLightParity_GL_Forward_" + tag);
            UsePath(RenderingPath::ForwardPlus);
            frames.ForwardPlus = Capture("DeferredPointLightParity_GL_ForwardPlus_" + tag);
            UsePath(RenderingPath::Deferred);
            frames.Deferred = Capture("DeferredPointLightParity_GL_Deferred_" + tag);
            WriteHeatmap("DeferredPointLightParity_DiffForwardPlus_" + tag, frames.Forward, frames.ForwardPlus);
            WriteHeatmap("DeferredPointLightParity_DiffDeferred_" + tag, frames.Forward, frames.Deferred);
            return frames;
        }

        // Forward+ within kTolerance of Forward everywhere; Deferred everywhere
        // but a sliver — and a lit frame, so the agreement is not two black
        // images agreeing.
        //
        // THE DEFERRED SLIVER. Deferred shades a position it RECONSTRUCTS from
        // depth (sub-millimetre off) and a normal stored as two 16-bit floats.
        // Both are invisible in a smooth gradient and flip a pixel only where
        // the answer is steep or discontinuous: a shadow boundary, where one
        // PCF tap changes side (265 of 2.07M at 1080p, in short runs along the
        // sphere's contact shadow), and a pixel where the light or the view
        // grazes the surface. The stored normal used to round toward zero,
        // which was most of the grazing pixels: rounding it to the nearest half
        // (#1874) took Single_Front from 19 to 2, the upscaled frame from 25 to
        // 1 and the GTAO frame from 20 to 1. The defects this test exists for
        // were 0.3-46 % of the frame, so 0.02 % separates the two by three
        // orders of magnitude.
        void ExpectPathsAgree(const std::string& tag, const PathFrames& frames, bool interiorOnly = false)
        {
            const FrameDiff plus = Diff(frames.Forward, frames.ForwardPlus, interiorOnly);
            const FrameDiff deferred = Diff(frames.Forward, frames.Deferred, interiorOnly);
            Report((tag + " Forward vs Forward+").c_str(), plus);
            Report((tag + " Forward vs Deferred").c_str(), deferred);

            EXPECT_GT(plus.MeanA, 10.0) << tag << ": the Forward frame is (near-)black";
            EXPECT_GT(deferred.Compared, 100000u) << tag << ": too few pixels compared";
            EXPECT_EQ(plus.OverTolerance, 0u) << tag << ": Forward+ differs from Forward on " << plus.OverTolerance
                                              << " pixels (max " << plus.MaxAbs << ")";
            EXPECT_LE(deferred.OverTolerance, deferred.Compared / 5000u)
                << tag << ": Deferred differs from Forward on " << deferred.OverTolerance << " of " << deferred.Compared
                << " pixels (max " << deferred.MaxAbs << ", " << deferred.BBrighter
                << " of them brighter on Deferred) — more than position reconstruction explains; see "
                << "DeferredPointLightParity_DiffDeferred_" << tag << ".png (issue #1457)";
        }

        Entity m_Camera;
        Entity m_Red;
    };

    TEST_F(DeferredPointLightParityTest, OneUnshadowedPointLightMatchesForwardFromThreeAngles)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        for (const Pose& pose : { kFront, kLeft, kLow })
        {
            SetPose(pose);
            const PathFrames frames = CaptureAllPaths(std::string("Single_") + pose.Name);
            ASSERT_FALSE(HasFatalFailure());
            ExpectPathsAgree(std::string("Single_") + pose.Name, frames);
        }
    }

    TEST_F(DeferredPointLightParityTest, ShadowedMultiLightSceneMatchesForwardAt1080p)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        AddShadowedLights();
        ResizeRenderTarget(1920, 1080);
        m_Camera.GetComponent<CameraComponent>().Camera.SetViewportSize(1920, 1080);

        for (const Pose& pose : { kFront, kLeft })
        {
            SetPose(pose);
            const PathFrames frames = CaptureAllPaths(std::string("MultiShadowed1080p_") + pose.Name);
            ASSERT_FALSE(HasFatalFailure());
            ExpectPathsAgree(std::string("MultiShadowed1080p_") + pose.Name, frames);
        }
    }

    // The tiles are built at RENDER resolution; an upscale makes that differ
    // from the display resolution the composite is read at.
    TEST_F(DeferredPointLightParityTest, UpscaledRenderMatchesForward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        Renderer3D::GetPostProcessSettings().Upscale = UpscaleMode::Quality;
        SetPose(kFront);
        const PathFrames frames = CaptureAllPaths("UpscaleQuality_Front");
        ASSERT_FALSE(HasFatalFailure());
        ExpectPathsAgree("UpscaleQuality_Front", frames);
    }

    // MSAA exists on the Deferred path only (the G-Buffer's sample count;
    // DeferredLighting_MSAA shades per sample through the same tile evaluator).
    // Silhouettes legitimately differ from the aliased Forward frame, so this
    // compares the flat interiors, where the light's shading lives.
    TEST_F(DeferredPointLightParityTest, DeferredMSAAMatchesForwardOnInteriors)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);

        Renderer3D::GetRendererSettings().Deferred.MSAASampleCount = 4;
        Renderer3D::GetRendererSettings().Deferred.PerSampleLighting = true;
        SetPose(kFront);
        const PathFrames frames = CaptureAllPaths("DeferredMSAA4_Front");
        ASSERT_FALSE(HasFatalFailure());
        ExpectPathsAgree("DeferredMSAA4_Front", frames, /*interiorOnly=*/true);
    }

    // THE ATTRIBUTION of what #1457 measured live, now closed. The editor runs
    // GTAO; Forward used to multiply the COMPOSED colour by it
    // (PostProcess_SSAOApply) while Deferred multiplied the ambient term alone,
    // so with the point light on Forward was darker wherever AO < 1. Since
    // #1452 every path applies it to the ambient term (lighting-signal-contract.md),
    // so the paths must agree with the light off AND on.
    TEST_F(DeferredPointLightParityTest, ScreenSpaceAOLeavesTheDirectLightAlikeOnEveryPath)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        SetPose(kFront);

        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.ActiveAOTechnique = AOTechnique::GTAO;
        pp.GTAOEnabled = true;
        Renderer3D::ApplyRendererSettings();

        auto& red = m_Red.GetComponent<PointLightComponent>();
        const f32 intensity = red.m_Intensity;
        red.m_Intensity = 0.0f;
        const PathFrames dark = CaptureAllPaths("GTAO_LightOff_Front");
        ASSERT_FALSE(HasFatalFailure());
        red.m_Intensity = intensity;
        const PathFrames lit = CaptureAllPaths("GTAO_LightOn_Front");
        ASSERT_FALSE(HasFatalFailure());

        const FrameDiff darkDiff = Diff(dark.Forward, dark.Deferred);
        const FrameDiff litDiff = Diff(lit.Forward, lit.Deferred);
        const FrameDiff lightRan = Diff(dark.Forward, lit.Forward);
        Report("GTAO, light off: Forward vs Deferred", darkDiff);
        Report("GTAO, light on:  Forward vs Deferred", litDiff);

        // Positive control: the light reaches the frame, so agreement below is
        // agreement about lit pixels.
        EXPECT_GT(lightRan.OverTolerance, 10000u) << "the point light does not reach the frame";
        EXPECT_EQ(darkDiff.OverTolerance, 0u) << "with no direct light the two paths' AO already differs";
        // The suite's Deferred budget (ExpectPathsAgree): position reconstruction
        // leaves a handful of pixels one or two levels over tolerance. AO on the
        // direct light moved over 1000 before #1452.
        EXPECT_LE(litDiff.OverTolerance, litDiff.Compared / 5000u)
            << "with the point light on, Forward and Deferred differ on " << litDiff.OverTolerance
            << " pixels (" << litDiff.BBrighter << " brighter on Deferred): screen-space AO is reaching the direct "
            << "light on one path again (#1452).";
    }

    // A normal-map decal writes G-Buffer RT1, which every reader decodes as a
    // WORLD-space octahedral pair in [-1, 1] (OctDecodeGB). Decal_GBuffer_Normal
    // wrote a VIEW-space pair remapped to [0, 1], so the lighting pass read a
    // normal in the wrong space and range wherever a normal decal landed (found
    // on #1874): a flat decal turned the floor's normal by up to 39 degrees.
    // Oracle: the same RT1 without the decal. A flat normal map (128, 128, 255)
    // must leave the floor's normal where it was, give or take the 0.3 degrees
    // that 128/255 is off 0.5 and the decal's own surface normal, which it
    // rebuilds from screen-space derivatives of a depth-reconstructed position:
    // that is noisy to about a degree where the floor recedes (measured worst
    // 1.13 degrees). The bound of 3 degrees keeps the defect 13x past it.
    // The decal cases run in both processes: the shader fixes are the same on
    // OpenGL and on Vulkan, and RT1 is read back by RHI handle.
    class DeferredNormalDecalTest : public DeferredPointLightParityTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        struct Normals
        {
            std::vector<f32> Rgba;
            u32 Width = 0;
            u32 Height = 0;
        };

        // RT1 (oct normal, roughness, AO) by default; RT2 is the emissive target.
        Normals CaptureNormals(u32 attachment = 1)
        {
            Normals out;
            RunFrames(kFramesPerCapture);
            auto gbuffer = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::GBufferResolved);
            EXPECT_TRUE(gbuffer) << "no resolved G-Buffer on the Deferred path";
            if (!gbuffer)
                return out;
            out.Width = gbuffer->GetSpecification().Width;
            out.Height = gbuffer->GetSpecification().Height;
            ReadbackRgbaFloat(gbuffer->GetColorAttachmentHandle(attachment), out.Width, out.Height, out.Rgba);
            return out;
        }

        // RT0 (albedo, metallic), RGBA8.
        void CaptureAlbedo(std::vector<u8>& out)
        {
            RunFrames(kFramesPerCapture);
            auto gbuffer = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::GBufferResolved);
            EXPECT_TRUE(gbuffer) << "no resolved G-Buffer on the Deferred path";
            if (!gbuffer)
                return;
            ReadbackRgba8(gbuffer->GetColorAttachmentHandle(0), gbuffer->GetSpecification().Width,
                          gbuffer->GetSpecification().Height, out);
        }

        // A decal of one mode, with no texture, over the floor patch every
        // test here uses.
        Entity AddDecal(const char* name, DecalMode mode)
        {
            Entity decal = GetScene().CreateEntity(name);
            decal.GetComponent<TransformComponent>().Translation = { 0.5f, 0.0f, 1.5f };
            auto& dc = decal.AddComponent<DecalComponent>();
            dc.m_Mode = mode;
            dc.m_Size = { 2.0f, 1.0f, 2.0f };
            dc.m_FadeDistance = 0.05f;
            return decal;
        }

        // A 1x1 linear normal map holding one tangent-space normal.
        Entity AddNormalDecal(const char* name, u8 r, u8 g, u8 b)
        {
            TextureSpecification spec;
            spec.Width = 1;
            spec.Height = 1;
            spec.Format = ImageFormat::RGBA8;
            spec.SRGB = false;
            spec.GenerateMips = false;
            Ref<Texture2D> map = Texture2D::Create(spec);
            EXPECT_TRUE(map);
            u8 texel[4] = { r, g, b, 255 };
            if (map)
                map->SetData(texel, 4);
            Entity decal = AddDecal(name, DecalMode::Normal);
            decal.GetComponent<DecalComponent>().m_NormalTexture = map;
            return decal;
        }

        [[nodiscard]] static glm::vec3 Decode(const Normals& n, sizet pixel)
        {
            const f32 x = n.Rgba[pixel * 4u];
            const f32 y = n.Rgba[pixel * 4u + 1u];
            glm::vec3 v(x, y, 1.0f - std::abs(x) - std::abs(y));
            if (v.z < 0.0f)
                v = glm::vec3((1.0f - std::abs(v.y)) * (v.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::abs(v.x)) * (v.y >= 0.0f ? 1.0f : -1.0f),
                              v.z);
            return glm::normalize(v);
        }

        // A non-finite normal (the NaN the decal frame once wrote) is as wrong as
        // a normal can be: 180 degrees. A NaN angle would fail every comparison
        // these tests make, counting as neither close nor turned.
        [[nodiscard]] static f32 Degrees(const glm::vec3& a, const glm::vec3& b)
        {
            if (!Math::IsFinite(a) || !Math::IsFinite(b))
                return 180.0f;
            return glm::degrees(std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f)));
        }

        // The decal rebuilds the receiving surface's normal from screen-space
        // derivatives of a depth-reconstructed position, which is noisy to
        // about a degree where the floor recedes (measured worst 1.13). The
        // defects these tests exist for were 39 to 180 degrees.
        static constexpr f32 kBoundDegrees = 3.0f;
    };

    TEST_F(DeferredNormalDecalTest, AFlatNormalDecalLeavesTheDeferredNormalOfTheSurfaceUnderIt)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        SetPose(kFront);
        UsePath(RenderingPath::Deferred);

        const Normals plain = CaptureNormals();
        ASSERT_FALSE(HasFatalFailure());
        AddNormalDecal("Flat normal decal", 128, 128, 255);
        const Normals decaled = CaptureNormals();
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_EQ(decaled.Rgba.size(), plain.Rgba.size());

        u64 touched = 0;
        u64 turned = 0;
        f32 worstDegrees = 0.0f;
        for (sizet pixel = 0; pixel * 4u + 3u < plain.Rgba.size(); ++pixel)
        {
            const f32 degrees = Degrees(Decode(plain, pixel), Decode(decaled, pixel));
            touched += degrees > 0.05f ? 1u : 0u;
            turned += degrees > kBoundDegrees ? 1u : 0u;
            worstDegrees = std::max(worstDegrees, degrees);
        }
        std::printf("[decal] flat normal decal: %llu px touched, %llu turned past %.0f degrees, worst %.3f degrees\n",
                    static_cast<unsigned long long>(touched), static_cast<unsigned long long>(turned), kBoundDegrees,
                    worstDegrees);
        EXPECT_GT(touched, 5000u) << "the decal must reach the G-Buffer, or this test compares two identical frames";
        EXPECT_EQ(turned, 0u) << "a flat normal decal turned the floor's G-Buffer normal by up to " << worstDegrees
                              << " degrees: Decal_GBuffer_Normal must store what OctDecodeGB reads";
    }

    // A decal with no map of its mode still draws, so it must sample a defined
    // texture: a flat normal for Normal mode; white for RMA and Emissive mode,
    // where the decal's colour then carries roughness, metallic and AO, or the
    // emission, as it carries the tint of an untextured albedo decal. With
    // nothing bound, the slot read zero (a normal pointing into the floor,
    // roughness 0, no emission) or whatever an earlier pass left there.
    TEST_F(DeferredNormalDecalTest, ADecalWithNoMapOfItsModeWritesTheNeutralValue)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        SetPose(kFront);
        UsePath(RenderingPath::Deferred);

        const Normals plain = CaptureNormals();
        const Normals plainEmissive = CaptureNormals(2);
        std::vector<u8> plainAlbedo;
        CaptureAlbedo(plainAlbedo);
        ASSERT_FALSE(HasFatalFailure());

        // One decal at a time, on the same patch. A flat normal leaves the
        // G-Buffer as it was, so the normal decal's draw is proved by the
        // renderer's per-decal fragment query rather than by its output. The
        // query is double-buffered: the frames after arming carry the sample.
        Entity normalDecal = AddDecal("Map-less normal decal", DecalMode::Normal);
        const i32 normalDecalID = static_cast<i32>(static_cast<entt::entity>(normalDecal));
        (void)Renderer3D::ObserveDecalVisibility(normalDecalID);
        const Normals normalDecaled = CaptureNormals();
        const Renderer3D::DecalVisibilityObservation normalDrew = Renderer3D::ObserveDecalVisibility(normalDecalID);
        Renderer3D::StopObservingDecalVisibility();
        ASSERT_FALSE(HasFatalFailure());
        GetScene().DestroyEntity(normalDecal);

        constexpr f32 kRoughness = 0.375f;
        Entity rmaDecal = AddDecal("Map-less RMA decal", DecalMode::RMA);
        rmaDecal.GetComponent<DecalComponent>().m_Color = { kRoughness, 0.0f, 0.75f, 1.0f };
        const Normals rmaDecaled = CaptureNormals();
        ASSERT_FALSE(HasFatalFailure());
        GetScene().DestroyEntity(rmaDecal);

        // An albedo decal with a red map shares TEX_USER_0 with the emissive
        // decal and writes only RT0, so RT2 still holds the emission alone. It
        // leaves a known, non-white texture in the slot from one frame to the
        // next, so an emissive decal that samples the slot without binding it
        // emits red, not its colour (with the fallback removed, every emissive
        // pixel came out red). Its RT0 write is also the decal box's footprint.
        TextureSpecification redSpec;
        redSpec.Width = 1;
        redSpec.Height = 1;
        redSpec.Format = ImageFormat::RGBA8;
        redSpec.SRGB = false;
        redSpec.GenerateMips = false;
        Ref<Texture2D> red = Texture2D::Create(redSpec);
        ASSERT_TRUE(red);
        u8 redTexel[4] = { 255, 0, 0, 255 };
        red->SetData(redTexel, 4);
        Entity albedoDecal = AddDecal("Red albedo decal", DecalMode::Albedo);
        albedoDecal.GetComponent<DecalComponent>().m_AlbedoTexture = red;

        const glm::vec3 emission(0.25f, 0.5f, 1.0f);
        Entity emissiveDecal = AddDecal("Map-less emissive decal", DecalMode::Emissive);
        emissiveDecal.GetComponent<DecalComponent>().m_Color = glm::vec4(emission, 1.0f);
        const Normals emissiveDecaled = CaptureNormals(2);
        std::vector<u8> footprintAlbedo;
        CaptureAlbedo(footprintAlbedo);
        ASSERT_FALSE(HasFatalFailure());
        GetScene().DestroyEntity(emissiveDecal);
        GetScene().DestroyEntity(albedoDecal);

        ASSERT_EQ(normalDecaled.Rgba.size(), plain.Rgba.size());
        ASSERT_EQ(rmaDecaled.Rgba.size(), plain.Rgba.size());
        ASSERT_EQ(emissiveDecaled.Rgba.size(), plainEmissive.Rgba.size());
        ASSERT_EQ(footprintAlbedo.size(), plainAlbedo.size());
        ASSERT_EQ(plainAlbedo.size(), plain.Rgba.size());

        u64 footprint = 0;
        u64 turned = 0;
        f32 worstDegrees = 0.0f;
        u64 rmaWrong = 0;
        f32 worstRoughness = kRoughness;
        u64 emitted = 0;
        u64 emissionWrong = 0;
        for (sizet pixel = 0; pixel * 4u + 3u < plain.Rgba.size(); ++pixel)
        {
            const f32 degrees = Degrees(Decode(plain, pixel), Decode(normalDecaled, pixel));
            turned += degrees > kBoundDegrees ? 1u : 0u;
            worstDegrees = std::max(worstDegrees, degrees);

            // Where the box covers the floor fully, the red decal turned the
            // grey floor's green channel to zero. Its edge-fade rim is left
            // out: there every mode blends toward the floor (green 2 of 255 is
            // a fade above 0.985, a roughness within 0.01 of the decal's).
            const int greenBefore = plainAlbedo[pixel * 4u + 1u];
            const int greenAfter = footprintAlbedo[pixel * 4u + 1u];
            if (greenBefore > 32 && greenAfter <= 2)
            {
                ++footprint;
                const f32 roughness = rmaDecaled.Rgba[pixel * 4u + 2u];
                // A NaN would pass the distance comparison, so it is wrong first.
                if (!std::isfinite(roughness) || std::abs(roughness - kRoughness) > 0.01f)
                {
                    ++rmaWrong;
                    if (std::abs(roughness - kRoughness) > std::abs(worstRoughness - kRoughness))
                        worstRoughness = roughness;
                }
            }

            const glm::vec3 added(emissiveDecaled.Rgba[pixel * 4u] - plainEmissive.Rgba[pixel * 4u],
                                  emissiveDecaled.Rgba[pixel * 4u + 1u] - plainEmissive.Rgba[pixel * 4u + 1u],
                                  emissiveDecaled.Rgba[pixel * 4u + 2u] - plainEmissive.Rgba[pixel * 4u + 2u]);
            if (!Math::IsFinite(added))
            {
                // A NaN would slip past the length test below; it is lit and wrong.
                ++emitted;
                ++emissionWrong;
            }
            else if (glm::length(added) > 1.0e-3f)
            {
                ++emitted;
                // The edge fade scales the emission, so only its direction is
                // the decal's colour everywhere.
                emissionWrong += glm::length(glm::normalize(added) - glm::normalize(emission)) > 0.01f ? 1u : 0u;
            }
        }
        std::printf("[decal] map-less decals over a %llu px footprint: normal decal drew %s, turned %llu px past %.0f degrees "
                    "(worst %.3f); RMA %llu px not at the decal's roughness %.3f (worst %.3f); emissive lit %llu px, %llu "
                    "not in the decal's colour\n",
                    static_cast<unsigned long long>(footprint), normalDrew.FragmentsSurvived ? "fragments" : "nothing",
                    static_cast<unsigned long long>(turned), kBoundDegrees, worstDegrees,
                    static_cast<unsigned long long>(rmaWrong), kRoughness, worstRoughness,
                    static_cast<unsigned long long>(emitted), static_cast<unsigned long long>(emissionWrong));
        EXPECT_GT(footprint, 5000u) << "the red albedo decal must reach the G-Buffer, or the footprint is empty";
        EXPECT_TRUE(normalDrew.HasSample && normalDrew.FragmentResultKnown && normalDrew.FragmentsSurvived)
            << "the map-less normal decal must draw fragments, or its unchanged normals prove nothing";
        EXPECT_EQ(turned, 0u) << "a normal decal with no normal map turned the floor's normal by up to " << worstDegrees
                              << " degrees: the unbound TEX_USER_1 slot was sampled";
        EXPECT_EQ(rmaWrong, 0u) << "an RMA decal with no RMA map wrote roughness " << worstRoughness << " instead of its colour's "
                                << kRoughness << ": the unbound TEX_USER_2 slot was sampled";
        EXPECT_GT(emitted, footprint / 2u) << "an emissive decal with no emissive map emitted nothing: the unbound TEX_USER_0 "
                                              "slot was sampled";
        EXPECT_EQ(emissionWrong, 0u) << "an emissive decal with no emissive map emitted a colour other than its own";
    }

    // The decal's tangent frame is its own: a map that tilts toward +U tilts
    // the floor's normal toward the decal's local +X (world +X here), from any
    // camera. A frame built from the screen's x axis turned the bump with the
    // view. The orthographic camera is the case where the eye is at infinity:
    // the decal orients its rebuilt surface normal along each pixel's own view
    // ray, which also holds there (a divide by the eye's w did not).
    TEST_F(DeferredNormalDecalTest, ATiltedNormalDecalTiltsAlongTheDecalFromEveryCamera)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ScopedMockTime mockTime(kCaptureTime);
        UsePath(RenderingPath::Deferred);
        // (218, 128, 218) is (0.71, 0.00, 0.71) in tangent space: 45 degrees
        // toward +U. On the floor (U = +X, V = +Z, N = +Y) that is world
        // (0.707, 0.707, 0.004).
        const glm::vec3 expected = glm::normalize(glm::vec3(218.0f / 255.0f * 2.0f - 1.0f, 218.0f / 255.0f * 2.0f - 1.0f,
                                                            128.0f / 255.0f * 2.0f - 1.0f));

        struct View
        {
            const char* Name;
            Pose CameraPose;
            bool Orthographic;
        };
        for (const View& view : { View{ "front", kFront, false }, View{ "left", kLeft, false }, View{ "front ortho", kFront, true } })
        {
            SCOPED_TRACE(view.Name);
            auto& camera = m_Camera.GetComponent<CameraComponent>().Camera;
            if (view.Orthographic)
            {
                // Near and far bracket the scene: the default -1..1 would clip the floor.
                camera.SetOrthographic(12.0f, 0.01f, 100.0f);
                camera.SetProjectionType(SceneCamera::ProjectionType::Orthographic);
            }
            else
            {
                camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);
            }
            SetPose(view.CameraPose);

            const Normals plain = CaptureNormals();
            ASSERT_FALSE(HasFatalFailure());
            Entity decal = AddNormalDecal("Tilted normal decal", 218, 128, 218);
            const Normals decaled = CaptureNormals();
            GetScene().DestroyEntity(decal);
            ASSERT_FALSE(HasFatalFailure());
            ASSERT_EQ(decaled.Rgba.size(), plain.Rgba.size());

            u64 tilted = 0;
            u64 wrong = 0;
            f32 worstDegrees = 0.0f;
            for (sizet pixel = 0; pixel * 4u + 3u < plain.Rgba.size(); ++pixel)
            {
                const glm::vec3 before = Decode(plain, pixel);
                const glm::vec3 after = Decode(decaled, pixel);
                if (Degrees(before, after) < 20.0f)
                    continue; // not under the decal: the tilt is 45 degrees
                ++tilted;
                // A non-finite surface normal under the decal is wrong too,
                // even where the decal's own output happens to be right.
                const f32 degrees = Math::IsFinite(before) ? Degrees(after, expected) : 180.0f;
                wrong += degrees > kBoundDegrees ? 1u : 0u;
                worstDegrees = std::max(worstDegrees, degrees);
            }
            std::printf("[decal] tilted normal decal, %s: %llu px tilted, %llu off the decal's +U by more than %.0f degrees, worst %.3f\n",
                        view.Name, static_cast<unsigned long long>(tilted), static_cast<unsigned long long>(wrong), kBoundDegrees,
                        worstDegrees);
            EXPECT_GT(tilted, 2000u) << "the decal must reach the G-Buffer";
            EXPECT_EQ(wrong, 0u) << "the tilt must follow the decal's own axes, worst " << worstDegrees << " degrees";
        }
    }

    // The issue's own scene: DDGITest.olo, red point light only, unshadowed,
    // probe volume at 0, through the scene's runtime camera.
    class DeferredPointLightParitySceneTest : public RendererAttachedTest
    {
      protected:
        // Readback by RHI handle and backend-named evidence, so the parity
        // cells exist on Vulkan too (issue #1874).
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        static constexpr u32 kWidth = 1024;
        static constexpr u32 kHeight = 683;

        void BuildScene() override
        {
            const fs::path scenePath = fs::path{ OLO_TEST_EDITOR_ROOT } / "SandboxProject/Assets/Scenes/DDGITest.olo";
            SceneSerializer serializer(GetSceneRef());
            ASSERT_TRUE(serializer.Deserialize(scenePath)) << scenePath.string();
            EnableRendering(kWidth, kHeight);

            Scene& scene = GetScene();
            for (auto e : scene.GetAllEntitiesWith<DirectionalLightComponent>())
                Entity{ e, &scene }.GetComponent<DirectionalLightComponent>().m_Intensity = 0.0f;
            for (auto e : scene.GetAllEntitiesWith<PointLightComponent>())
                Entity{ e, &scene }.GetComponent<PointLightComponent>().m_CastShadows = false;
            for (auto e : scene.GetAllEntitiesWith<LightProbeVolumeComponent>())
            {
                auto& volume = Entity{ e, &scene }.GetComponent<LightProbeVolumeComponent>();
                volume.m_Intensity = 0.0f;
                volume.m_Dirty = true;
            }
        }

        Frame Capture(RenderingPath path, const std::string& name)
        {
            Renderer3D::GetRendererSettings().Path = path;
            Renderer3D::ApplyRendererSettings();
            // The scene file's post-process block is not applied headlessly, so
            // pin everything the two paths apply differently (the guide's rule 1).
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.BloomEnabled = false;
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            pp.GTAOEnabled = false;
            pp.SSAOEnabled = false;
            Frame f;
            RunFrames(kFramesPerCapture);
            std::vector<u8> bottomUp;
            if (!ReadbackComposite(bottomUp, f.Width, f.Height))
            {
                ADD_FAILURE() << "composite readback unavailable for " << name;
                return f;
            }
            f.Rgba.resize(bottomUp.size());
            const sizet rowBytes = static_cast<sizet>(f.Width) * 4u;
            for (u32 y = 0; y < f.Height; ++y)
                std::memcpy(f.Rgba.data() + y * rowBytes, bottomUp.data() + (f.Height - 1u - y) * rowBytes, rowBytes);
            WritePng(name, f.Rgba, f.Width, f.Height);
            return f;
        }
    };

    TEST_F(DeferredPointLightParitySceneTest, DDGITestRedPointLightMatchesForward)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        ASSERT_FALSE(HasFatalFailure()) << "DDGITest.olo did not load in BuildScene";
        ScopedMockTime mockTime(kCaptureTime);

        const std::string evidence = TestRenderBackend::EvidenceName("DeferredPointLightParity");
        const Frame forward = Capture(RenderingPath::Forward, evidence + "Forward_DDGITest");
        const Frame forwardPlus = Capture(RenderingPath::ForwardPlus, evidence + "ForwardPlus_DDGITest");
        const Frame deferred = Capture(RenderingPath::Deferred, evidence + "Deferred_DDGITest");
        ASSERT_FALSE(HasFatalFailure());
        WriteHeatmap(evidence + "DiffDeferred_DDGITest", forward, deferred);

        const FrameDiff plus = Diff(forward, forwardPlus);
        const FrameDiff def = Diff(forward, deferred);
        Report("DDGITest Forward vs Forward+", plus);
        Report("DDGITest Forward vs Deferred", def);
        EXPECT_GT(def.MeanA, 10.0) << "the DDGITest frame is (near-)black";
        EXPECT_EQ(plus.OverTolerance, 0u) << "Forward+ differs from Forward on DDGITest's red light";
        EXPECT_EQ(def.OverTolerance, 0u) << "Deferred differs from Forward on DDGITest's red light (issue #1457)";
    }
} // namespace OloEngine::Tests
