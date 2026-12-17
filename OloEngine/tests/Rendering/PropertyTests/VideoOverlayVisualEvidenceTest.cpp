// =============================================================================
// VideoOverlayVisualEvidenceTest.cpp
//
// Visual-evidence test for the fullscreen video-overlay compositing path
// (issue #176). It drives the REAL path the runtime/editor use:
//
//   VideoSystem::ShowFullscreenImage(...)  // a static RGBA frame via the
//                                          // same overlay player as video
//     -> Scene::OnUpdateRuntime
//        -> VideoSystem::OnUpdate (uploads the frame to a streaming
//           VideoTexture via the PBO path on real GL)
//        -> render graph -> UICompositePass -> Scene::RenderUIOverlay
//           (draws an opaque black backdrop + the letterboxed video quad
//            on top of the scene/UI)
//   -> ReadbackComposite (the same UIComposite output the editor shows)
//
// A real .mpg fixture is not needed: a synthetic magenta frame exercises the
// upload + composite faithfully and gives deterministic, driver-independent
// pixel contracts.
//
// Frame: 64x32 (2:1) solid magenta. In the 256x256 viewport it fits to
// 256x128 centred vertically, so the magenta band sits at y in [64,192] with
// opaque black letterbox bars above and below. Contracts:
//   1. The composite reads back at the requested resolution.
//   2. The centre pixel is the magenta video frame.
//   3. Both letterbox bars are pure black (the overlay backdrop), which also
//      proves the overlay actually covered the scene.
//
// The readback PNG is written to
//   OloEditor/assets/tests/visual/VideoOverlay_VisualEvidence.png
//
// Classification: L7 (smoke / sanity readback through the real GL pipeline).
// SKIPs cleanly when no GL 4.6 context is available.
// =============================================================================

#include "OloEnginePCH.h"

#include "RendererAttachedTest.h"

#include "OloEngine/Video/VideoSystem.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"

#include <gtest/gtest.h>

#include <stb_image/stb_image_write.h>

