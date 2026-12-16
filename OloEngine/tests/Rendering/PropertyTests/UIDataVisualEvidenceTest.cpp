// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "GameModule/GameModuleTestModule.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/UI/UIDataLayer.h"

#include <filesystem>
#include <format>
#include <iostream>
#include <stb_image/stb_image_write.h>

namespace OloEngine::Tests
{
    class UIDataVisualEvidence : public RendererAttachedTest
    {
      protected:
        GameModuleHost::ScopedModuleForTesting m_Module{ kTestGameModule, &RegisterTestGameModule };
        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            auto camera = GetScene().CreateEntity("Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            EnableRendering(1920, 1080);
        }

        Entity AddWidget(Entity canvas, glm::vec2 pos, glm::vec2 size)
        {
            auto entity = GetScene().CreateEntity("Data");
            entity.SetParent(canvas);
            auto& rt = entity.AddComponent<UIRectTransformComponent>();
            rt.m_AnchorMin = rt.m_AnchorMax = rt.m_Pivot = glm::vec2(0);
            rt.m_SizeDelta = size;
            rt.m_AnchoredPosition = pos;
            auto& data = entity.AddComponent<UIDataComponent>();
            data.m_Source = kTestGameView;
            data.m_Columns = "Total";
            return entity;
        }

        void Capture(u32 width, u32 height, const std::string& cell)
        {
            ResizeRenderTarget(width, height);
            const auto scale = std::min(static_cast<f32>(width) / 1280, static_cast<f32>(height) / 720);
            SyntheticInput::SetMousePosition(glm::vec2(1240, 670) * scale);
            RunFrames(3);
            std::vector<u8> off, on;
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(off, w, h));
            ASSERT_EQ(w, width);
            ASSERT_EQ(h, height);

            auto canvas = GetScene().CreateEntity("UI");
            auto& root = canvas.AddComponent<UICanvasComponent>();
            root.m_ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
            root.m_ReferenceResolution = { 1280, 720 };
            auto& rt = canvas.AddComponent<UIRectTransformComponent>();
            rt.m_AnchorMin = glm::vec2(0);
            rt.m_AnchorMax = glm::vec2(1);
            rt.m_SizeDelta = glm::vec2(0);
            auto hud = AddWidget(canvas, { 40, 40 }, { 250, 60 });
            hud.AddComponent<UITextComponent>().m_FontSize = 36;
            auto table = AddWidget(canvas, { 40, 160 }, { 540, 437 });
            auto& data = table.GetComponent<UIDataComponent>();
            data.m_Columns = "EntityId,Total";
            data.m_KeyColumn = "EntityId";
            data.m_SortColumn = 1;
            data.m_Descending = true;
            table.AddComponent<UIScrollViewComponent>().m_ScrollPosition.y = 107;
            auto graph = AddWidget(canvas, { 650, 140 }, { 550, 210 });
            graph.GetComponent<UIDataComponent>().m_ChartType = 1;
            auto bars = AddWidget(canvas, { 650, 390 }, { 550, 170 });
            bars.GetComponent<UIDataComponent>().m_ChartType = 2;
            auto tip = AddWidget(canvas, { 1200, 630 }, { 70, 80 });
            tip.GetComponent<UIDataComponent>().m_Tooltip = "A long translated name near the edge of the viewport";
            tip.AddComponent<UIPanelComponent>();
            {
                auto writer = GetScene().GetGameState().Views.BeginPublish(kTestGameView, 200);
                ASSERT_TRUE(writer.IsValid());
                auto ids = writer.Column<u64>("EntityId");
                auto totals = writer.Column<f32>("Total");
                for (u32 i = 0; i < 200; ++i)
                {
                    ids[i] = 1000 + i;
                    totals[i] = 30.0f * std::cos(static_cast<f32>(i) * 0.07f);
                }
            }
            RunFrames(2);
            ASSERT_TRUE(ReadbackComposite(on, w, h));
            ASSERT_EQ(w, width);
            ASSERT_EQ(h, height);
            ASSERT_EQ(off.size(), on.size());
            const auto* state = GetScene().GetUIData().Find(table);
            ASSERT_NE(state, nullptr);
            EXPECT_EQ(state->Window.First, 4u);
            EXPECT_EQ(state->Window.Count, 18u);
            ASSERT_NE(GetScene().GetUIData().Find(tip), nullptr);
            EXPECT_TRUE(GetScene().GetUIData().Find(tip)->PointerOver);
            const auto write = [&](const char* name, const std::vector<u8>& pixels)
            {
                const auto file = std::filesystem::path("assets/tests/visual") / (TestRenderBackend::EvidenceName(name) + cell + ".png");
                std::filesystem::create_directories(file.parent_path());
                const int stride = static_cast<int>(w * 4);
                ASSERT_NE(stbi_write_png(file.string().c_str(), w, h, 4, pixels.data() + static_cast<sizet>(h - 1) * stride, -stride), 0);
            };
            write("UIData", on);
            write("UIDataOff", off);

