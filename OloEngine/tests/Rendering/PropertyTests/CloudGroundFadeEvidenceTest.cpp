// OLO_TEST_LAYER: L8
// =============================================================================
// CloudGroundFadeEvidenceTest.cpp — PostProcessSettings::CloudGroundFade keeps
// the ground visible for a camera above the clouds (issue #2151).
//
// An overcast deck lies between the camera and the ground, whose edge leaves open
// sky in the frame. Per rendering path, on the backend of the process:
//   1. Above the deck, fade 0 hides the ground and fade 1 shows it as a frame
//      without clouds does, while the clouds beyond the ground's edge stay.
//   2. From below the deck the fade changes nothing beyond the march's own
//      frame-to-frame noise.
//   3. A climb through the deck's base with the fade on neither hides the ground
//      nor changes it in one step.
//   4. A cut from below to above the deck shows the settled ground at once: the
//      fade leaves nothing in the temporal history.
//   5. The deck looks the same drawn camera-relative or not. The cloud shaders
//      once added the render origin to positions that were already absolute, so a
//      camera more than half a grid cell (512 m) from the origin marched skewed
//      rays and stopped in front of the deck.
//   6. Rendered at half resolution and upscaled, the fade still follows the
//      ground's outline: the composite reads the reconstructed depth there.
//
// Evidence: OloEditor/assets/tests/visual/CloudGroundFade_<Backend>_<Path>_<view>.png
// (git-ignored). Runs in the --olo-rhi=vulkan process too.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <glm/glm.hpp>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kSize = 128; // small: this also runs on software Vulkan in CI
        constexpr f32 kDeckBase = 1500.0f;
        constexpr f32 kDeckTop = 2500.0f;
        constexpr f32 kAbove = 4000.0f;
        constexpr f32 kBelow = 1300.0f;
        constexpr u32 kSettleFrames = 8;

        [[nodiscard]] const char* PathName(RenderingPath path)
        {
            switch (path)
            {
                case RenderingPath::Forward:
                    return "Forward";
                case RenderingPath::ForwardPlus:
                    return "ForwardPlus";
                case RenderingPath::Deferred:
                    return "Deferred";
                default:
                    return "Other";
            }
        }

        // Rows arrive bottom-up; the PNG is written top-down.
        void WriteEvidence(const std::string& name, const std::vector<u8>& rgba)
        {
            const std::filesystem::path dir = std::filesystem::path("assets") / "tests" / "visual";
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::string file = (dir / (name + ".png")).string();
            const sizet rowBytes = static_cast<sizet>(kSize) * 4u;
            std::vector<u8> topDown(rgba.size());
            for (u32 y = 0; y < kSize; ++y)
                std::copy_n(rgba.data() + static_cast<sizet>(kSize - 1u - y) * rowBytes, rowBytes,
                            topDown.data() + static_cast<sizet>(y) * rowBytes);
            EXPECT_NE(::stbi_write_png(file.c_str(), static_cast<int>(kSize), static_cast<int>(kSize), 4, topDown.data(),
                                       static_cast<int>(rowBytes)),
                      0)
                << "could not write " << file;
        }

        // Rows [Y0, Y1) of a bottom-up frame.
        struct Rows
        {
            u32 Y0;
            u32 Y1;
        };
        constexpr Rows kGround{ 0, kSize / 2 };                  // ground in every pose used here
        constexpr Rows kBeyondTheEdge{ kSize * 15 / 16, kSize }; // sky behind the deck, seen from above
        constexpr Rows kWholeFrame{ 0, kSize };
        // The row of the ground's far edge (z = -4500) for Aim(kAbove, 45): 4000 m down and
        // 8000 m ahead of the camera, 18.4 degrees above the centre of a 60 degree view.
        constexpr u32 kEdgeRow = 101;

        template<typename F>
        [[nodiscard]] f64 MeanOver(Rows rows, F&& value)
        {
            f64 sum = 0.0;
            for (sizet at = static_cast<sizet>(rows.Y0) * kSize * 4u; at < static_cast<sizet>(rows.Y1) * kSize * 4u; at += 4)
                for (sizet c = 0; c < 3; ++c)
                    sum += value(at + c);
            return sum / (3.0 * static_cast<f64>(rows.Y1 - rows.Y0) * kSize);
        }

        [[nodiscard]] f64 Difference(const std::vector<u8>& a, const std::vector<u8>& b, Rows rows)
        {
            return MeanOver(rows, [&](sizet i)
                            { return std::abs(static_cast<f64>(a[i]) - static_cast<f64>(b[i])); });
        }
    } // namespace

    class CloudGroundFadeEvidence : public RendererAttachedTest, public ::testing::WithParamInterface<RenderingPath>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void TearDown() override
        {
            Time::ClearMockTime();
            RendererAttachedTest::TearDown();
        }

        void BuildScene() override
        {
            EnableRendering(kSize, kSize);

            auto& rs = Renderer3D::GetRendererSettings();
            rs.Path = GetParam();
            rs.ShowGrid = false;
            auto& pp = Renderer3D::GetPostProcessSettings();
            pp.AutoExposureEnabled = false;
            pp.Exposure = 1.0f;
            Renderer3D::ApplyRendererSettings();
            Time::SetMockTime(100.0f); // the deck does not drift between captures

            m_Camera = GetScene().CreateEntity("Camera");
            auto& cam = m_Camera.AddComponent<CameraComponent>();
            cam.Primary = true;
            cam.Camera.SetPerspective(glm::radians(60.0f), 0.5f, 50000.0f);
            cam.Camera.SetViewportSize(kSize, kSize);

            Entity sun = GetScene().CreateEntity("Sun");
            auto& light = sun.AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f));
            light.m_Intensity = 2.0f;
            light.m_CastShadows = false;
            sun.AddComponent<ProceduralSkyComponent>().m_CubemapResolution = 64;
            auto& clouds = sun.AddComponent<CloudscapeComponent>();
            clouds.m_LayerBottom = kDeckBase;
            clouds.m_LayerTop = kDeckTop;
            clouds.m_Coverage = 1.0f;
            clouds.m_Density = 2.0f;
            clouds.m_MaxSteps = 32;
            clouds.m_LightSteps = 2;
            clouds.m_TemporalBlend = 0.5f;     // settles in kSettleFrames
            clouds.m_CastCloudShadows = false; // so the ground is lit alike with and without the deck
            m_Sky = sun;

            const auto block = [this](const char* name, MeshPrimitive primitive, glm::vec3 at, glm::vec3 scale, glm::vec3 colour)
            {
                Entity entity = GetScene().CreateEntity(name);
                auto& transform = entity.GetComponent<TransformComponent>();
                transform.Translation = at;
                transform.Scale = scale;
                auto& mesh = entity.AddComponent<MeshComponent>();
                mesh.m_Primitive = primitive;
                if (Ref<Mesh> shape = primitive == MeshPrimitive::Plane ? MeshPrimitives::CreatePlane() : MeshPrimitives::CreateCube())
                    mesh.m_MeshSource = shape->GetMeshSource();
                entity.AddComponent<MaterialComponent>().m_Material.SetBaseColorFactor(glm::vec4(colour, 1.0f));
            };
            block("Ground", MeshPrimitive::Plane, { 0, 0, 0 }, { 9000, 1, 9000 }, { 0.10f, 0.22f, 0.08f });
            block("Lodge", MeshPrimitive::Cube, { -500, 200, 1200 }, { 400, 400, 400 }, { 0.75f, 0.10f, 0.06f });
            block("Hall", MeshPrimitive::Cube, { 600, 150, 400 }, { 600, 300, 300 }, { 0.80f, 0.65f, 0.10f });
        }

        void Aim(f32 height, f32 pitchDegrees)
        {
            auto& transform = m_Camera.GetComponent<TransformComponent>();
            transform.Translation = { 0.0f, height, 3500.0f };
            transform.SetRotationEuler(glm::vec3(glm::radians(-pitchDegrees), 0.0f, 0.0f));
        }

        void Render(std::vector<u8>& out, u32 frames)
        {
            RunFrames(frames);
            u32 width = 0;
            u32 height = 0;
            ASSERT_TRUE(ReadbackComposite(out, width, height));
            ASSERT_EQ(width, kSize);
            ASSERT_EQ(height, kSize);
        }

        void SetFade(f32 fade)
        {
            Renderer3D::GetPostProcessSettings().CloudGroundFade = fade;
        }

        Entity m_Camera;
        Entity m_Sky;
    };

    TEST_P(CloudGroundFadeEvidence, TheGroundShowsThroughTheDeckFromAboveOnly)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = TestRenderBackend::EvidenceName("CloudGroundFade") + PathName(GetParam());
        ASSERT_EQ(Renderer3D::GetPostProcessSettings().CloudGroundFade, 0.0f) << "the fade must be off by default";
        auto& clouds = m_Sky.GetComponent<CloudscapeComponent>();

        // 1. From above the deck.
        std::vector<u8> clear, hidden, faded;
        Aim(kAbove, 45.0f);
        clouds.m_Enabled = false;
        ASSERT_NO_FATAL_FAILURE(Render(clear, kSettleFrames));
        clouds.m_Enabled = true;
        ASSERT_NO_FATAL_FAILURE(Render(hidden, kSettleFrames));
        SetFade(1.0f);
        ASSERT_NO_FATAL_FAILURE(Render(faded, kSettleFrames));
        WriteEvidence(name + "_AboveCloudsOff", clear);
        WriteEvidence(name + "_AboveFadeOff", hidden);
        WriteEvidence(name + "_AboveFadeOn", faded);
        const f64 groundHidden = Difference(hidden, clear, kGround);
        const f64 groundFaded = Difference(faded, clear, kGround);
        const f64 skyClouds = Difference(hidden, clear, kBeyondTheEdge);
        const f64 skyFaded = Difference(faded, hidden, kBeyondTheEdge);
        std::cout << "[CloudGroundFade] " << name << " above: ground differs from no clouds by " << groundHidden << " (fade 0), "
                  << groundFaded << " (fade 1); beyond the edge the clouds add " << skyClouds << ", the fade moves them by " << skyFaded << '\n';
        EXPECT_GT(groundHidden, 25.0) << "the deck does not hide the ground, so nothing below is measured";
        EXPECT_LT(groundFaded, 1.0) << "the ground is not clear";
        EXPECT_GT(skyClouds, 10.0) << "no clouds beyond the ground's edge to keep";
        EXPECT_LT(skyFaded, 0.1 * skyClouds) << "the clouds against the sky faded too";

        // 2. From below it, with ground, horizon and deck in view.
        std::vector<u8> below, belowAgain, belowFaded;
        Aim(kBelow, 0.0f);
        SetFade(0.0f);
        ASSERT_NO_FATAL_FAILURE(Render(below, kSettleFrames));
        ASSERT_NO_FATAL_FAILURE(Render(belowAgain, kSettleFrames));
        SetFade(1.0f);
        ASSERT_NO_FATAL_FAILURE(Render(belowFaded, kSettleFrames));
        WriteEvidence(name + "_BelowFadeOff", below);
        WriteEvidence(name + "_BelowFadeOn", belowFaded);
        const f64 noise = Difference(belowAgain, below, kWholeFrame);
        const f64 moved = Difference(belowFaded, below, kWholeFrame);
        std::cout << "[CloudGroundFade] " << name << " below: the fade moves the frame by " << moved << ", a repeat by " << noise << '\n';
        EXPECT_LE(moved, 1.5 * noise + 0.05) << "the fade changed a view from below the deck";

        // 3. Climbing through the base, 10 m a frame, looking down at 57 degrees.
        std::vector<u8> frame;
        std::vector<f64> levels;
        Aim(kDeckBase - 50.0f, 57.0f);
        ASSERT_NO_FATAL_FAILURE(Render(frame, kSettleFrames));
        const auto level = [&]
        { return MeanOver(kGround, [&](sizet i)
                          { return static_cast<f64>(frame[i]); }); };
        for (f32 height = kDeckBase - 50.0f; height <= kDeckBase + 200.0f; height += 10.0f)
        {
            Aim(height, 57.0f);
            ASSERT_NO_FATAL_FAILURE(Render(frame, 1));
            levels.push_back(level());
        }
        f64 step = 0.0;
        for (sizet i = 1; i < levels.size(); ++i)
            step = std::max(step, std::abs(levels[i] - levels[i - 1]));
        const auto [darkest, brightest] = std::ranges::minmax(levels);
        std::cout << "[CloudGroundFade] " << name << " climb: ground level " << levels.front() << " -> " << levels.back() << ", range "
                  << darkest << ".." << brightest << ", largest step " << step << '\n';
        EXPECT_LT(brightest - darkest, 0.5 * groundHidden) << "the ground disappears on the way through the base";
        EXPECT_LT(step, 6.0) << "the ground's brightness jumps in one frame";

        // 4. A cut from below to above, then the same view settled.
        std::vector<u8> cut;
        Aim(kBelow, 57.0f);
        ASSERT_NO_FATAL_FAILURE(Render(frame, kSettleFrames));
        Aim(kAbove, 57.0f);
        ASSERT_NO_FATAL_FAILURE(Render(cut, 1));
        ASSERT_NO_FATAL_FAILURE(Render(frame, 2 * kSettleFrames));
        const f64 ghost = Difference(cut, frame, kGround);
        std::cout << "[CloudGroundFade] " << name << " cut: the first frame differs from the settled one by " << ghost << '\n';
        EXPECT_LT(ghost, 1.0) << "the fade left a ghost in the first frame after a cut";
    }

    TEST_P(CloudGroundFadeEvidence, TheDeckDoesNotMoveWithTheRenderOrigin)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = TestRenderBackend::EvidenceName("CloudGroundFade") + PathName(GetParam());
        struct RestoreCameraRelative
        {
            bool Enabled = Renderer3D::IsCameraRelativeEnabled();
            ~RestoreCameraRelative()
            {
                Renderer3D::SetCameraRelativeEnabled(Enabled);
            }
        } restore;

        struct Pose
        {
            f32 Height;
            f32 PitchDegrees;
        };
        std::vector<u8> relative, repeat, absolute;
        for (const auto& [height, pitch] : { Pose{ kBelow, -20.0f }, Pose{ 2000.0f, 45.0f }, Pose{ kAbove, 45.0f } })
        {
            Aim(height, pitch);
            Renderer3D::SetCameraRelativeEnabled(true);
            ASSERT_NO_FATAL_FAILURE(Render(relative, kSettleFrames));
            ASSERT_NO_FATAL_FAILURE(Render(repeat, kSettleFrames));
            Renderer3D::SetCameraRelativeEnabled(false);
            ASSERT_NO_FATAL_FAILURE(Render(absolute, kSettleFrames));
            const std::string view = name + "_Origin" + std::to_string(static_cast<u32>(height));
            WriteEvidence(view + "_Relative", relative);
            WriteEvidence(view + "_Absolute", absolute);
            const f64 noise = Difference(repeat, relative, kWholeFrame);
            const f64 moved = Difference(absolute, relative, kWholeFrame);
            std::cout << "[CloudGroundFade] " << name << " at " << height << " m: the render origin moves the frame by " << moved
                      << ", a repeat by " << noise << '\n';
            EXPECT_LE(moved, 1.5 * noise + 0.25) << "camera at " << height << " m";
        }
    }

    TEST_P(CloudGroundFadeEvidence, TheFadeFollowsTheOutlineOfAnUpscaledFrame)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        const std::string name = TestRenderBackend::EvidenceName("CloudGroundFade") + PathName(GetParam());
        auto& pp = Renderer3D::GetPostProcessSettings();
        pp.Upscale = UpscaleMode::Performance;
        pp.Technique = UpscalerTechnique::Spatial;
        auto& clouds = m_Sky.GetComponent<CloudscapeComponent>();

        std::vector<u8> clear, hidden, faded;
        Aim(kAbove, 45.0f);
        clouds.m_Enabled = false;
        ASSERT_NO_FATAL_FAILURE(Render(clear, kSettleFrames));
        const auto& upscale = Renderer3D::GetUpscaleResolution();
        ASSERT_TRUE(upscale.Latched);
        ASSERT_EQ(upscale.Mode, UpscaleMode::Performance);
        ASSERT_EQ(upscale.Result.Resolved, TemporalUpscalePolicy::ResolvedUpscaler::Spatial) << "the frame was not upscaled";
        clouds.m_Enabled = true;
        ASSERT_NO_FATAL_FAILURE(Render(hidden, kSettleFrames));
        SetFade(1.0f);
        ASSERT_NO_FATAL_FAILURE(Render(faded, kSettleFrames));
        WriteEvidence(name + "_UpscaledCloudsOff", clear);
        WriteEvidence(name + "_UpscaledFadeOff", hidden);
        WriteEvidence(name + "_UpscaledFadeOn", faded);

        // Per row: 0 where the clouds are gone, 1 where they are all there.
        const auto kept = [&](u32 row)
        { return Difference(faded, clear, { row, row + 1 }) / std::max(Difference(hidden, clear, { row, row + 1 }), 1e-6); };
        std::cout << "[CloudGroundFade] " << name << " upscaled: ground differs from no clouds by " << Difference(hidden, clear, kGround)
                  << " (fade 0), " << Difference(faded, clear, kGround) << " (fade 1); clouds kept by row from the edge:";
        for (u32 row = kEdgeRow - 8; row <= kEdgeRow + 8; ++row)
            std::cout << ' ' << static_cast<i32>(row) - static_cast<i32>(kEdgeRow) << ':' << kept(row);
        std::cout << '\n';
        EXPECT_GT(Difference(hidden, clear, kGround), 25.0) << "the deck does not hide the ground, so nothing below is measured";
        EXPECT_LT(Difference(faded, clear, kGround), 1.0) << "the ground is not clear";
        // Four pixels: one texel of the half-resolution depth and one of the half-resolution clouds.
        for (u32 row = kEdgeRow - 12; row <= kEdgeRow + 12; ++row)
        {
            EXPECT_GT(Difference(hidden, clear, { row, row + 1 }), 10.0) << "no clouds to measure at row " << row;
            if (row <= kEdgeRow - 4)
                EXPECT_LT(kept(row), 0.1) << "clouds left on the ground at row " << row;
            else if (row >= kEdgeRow + 4)
                EXPECT_NEAR(kept(row), 1.0, 0.1) << "the clouds against the sky changed at row " << row;
        }
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, CloudGroundFadeEvidence,
                             ::testing::Values(RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred),
                             [](const ::testing::TestParamInfo<RenderingPath>& info)
                             { return PathName(info.param); });
} // namespace OloEngine::Tests