#include <cstddef>
#include <filesystem>
#include <tuple>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr u32 kSize = 256;

        fs::path VisualOutputPath(const char* filename = "VideoOverlay_VisualEvidence.png")
        {
            fs::path dir = fs::path("assets") / "tests" / "visual";
            std::error_code ec;
            fs::create_directories(dir, ec);
            return dir / filename;
        }

        std::vector<u8> MakeSolidMagentaFrame(u32 width, u32 height)
        {
            std::vector<u8> frame(static_cast<std::size_t>(width) * height * 4u);
            for (std::size_t i = 0; i < frame.size(); i += 4)
            {
                frame[i + 0] = 255; // R
                frame[i + 1] = 0;   // G
                frame[i + 2] = 255; // B
                frame[i + 3] = 255; // A
            }
            return frame;
        }

        // Tear the global fullscreen player down on every exit path (incl. ASSERT_* early
        // returns) so it can't leak into later tests.
        struct AutoStopFullscreen
        {
            ~AutoStopFullscreen()
            {
                VideoSystem::StopFullscreen();
            }
        };
    } // namespace

    class VideoOverlayScene : public RendererAttachedTest
    {
      protected:
        void BuildScene() override
        {
            // A primary camera so the render graph executes and produces a UIComposite
            // output (the overlay is drawn into that pass, on top of whatever the scene
            // rendered — here just the clear).
            Entity camera = GetScene().CreateEntity("Camera");
            camera.GetComponent<TransformComponent>().Translation = { 0.0f, 0.0f, 3.0f };
            auto& cameraComp = camera.AddComponent<CameraComponent>();
            cameraComp.Primary = true;
            cameraComp.Camera.SetProjectionType(SceneCamera::ProjectionType::Perspective);

            EnableRendering(kSize, kSize);
        }
    };

    TEST_F(VideoOverlayScene, FullscreenImageCompositesLetterboxed)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        // 64x32 solid-magenta synthetic frame.
        constexpr u32 frameW = 64;
        constexpr u32 frameH = 32;
        const std::vector<u8> frame = MakeSolidMagentaFrame(frameW, frameH);

        VideoSystem::ShowFullscreenImage(frame.data(), frameW, frameH);
        AutoStopFullscreen autoStop;

        // Two frames: first seeds render-graph history, second produces the stable image.
        RunFrames(2);

        std::vector<u8> px;
        u32 width = 0;
        u32 height = 0;
        ASSERT_TRUE(ReadbackComposite(px, width, height))
            << "ReadbackComposite failed — UIComposite framebuffer unavailable";
        EXPECT_EQ(width, kSize);
        EXPECT_EQ(height, kSize);
        ASSERT_EQ(px.size(), static_cast<std::size_t>(width) * height * 4u);

        // Always write the artifact first so it's available even if an assert fails.
        const fs::path out = VisualOutputPath();
        const int wrote = ::stbi_write_png(out.string().c_str(),
                                           static_cast<int>(width), static_cast<int>(height),
                                           4, px.data(), static_cast<int>(width) * 4);
        EXPECT_NE(wrote, 0) << "failed to write visual evidence PNG to " << out.string();

        const auto pixel = [&](u32 x, u32 y) -> std::tuple<u8, u8, u8>
        {
            const std::size_t idx = (static_cast<std::size_t>(y) * width + x) * 4u;
            return { px[idx + 0], px[idx + 1], px[idx + 2] };
        };
        const auto isMagenta = [](std::tuple<u8, u8, u8> t)
        {
            const auto [r, g, b] = t;
            return r > 150 && g < 100 && b > 150;
        };
        const auto isBlack = [](std::tuple<u8, u8, u8> t)
        {
            const auto [r, g, b] = t;
            return r < 40 && g < 40 && b < 40;
        };

        // Centre shows the magenta video frame.
        EXPECT_TRUE(isMagenta(pixel(width / 2, height / 2)))
            << "centre pixel should show the magenta video frame";
        // Both letterbox bars are pure black (overlay backdrop) — flip-robust.
        EXPECT_TRUE(isBlack(pixel(width / 2, 8u)))
            << "top letterbox bar should be black";
        EXPECT_TRUE(isBlack(pixel(width / 2, height - 8u)))
            << "bottom letterbox bar should be black";
        // autoStop tears down the fullscreen player on scope exit.
    }

    TEST_F(VideoOverlayScene, FullscreenVideoCoversQueuedUIText)
    {
        OLO_ENSURE_GPU_OR_SKIP();

        Scene& scene = GetScene();

        Entity canvas = scene.CreateEntity("HudCanvas");
        {
            auto& c = canvas.AddComponent<UICanvasComponent>();
            c.m_RenderMode = UICanvasRenderMode::ScreenSpaceOverlay;
            c.m_SortOrder = 10;

            auto& rect = canvas.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = { 0.0f, 0.0f };
            rect.m_AnchorMax = { 1.0f, 1.0f };
            canvas.AddComponent<RelationshipComponent>();
        }

        auto addGreenLabel = [&](const char* name, f32 anchorMinY, f32 anchorMaxY)
        {
            Entity label = scene.CreateEntity(name);
            auto& rect = label.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = { 0.05f, anchorMinY };
            rect.m_AnchorMax = { 0.95f, anchorMaxY };

            auto& text = label.AddComponent<UITextComponent>();
            text.m_Text = "HUD TEXT";
            text.m_FontSize = 36.0f;
            text.m_Color = { 0.0f, 1.0f, 0.0f, 1.0f };
            text.m_Alignment = UITextAlignment::MiddleCenter;

            auto& rel = label.AddComponent<RelationshipComponent>();
            rel.m_ParentHandle = canvas.GetUUID();
            canvas.GetComponent<RelationshipComponent>().m_Children.Add(label.GetUUID());
        };

        // Place bright-green HUD text across both letterbox regions and the centred video band.
        addGreenLabel("TopHudText", 0.02f, 0.22f);
        addGreenLabel("CenterHudText", 0.35f, 0.65f);
        addGreenLabel("BottomHudText", 0.78f, 0.98f);

        // Negative control: before activating fullscreen video, queued UI text must render visibly
        // in both the letterbox bands and the centre band.
        RunFrames(2);

        std::vector<u8> beforePx;
        u32 width = 0;
        u32 height = 0;
        ASSERT_TRUE(ReadbackComposite(beforePx, width, height))
            << "ReadbackComposite failed on negative-control frame";
        ASSERT_EQ(width, kSize);
        ASSERT_EQ(height, kSize);
        ASSERT_EQ(beforePx.size(), static_cast<std::size_t>(width) * height * 4u);

        u32 letterboxGreenBefore = 0;
        u32 centerGreenBefore = 0;
        for (u32 y = 0; y < height; ++y)
        {
            const bool inCenterBand = (y >= height / 4u) && (y < (height * 3u) / 4u);
            for (u32 x = 0; x < width; ++x)
            {
                const std::size_t idx = (static_cast<std::size_t>(y) * width + x) * 4u;
                const u8 r = beforePx[idx + 0];
                const u8 g = beforePx[idx + 1];
                const u8 b = beforePx[idx + 2];
                if (g > 150u && r < 100u && b < 100u)
                {
                    if (inCenterBand)
                        ++centerGreenBefore;
                    else
                        ++letterboxGreenBefore;
                }
            }
        }
        ASSERT_GT(centerGreenBefore, 50u)
            << "negative control failed: expected visible green HUD text in the centre band";
        ASSERT_GT(letterboxGreenBefore, 50u)
            << "negative control failed: expected visible green HUD text in the letterbox bands";

        // Activate fullscreen video overlay (64x32 solid magenta -> centred 256x128 band + black bars).
        constexpr u32 frameW = 64;
        constexpr u32 frameH = 32;
        const std::vector<u8> frame = MakeSolidMagentaFrame(frameW, frameH);

        VideoSystem::ShowFullscreenImage(frame.data(), frameW, frameH);
        AutoStopFullscreen autoStop;

        RunFrames(2);

        std::vector<u8> afterPx;
        width = 0;
        height = 0;
        ASSERT_TRUE(ReadbackComposite(afterPx, width, height))
            << "ReadbackComposite failed with fullscreen video active";
        ASSERT_EQ(width, kSize);
        ASSERT_EQ(height, kSize);
        ASSERT_EQ(afterPx.size(), static_cast<std::size_t>(width) * height * 4u);

        // Always write the visual evidence PNG before pixel assertions.
        const fs::path out = VisualOutputPath("VideoOverlay_CoversUIText_VisualEvidence.png");
        const int wrote = ::stbi_write_png(out.string().c_str(),
                                           static_cast<int>(width), static_cast<int>(height),
                                           4, afterPx.data(), static_cast<int>(width) * 4);
        EXPECT_NE(wrote, 0) << "failed to write visual evidence PNG to " << out.string();

        u32 greenBleedPixels = 0;
        u8 maxGreen = 0;
        for (std::size_t i = 0; i < afterPx.size(); i += 4)
        {
            const u8 g = afterPx[i + 1];
            if (g > maxGreen)
                maxGreen = g;
            if (g > 40u)
                ++greenBleedPixels;
        }
        EXPECT_EQ(greenBleedPixels, 0u)
            << "queued HUD text bled through fullscreen video overlay (maxG="
            << static_cast<u32>(maxGreen) << ")";

        const auto pixel = [&](u32 x, u32 y) -> std::tuple<u8, u8, u8>
        {
            const std::size_t idx = (static_cast<std::size_t>(y) * width + x) * 4u;
            return { afterPx[idx + 0], afterPx[idx + 1], afterPx[idx + 2] };
        };
        const auto isMagenta = [](std::tuple<u8, u8, u8> t)
        {
            const auto [r, g, b] = t;
            return r > 150 && g < 100 && b > 150;
        };
        const auto isBlack = [](std::tuple<u8, u8, u8> t)
        {
            const auto [r, g, b] = t;
            return r < 40 && g < 40 && b < 40;
        };

        EXPECT_TRUE(isMagenta(pixel(width / 2, height / 2)))
            << "centre pixel should show the magenta video frame";
        EXPECT_TRUE(isBlack(pixel(width / 2, 8u)))
            << "top letterbox bar should be black";
        EXPECT_TRUE(isBlack(pixel(width / 2, height - 8u)))
            << "bottom letterbox bar should be black";
    }
} // namespace OloEngine::Tests