            u32 changed = 0, ink = 0, clipped = 0, tooltip = 0;
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x)
                {
                    const sizet i = (static_cast<sizet>(h - 1 - y) * w + x) * 4;
                    if (std::abs(on[i] - off[i]) < 15 && std::abs(on[i + 1] - off[i + 1]) < 15 && std::abs(on[i + 2] - off[i + 2]) < 15)
                        continue;
                    ++changed;
                    const auto px = static_cast<f32>(x) / scale;
                    const auto py = static_cast<f32>(y) / scale;
                    if (px > 40 && px < 290 && py > 40 && py < 100 && on[i] > 170)
                        ++ink;
                    if (px > 40 && px < 580 && py > 599 && py < 610 && on[i] > 170)
                        ++clipped;
                    if (px > 1020 && px < 1190 && py > 690 && py < 716)
                        ++tooltip;
                }
            std::cout << "[UIData] " << cell << " changed=" << changed << " HUD ink=" << ink
                      << " leaked ink=" << clipped << " tooltip=" << tooltip << " rows=" << state->Window.Count << '\n';
            EXPECT_GT(changed, 10000u);
            EXPECT_GT(ink, 20u);
            EXPECT_EQ(clipped, 0u);
            EXPECT_GT(tooltip, 100u);
            GetScene().DestroyEntity(canvas);
        }
    };

    TEST_F(UIDataVisualEvidence, BoundWidgetsAtDisplayResolution)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        struct ResetMouse
        {
            ~ResetMouse()
            {
                SyntheticInput::ClearMousePosition();
            }
        } resetMouse;
        for (auto [path, name] : { std::pair{ RenderingPath::Forward, "Forward" }, std::pair{ RenderingPath::ForwardPlus, "ForwardPlus" }, std::pair{ RenderingPath::Deferred, "Deferred" } })
        {
            struct Mode
            {
                u32 Width, Height, Samples;
                UpscaleMode Upscale;
            };
            for (const auto& mode : { Mode{ 1920, 1080, 1, UpscaleMode::Off }, Mode{ 2560, 1440, 1, UpscaleMode::Off },
                                      Mode{ 1600, 1000, 1, UpscaleMode::Off }, Mode{ 1920, 1080, 4, UpscaleMode::Off },
                                      Mode{ 1920, 1080, 1, UpscaleMode::Quality } })
            {
                const auto cell = std::format("{}_{}x{}_{}x_{}", name, mode.Width, mode.Height, mode.Samples, mode.Upscale == UpscaleMode::Quality ? "Quality" : "Native");
                SCOPED_TRACE(cell);
                auto& settings = Renderer3D::GetRendererSettings();
                settings.Path = path;
                settings.Deferred.MSAASampleCount = mode.Samples;
                auto& post = Renderer3D::GetPostProcessSettings();
                post.Technique = UpscalerTechnique::Spatial;
                post.Upscale = mode.Upscale;
                Renderer3D::ApplyRendererSettings();
                ASSERT_NO_FATAL_FAILURE(Capture(mode.Width, mode.Height, cell));
                const auto& resolution = Renderer3D::GetUpscaleResolution();
                EXPECT_TRUE(resolution.Latched);
                EXPECT_EQ(resolution.Path, path);
                // This control sets deferred MSAA. The two forward paths keep
                // a single-sample scene even when the deferred setting is 4x.
                EXPECT_EQ(resolution.DeferredMSAASampleCount, mode.Samples);
                const u32 sceneSamples = path == RenderingPath::Deferred ? mode.Samples : 1u;
                EXPECT_EQ(resolution.SceneSampleCount, sceneSamples);
                if (sceneSamples > 1u)
                {
                    const auto gbuffer = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::GBufferMS);
                    ASSERT_TRUE(gbuffer);
                    EXPECT_EQ(gbuffer->GetSpecification().Samples, sceneSamples);
                }
                const auto color = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor);
                ASSERT_TRUE(color);
                EXPECT_EQ(color->GetSpecification().Samples, 1u);
                std::cout << "[UIData] " << cell << " actual path=" << static_cast<int>(resolution.Path)
                          << " samples=" << resolution.SceneSampleCount << " internal=" << color->GetActiveViewportWidth() << 'x' << color->GetActiveViewportHeight() << '\n';
                if (mode.Upscale == UpscaleMode::Quality)
                {
                    EXPECT_EQ(resolution.Result.Resolved, TemporalUpscalePolicy::ResolvedUpscaler::Spatial);
                    EXPECT_LT(color->GetActiveViewportWidth(), mode.Width);
                }
                else
                    EXPECT_EQ(color->GetActiveViewportWidth(), mode.Width);
            }
        }
    }
} // namespace OloEngine::Tests
