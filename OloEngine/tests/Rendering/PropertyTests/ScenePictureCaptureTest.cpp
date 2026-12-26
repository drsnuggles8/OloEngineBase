// OLO_TEST_LAYER: L8
// =============================================================================
// ScenePictureCaptureTest.cpp — pictures drawn offscreen at any size (#2183).
//
// THE CLAIM. ScenePictureCapture draws a scene, as its presentation override
// shows it, into a view of its own: at the window's size it is the window's
// frame without the interface, at a multiple it is the same picture with more
// pixels, and a picture made of tiles is the picture made in one piece, with
// no line where two tiles meet. The window's own view keeps its size, and the
// scene, its pause and the engine's time run on as before.
//
// The rendering path is one axis, the G-Buffer's samples another: Deferred runs
// without and with MSAA.
//
// Evidence: OloEditor/assets/tests/visual/ScenePicture_<Backend>_<Cell>_*.png.
// Runs in the --olo-rhi=vulkan process too. SKIPs cleanly without a GPU.
// The cutting, stitching and PNG are PictureFileTest.cpp's, without a GPU.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/DisplayOutput.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/PngWriter.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RendererMemoryBudget.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/ScenePictureCapture.h"
#include "OloEngine/Utils/PlatformUtils.h"

#include <gtest/gtest.h>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kWidth = 320;
        constexpr u32 kHeight = 180;

        struct Cell
        {
            const char* Name;
            RenderingPath Path;
            u32 Msaa;
        };
        void PrintTo(const Cell& cell, std::ostream* out)
        {
            *out << cell.Name;
        }

        struct Difference
        {
            f64 Mean = 0.0;  // levels of 255
            f64 Share = 0.0; // of the pixels, further apart than 8 levels
        };

        Difference Compare(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            Difference out;
            if (a.size() != b.size() || a.empty())
                return { 255.0, 1.0 };
            u64 sum = 0;
            u64 apart = 0;
            for (sizet i = 0; i < a.size(); i += 3)
            {
                int most = 0;
                for (sizet c = 0; c < 3; ++c)
                {
                    const int d = std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c]));
                    sum += static_cast<u64>(d);
                    most = std::max(most, d);
                }
                apart += most > 8 ? 1u : 0u;
            }
            out.Mean = static_cast<f64>(sum) / static_cast<f64>(a.size());
            out.Share = static_cast<f64>(apart) / (static_cast<f64>(a.size()) / 3.0);
            return out;
        }

        // Each 2 x 2 or 4 x 4 block of a larger picture as one pixel.
        std::vector<u8> Shrink(const std::vector<u8>& rgb, const u32 width, const u32 height, const u32 by)
        {
            std::vector<u8> out(static_cast<sizet>(width / by) * (height / by) * 3);
            for (u32 y = 0; y < height / by; ++y)
            {
                for (u32 x = 0; x < width / by; ++x)
                {
                    for (u32 c = 0; c < 3; ++c)
                    {
                        u32 sum = 0;
                        for (u32 j = 0; j < by; ++j)
                            for (u32 i = 0; i < by; ++i)
                                sum += rgb[(static_cast<sizet>(y * by + j) * width + x * by + i) * 3 + c];
                        out[(static_cast<sizet>(y) * (width / by) + x) * 3 + c] = static_cast<u8>(sum / (by * by));
                    }
                }
            }
            return out;
        }

        // The mean step from each column to the next, at the columns where two tiles meet, over
        // the mean step everywhere: 1 when nothing is special there.
        f64 SeamStrength(const std::vector<u8>& rgb, const PictureTiles& tiles)
        {
            f64 all = 0.0;
            f64 seams = 0.0;
            u64 allCount = 0;
            u64 seamCount = 0;
            for (u32 y = 0; y < tiles.Height; ++y)
            {
                for (u32 x = 1; x < tiles.Width; ++x)
                {
                    const sizet at = (static_cast<sizet>(y) * tiles.Width + x) * 3;
                    const f64 step = std::abs(static_cast<f64>(rgb[at + 1]) - static_cast<f64>(rgb[at - 2]));
                    all += step;
                    ++allCount;
                    if (x % tiles.CellWidth == 0)
                    {
                        seams += step;
                        ++seamCount;
                    }
                }
            }
            return seamCount == 0 || all <= 0.0 ? 1.0 : (seams / static_cast<f64>(seamCount)) / (all / static_cast<f64>(allCount));
        }
    } // namespace

    class ScenePictureCaptureTest : public RendererAttachedTest, public ::testing::WithParamInterface<Cell>
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            EnableRendering(kWidth, kHeight);
            auto& renderer = Renderer3D::GetRendererSettings();
            renderer.ShowGrid = false;
            renderer.Path = GetParam().Path;
            renderer.Deferred.MSAASampleCount = GetParam().Msaa;
            auto& post = Renderer3D::GetPostProcessSettings();
            post.AutoExposureEnabled = false;
            post.Exposure = 1.0f;
            post.BloomEnabled = true;
            Renderer3D::ApplyRendererSettings();
            m_DeviceHasSamples = renderer.Deferred.MSAASampleCount == GetParam().Msaa;

            Entity eye = GetScene().CreateEntity("Eye");
            auto& camera = eye.AddComponent<CameraComponent>();
            camera.Primary = true;
            camera.Camera.SetPerspective(glm::radians(50.0f), 0.1f, 200.0f);
            camera.Camera.SetViewportSize(kWidth, kHeight);
            // The game's own camera looks away: a picture drawn from it would show nothing.
            eye.GetComponent<TransformComponent>().Translation = { 0.0f, 2.0f, 60.0f };
            eye.GetComponent<TransformComponent>().SetRotationEuler({ 0.0f, glm::radians(180.0f), 0.0f });

            auto& light = GetScene().CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
            light.m_Direction = glm::normalize(glm::vec3(-0.45f, -0.8f, -0.35f));
            light.m_Intensity = 3.0f;
            light.m_CastShadows = true;

            const auto add = [this](const char* name, const MeshPrimitive kind, const Ref<MeshSource>& source, const glm::vec3& at, const glm::vec3& scale, const glm::vec4& colour)
            {
                Entity entity = GetScene().CreateEntity(name);
                entity.GetComponent<TransformComponent>().Translation = at;
                entity.GetComponent<TransformComponent>().Scale = scale;
                auto& mesh = entity.AddComponent<MeshComponent>();
                mesh.m_Primitive = kind;
                mesh.m_MeshSource = source;
                entity.AddComponent<MaterialComponent>().m_Material.SetBaseColorFactor(colour);
            };
            const auto cube = MeshPrimitives::CreateCube()->GetMeshSource();
            add("Ground", MeshPrimitive::Plane, MeshPrimitives::CreatePlane(1.0f, 1.0f)->GetMeshSource(), {}, { 60, 1, 60 }, { 0.55f, 0.56f, 0.6f, 1 });
            for (i32 i = 0; i < 7; ++i)
            {
                const f32 x = -6.0f + 2.0f * static_cast<f32>(i);
                add("Cube", MeshPrimitive::Cube, cube, { x, 0.6f + 0.25f * static_cast<f32>(i % 3), -1.5f * static_cast<f32>(i % 2) },
                    glm::vec3(1.2f), { 0.2f + 0.1f * static_cast<f32>(i), 0.8f - 0.1f * static_cast<f32>(i), 0.35f, 1 });
            }
            add("Preview", MeshPrimitive::Cube, cube, { 0, 3.2f, 1 }, glm::vec3(1.0f), { 1, 0, 1, 1 });

            ScenePresentationOverride look;
            look.Position = { 0.0f, 3.2f, 9.5f };
            look.Orientation = glm::angleAxis(glm::radians(-14.0f), glm::vec3(1, 0, 0));
            look.VerticalFovRadians = glm::radians(50.0f);
            look.NearClip = 0.1f;
            look.FarClip = 200.0f;
            look.HiddenEntities.Add("Preview");
            ASSERT_TRUE(GetScene().SetPresentationOverride(look));
        }

        std::vector<u8> Take(const u32 scale, const u32 tilesPerSide, const char* name)
        {
            ScenePictureCapture capture;
            std::string reason;
            EXPECT_TRUE(capture.Begin(GetScene(), { .Width = kWidth * scale, .Height = kHeight * scale, .SettleFrames = 16, .TilesPerSide = tilesPerSide }, reason))
                << reason;
            EXPECT_EQ(capture.Tiles().Count(), tilesPerSide * tilesPerSide);
            for (u32 i = 0; i < 1'000 && capture.IsRunning(); ++i)
            {
                RunFramesInFlight(1);
                capture.FrameDrawn();
            }
            EXPECT_TRUE(capture.IsFinished()) << capture.Failure().ToView();
            if (!capture.IsFinished())
                return {};
            m_Tiles = capture.Tiles();
            m_Reduced = capture.WasReduced();
            const auto taken = capture.Take();
            const std::vector<u8> rgb(taken.GetData(), taken.GetData() + taken.Num());
            capture.End();

            const auto file = std::filesystem::path("assets") / "tests" / "visual" /
                              (TestRenderBackend::EvidenceName("ScenePicture") + GetParam().Name + "_" + name + ".png");
            std::string problem;
            EXPECT_TRUE(WritePng(file, m_Tiles.Width, m_Tiles.Height, rgb, problem)) << problem;
            return rgb;
        }

        // The window's frame, as Take gives a picture: three bytes a pixel from the top left.
        std::vector<u8> ReadView()
        {
            std::vector<u8> frame;
            u32 width = 0;
            u32 height = 0;
            EXPECT_TRUE(ReadbackComposite(frame, width, height));
            EXPECT_EQ(width, kWidth);
            EXPECT_EQ(height, kHeight);
            if (width != kWidth || height != kHeight || frame.size() != static_cast<sizet>(kWidth) * kHeight * 4)
                return {};
            std::vector<u8> view(static_cast<sizet>(kWidth) * kHeight * 3);
            for (u32 y = 0; y < kHeight; ++y)
                for (u32 x = 0; x < kWidth; ++x)
                    for (u32 c = 0; c < 3; ++c)
                        view[(static_cast<sizet>(y) * kWidth + x) * 3 + c] = frame[(static_cast<sizet>(kHeight - 1 - y) * kWidth + x) * 4 + c];
            return view;
        }

        void TearDown() override
        {
            if (m_BudgetSet)
            {
                Renderer3D::SetMemoryBudgetOverride(std::nullopt);
                Renderer3D::ResetMemoryAdmission();
            }
            if (m_DisplaySet)
                DisplayOutput::Reset();
            RendererAttachedTest::TearDown();
        }

        void SetBudget(const u64 bytes)
        {
            m_BudgetSet = true;
            Renderer3D::SetMemoryBudgetOverride(bytes);
        }

        PictureTiles m_Tiles;
        bool m_Reduced = false;
        bool m_DeviceHasSamples = false;
        bool m_BudgetSet = false;
        bool m_DisplaySet = false;
    };

    TEST_P(ScenePictureCaptureTest, APictureIsTheViewAtAnySizeInOnePieceOrInTiles)
    {
        if (!m_DeviceHasSamples)
            GTEST_SKIP() << "the device has no " << GetParam().Msaa << " samples";
        RunFrames(24);
        const std::vector<u8> view = ReadView();
        ASSERT_FALSE(view.empty());

        // What the frame must hold for the comparisons to mean anything, and must not: the marker.
        u64 marker = 0;
        std::vector<u32> colours;
        for (sizet i = 0; i < view.size(); i += 3)
        {
            marker += view[i] > 150 && view[i + 1] < 60 && view[i + 2] > 150 ? 1u : 0u;
            colours.push_back(static_cast<u32>(view[i]) << 16u | static_cast<u32>(view[i + 1]) << 8u | view[i + 2]);
        }
        std::ranges::sort(colours);
        const auto distinct = std::ranges::unique(colours).begin() - colours.begin();
        EXPECT_GT(distinct, 200) << "the view shows the scene, not a flat colour";
        EXPECT_EQ(marker, 0u) << "a hidden entity is not in the view";

        const u32 viewsBefore = Renderer3D::GetViewCount();
        const bool mocked = Time::HasMockTime();
        const auto one = Take(1, 1, "x1");
        const auto four = Take(4, 1, "x4_whole");
        const auto tiled = Take(4, 3, "x4_tiles");
        // A picture that failed is empty, and two empty ones are equal.
        ASSERT_EQ(one.size(), view.size());
        ASSERT_EQ(four.size(), view.size() * 16);
        ASSERT_EQ(tiled.size(), four.size());
        EXPECT_EQ(Renderer3D::GetViewCount(), viewsBefore) << "a picture's view goes with it";
        EXPECT_EQ(Time::HasMockTime(), mocked);
        EXPECT_FALSE(GetScene().IsPaused());

        const auto same = Compare(view, one);
        const auto larger = Compare(one, Shrink(four, kWidth * 4, kHeight * 4, 4));
        const auto tiles = Compare(four, tiled);
        const f64 seam = SeamStrength(tiled, m_Tiles);
        const f64 seamWhole = SeamStrength(four, m_Tiles);
        std::cout << "[ScenePicture] " << GetParam().Name << ": x1 against the view mean " << same.Mean << " share " << same.Share
                  << "; x4 made small against x1 mean " << larger.Mean << " share " << larger.Share << "; tiles against whole mean " << tiles.Mean
                  << " share " << tiles.Share << "; step at the seams " << seam << " (whole " << seamWhole << ")\n";
        EXPECT_LT(same.Mean, 1.0);
        EXPECT_LT(same.Share, 0.01);
        EXPECT_LT(larger.Mean, 4.0) << "the same picture, only finer";
        // The tiles are the whole picture, not a likeness of it: their shadows are fitted to the whole
        // frustum and the tone map's dither runs on across them (0.0002 on every path and backend; a
        // tile with its own shadow cascades gives 0.09 and a share of 0.004).
        EXPECT_LT(tiles.Mean, 0.02) << "the tiles draw the same picture";
        EXPECT_LT(tiles.Share, 0.0005) << "no shadow edge moves from one tile to the next";
        EXPECT_LT(seam, seamWhole + 0.35) << "no line where two tiles meet";
    }

    // KESTREL's scenes measure their exposure. A picture has the view's, in one piece and in tiles,
    // and the brightness the player chose on top of it.
    TEST_P(ScenePictureCaptureTest, APictureHasTheExposureTheViewMeasured)
    {
        if (!m_DeviceHasSamples)
            GTEST_SKIP() << "the device has no " << GetParam().Msaa << " samples";
        auto& post = Renderer3D::GetPostProcessSettings();
        post.AutoExposureEnabled = true;
        post.Exposure = 0.05f; // what a picture that ignored the measurement would have: nearly black
        RunFrames(24);
        const std::vector<u8> view = ReadView();
        ASSERT_FALSE(view.empty());
        const auto one = Take(1, 1, "auto_x1");
        const auto tiled = Take(4, 3, "auto_x4_tiles");
        ASSERT_EQ(one.size(), view.size());
        ASSERT_EQ(tiled.size(), view.size() * 16);
        EXPECT_TRUE(post.AutoExposureEnabled) << "the scene's own settings stay";
        EXPECT_LT(Compare(view, one).Mean, 1.5);
        EXPECT_LT(Compare(one, Shrink(tiled, kWidth * 4, kHeight * 4, 4)).Mean, 5.0);

        const auto levels = [](const std::vector<u8>& picture)
        {
            u64 sum = 0;
            for (const u8 value : picture)
                sum += value;
            return static_cast<f64>(sum) / static_cast<f64>(picture.size());
        };
        // Darker, so that no white swallows the difference; and without a frame drawn since.
        auto look = *GetScene().GetPresentationOverride();
        look.ExposureStops = -2.0f;
        ASSERT_TRUE(GetScene().SetPresentationOverride(look));
        const auto darker = Take(1, 1, "auto_darker");
        ASSERT_EQ(darker.size(), one.size());
        EXPECT_GT(levels(one), 30.0) << "the control: it is not black";
        EXPECT_LT(levels(darker), 0.8 * levels(one));
    }

    // While the window is composed for an HDR display the picture is the one an SDR window gives.
    // No display changes: the mode is what the windowless context selects (DisplayOutputEvidenceTest).
    TEST_P(ScenePictureCaptureTest, APictureTakenBesideAnHdrWindowIsTheSdrPicture)
    {
        if (!m_DeviceHasSamples)
            GTEST_SKIP() << "the device has no " << GetParam().Msaa << " samples";
        Renderer3D::GetPostProcessSettings().Exposure = 4.0f; // bright enough for highlights
        RunFrames(3);
        const auto sdr = Take(1, 1, "sdr_window");
        ASSERT_FALSE(sdr.empty());

        m_DisplaySet = true;
        DisplayOutputSettings settings;
        settings.Preference = DisplayOutputPreference::HDR10;
        settings.PeakNitsOverride = 1000.0f;
        DisplayOutput::SetSettings(settings);
        if (!TestRenderBackend::IsVulkanProcess())
        {
            DisplayCapabilities caps;
            caps.BackendHasHdrRoute = caps.OffersHDR10 = true;
            DisplayOutputSelection selection;
            selection.Mode = DisplayOutputMode::HDR10;
            DisplayOutput::PublishActive(selection, caps);
        }
        RunFrames(3);
        ASSERT_TRUE(DisplayOutput::GetActiveMapping().IsHdr());
        const auto brightest = [this]
        {
            const auto window = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            std::vector<f32> values;
            if (window)
                ReadbackRgbaFloat(window->GetColorAttachmentHandle(0), kWidth, kHeight, values);
            return values.empty() ? 0.0f : *std::ranges::max_element(values);
        };
        EXPECT_GT(brightest(), 1.1f) << "the control: the window's frame holds what eight bits cannot";
        const auto beside = Take(1, 1, "hdr_window");
        ASSERT_EQ(beside.size(), sdr.size());
        EXPECT_LT(Compare(sdr, beside).Mean, 0.5);
        EXPECT_LT(Compare(sdr, beside).Share, 0.001);
        RunFrames(1);
        EXPECT_GT(brightest(), 1.1f) << "and the window stays as it was";
    }

    TEST_P(ScenePictureCaptureTest, SaysWhyItCannotTakeAPictureAndTidiesUpWhenItIsStopped)
    {
        RunFrames(2);
        auto& scene = GetScene();
        const u32 viewsBefore = Renderer3D::GetViewCount();
        std::string reason;
        {
            ScenePictureCapture capture;
            EXPECT_FALSE(capture.Begin(scene, { .Width = 0, .Height = 10 }, reason));
            EXPECT_FALSE(reason.empty());
            // Switched on, and no frame measured with it yet.
            Renderer3D::GetPostProcessSettings().AutoExposureEnabled = true;
            EXPECT_FALSE(capture.Begin(scene, { .Width = kWidth * 2, .Height = kHeight * 2, .TilesPerSide = 2 }, reason));
            EXPECT_NE(reason.find("brightness"), std::string::npos) << reason;
            Renderer3D::GetPostProcessSettings().AutoExposureEnabled = false;
            EXPECT_EQ(Renderer3D::GetViewCount(), viewsBefore);
            EXPECT_FALSE(scene.IsPaused());

            ASSERT_TRUE(capture.Begin(scene, { .Width = kWidth, .Height = kHeight }, reason)) << reason;
            EXPECT_TRUE(scene.IsPaused()) << "every tile shows one instant";
            RunFramesInFlight(1);
            capture.FrameDrawn();
            EXPECT_GT(capture.Progress(), 0.0f);
            // Gone out of scope in the middle of a picture.
        }
        EXPECT_FALSE(scene.IsPaused());
        EXPECT_FALSE(Time::HasMockTime());
        EXPECT_EQ(Renderer3D::GetViewCount(), viewsBefore);
        ASSERT_TRUE(scene.SetPresentationOverride(std::nullopt));
        ScenePictureCapture capture;
        EXPECT_FALSE(capture.Begin(scene, { .Width = kWidth, .Height = kHeight }, reason));
    }

    TEST_P(ScenePictureCaptureTest, GivesUpWhenTheSceneStopsDrawingInTheMiddleOfATile)
    {
        RunFrames(2);
        ScenePictureCapture capture;
        std::string reason;
        ASSERT_TRUE(capture.Begin(GetScene(), { .Width = kWidth, .Height = kHeight }, reason)) << reason;
        RunFramesInFlight(3);
        capture.FrameDrawn();
        ASSERT_TRUE(capture.IsRunning());
        ASSERT_GT(capture.Progress(), 0.0f) << "the tile has begun";
        // The host's frames go on, and nothing is drawn in them.
        for (u32 i = 0; i < 600 && capture.IsRunning(); ++i)
            capture.FrameDrawn();
        EXPECT_FALSE(capture.IsRunning());
        EXPECT_FALSE(capture.IsFinished());
        EXPECT_FALSE(capture.Failure().IsEmpty());
        capture.End();
        EXPECT_FALSE(GetScene().IsPaused());
        EXPECT_FALSE(Time::HasMockTime());
    }

    TEST_P(ScenePictureCaptureTest, SaysWhatIsMissingWhenMemoryWasShortBeforeItBegan)
    {
        auto look = *GetScene().GetPresentationOverride();
        look.DepthOfField = PictureBlur{ .FocusMetres = 3.0f, .RangeMetres = 2.0f, .RadiusAt1080 = 24.0f };
        ASSERT_TRUE(GetScene().SetPresentationOverride(look));
        constexpr u64 kMiB = 1024ull * 1024ull;
        SetBudget(16'384ull * kMiB);
        RunFrames(60);
        ASSERT_FALSE(Renderer3D::GetMemoryAdmission().IsReduced());
        const auto whole = Take(1, 1, "blur");
        EXPECT_FALSE(m_Reduced);

        // Nothing fits: every effect the governor may remove is gone before the picture begins.
        SetBudget(kMiB);
        RunFrames(200);
        ASSERT_EQ(Renderer3D::GetMemoryAdmission().Level, Renderer3D::GetMemoryAdmission().FloorLevel);
        const auto without = Take(1, 1, "blur_no_memory");
        EXPECT_TRUE(m_Reduced) << "the picture has no blur and says nothing";
        ASSERT_EQ(without.size(), whole.size());
        ASSERT_FALSE(whole.empty());
        EXPECT_GT(Compare(whole, without).Mean, 0.2) << "the control: the blur is missing";
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, ScenePictureCaptureTest,
                             ::testing::Values(Cell{ "Forward", RenderingPath::Forward, 1u }, Cell{ "ForwardPlus", RenderingPath::ForwardPlus, 1u },
                                               Cell{ "Deferred", RenderingPath::Deferred, 1u }, Cell{ "DeferredMsaa4", RenderingPath::Deferred, 4u }),
                             [](const ::testing::TestParamInfo<Cell>& info)
                             { return std::string(info.param.Name); });
} // namespace OloEngine::Tests
