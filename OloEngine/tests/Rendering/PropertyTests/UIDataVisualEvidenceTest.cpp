// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "ProjectIsolation.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"
#include "VisualEvidenceGuards.h"
#include "GameModule/GameModuleTestModule.h"
#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/RuntimeAssetManager.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/ResourceHandle.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/UI/UIDataLayer.h"
#include "TestPaths.h"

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

        void CheckThemeFont(Entity dropdown, Entity field, Entity placeholder, f32 scale)
        {
            const auto font = Font::Create(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/fonts/opensans/OpenSans-ExtraBoldItalic.ttf");
            ASSERT_TRUE(font);
            const auto handle = AssetManager::AddMemoryOnlyAsset(font);
            const auto theme = UITheme::Parse("Styles:\n  Plain: {}\n  Italic:\n    Font: " + std::to_string(static_cast<u64>(handle)));
            ASSERT_TRUE(theme);
            const auto themeHandle = AssetManager::AddMemoryOnlyAsset(theme);
            std::vector<u8> plain, italic;
            u32 w = 0, h = 0;
            for (auto* image : { &plain, &italic })
            {
                for (auto widget : { dropdown, field, placeholder })
                {
                    auto& data = widget.GetComponent<UIDataComponent>();
                    data.m_Theme = themeHandle;
                    data.m_Style = image == &plain ? "Plain" : "Italic";
                }
                RunFrames(2);
                ASSERT_TRUE(ReadbackComposite(*image, w, h));
                ASSERT_EQ(w, 1920u);
                ASSERT_EQ(h, 1080u);
                ASSERT_EQ(image->size(), static_cast<sizet>(w) * h * 4);
            }
            // Same style, size and text. Count changed glyph pixels away from the arrow.
            const auto changed = [&](u32 left, u32 top, u32 right, u32 bottom)
            {
                u32 count = 0;
                for (u32 y = static_cast<u32>(top * scale); y < static_cast<u32>(bottom * scale); ++y)
                    for (u32 x = static_cast<u32>(left * scale); x < static_cast<u32>(right * scale); ++x)
                    {
                        const sizet i = (static_cast<sizet>(h - 1 - y) * w + x) * 4;
                        if (std::abs(plain[i + 2] - italic[i + 2]) > 80)
                            ++count;
                    }
                return count;
            };
            const auto label = changed(652, 21, 795, 49);
            const auto option = changed(652, 51, 795, 79);
            const auto text = changed(881, 21, 1039, 55);
            const auto hint = changed(1061, 21, 1219, 55);
            std::cout << "[UIData] font label=" << label << " option=" << option << " field=" << text << " placeholder=" << hint << '\n';
            EXPECT_GT(label, 50u);
            EXPECT_GT(option, 50u);
            EXPECT_GT(text, 50u);
            EXPECT_GT(hint, 50u);
            EXPECT_EQ(dropdown.GetComponent<UIDropdownComponent>().m_FontAsset, Font::GetDefault());
            EXPECT_EQ(field.GetComponent<UIInputFieldComponent>().m_FontAsset, Font::GetDefault());
            EXPECT_EQ(placeholder.GetComponent<UIInputFieldComponent>().m_FontAsset, Font::GetDefault());
        }

        void Capture(u32 width, u32 height, const std::string& cell)
        {
            ResizeRenderTarget(width, height);
            const auto scale = std::min(static_cast<f32>(width) / 1280, static_cast<f32>(height) / 720);
            SyntheticInput::SetMousePosition(glm::vec2(1240, 670) * scale);
            RunFrames(3);
            std::vector<u8> off, repeat, on;
            u32 w = 0, h = 0;
            ASSERT_TRUE(ReadbackComposite(off, w, h));
            ASSERT_EQ(w, width);
            ASSERT_EQ(h, height);
            RunFrames(2);
            ASSERT_TRUE(ReadbackComposite(repeat, w, h));
            ASSERT_EQ(w, width);
            ASSERT_EQ(h, height);
            ASSERT_EQ(off.size(), repeat.size());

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
            const auto theme = UITheme::Parse(R"(Styles:
  Surface: {Background: [0, 0, 0, 1], Border: [1, 0, 1, 1], BorderWidth: 12}
  Meter: {Accent: [1, 0, 1, 1], Segments: 2, SegmentGap: 24}
)");
            ASSERT_TRUE(theme);
            const auto handle = AssetManager::AddMemoryOnlyAsset(theme);
            const auto styled = [&](f32 x, const char* style)
            {
                auto item = AddWidget(canvas, { x, 40 }, { 80, 48 });
                auto& binding = item.GetComponent<UIDataComponent>();
                binding.m_Source.clear();
                binding.m_Theme = handle;
                binding.m_Style = style;
                return item;
            };
            auto panel = styled(330, "Surface");
            panel.AddComponent<UIPanelComponent>();
            auto button = styled(430, "Surface");
            button.AddComponent<UIButtonComponent>();
            auto meter = styled(530, "Meter");
            meter.AddComponent<UIProgressBarComponent>().m_Value = 1.0f;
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
            auto viewport = AddWidget(canvas, { 650, 20 }, { 200, 80 });
            viewport.GetComponent<UIDataComponent>().m_Source.clear();
            viewport.AddComponent<UIScrollViewComponent>().m_ShowVerticalScrollbar = false;
            auto dropdown = AddWidget(viewport, { 0, 0 }, { 180, 30 });
            auto& menu = dropdown.AddComponent<UIDropdownComponent>();
            menu.m_BackgroundColor = { 1, 0, 0, 1 };
            menu.m_Options.SetNum(2);
            menu.m_Options[0].m_Label = "North";
            menu.m_Options[1].m_Label = "South";
            menu.m_SelectedIndex = 1;
            menu.m_IsOpen = true;
            auto field = AddWidget(canvas, { 880, 20 }, { 160, 36 });
            field.GetComponent<UIDataComponent>().m_Source.clear();
            field.AddComponent<UIInputFieldComponent>().m_Text = "Station";
            auto empty = AddWidget(canvas, { 1060, 20 }, { 160, 36 });
            empty.GetComponent<UIDataComponent>().m_Source.clear();
            auto& placeholder = empty.AddComponent<UIInputFieldComponent>();
            placeholder.m_Placeholder = "Search";
            placeholder.m_PlaceholderColor = { 1, 1, 1, 1 };
            // Only the suffix has ink. Prefix fitting would hide the edit.
            auto overflow = AddWidget(canvas, { 880, 68 }, { 160, 36 });
            overflow.GetComponent<UIDataComponent>().m_Source.clear();
            overflow.AddComponent<UIInputFieldComponent>().m_Text = std::string(64, ' ') + "TAIL";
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
            ASSERT_EQ(on.size(), static_cast<sizet>(w) * h * 4);
            // Sample nine canvas units inside each border and into the gap.
            // At double scale an unscaled border or gap misses these pixels.
            const auto magenta = [&](u32 x)
            {
                const auto row = h - 1 - static_cast<u32>(64 * scale);
                const auto i = (static_cast<sizet>(row) * w + static_cast<u32>(x * scale)) * 4;
                return on[i] > 170 && on[i + 1] < 100 && on[i + 2] > 170;
            };
            EXPECT_TRUE(magenta(339));
            EXPECT_FALSE(magenta(370));
            EXPECT_TRUE(magenta(439));
            EXPECT_FALSE(magenta(470));
            EXPECT_TRUE(magenta(544));
            EXPECT_FALSE(magenta(561));
            EXPECT_TRUE(magenta(596));
            EXPECT_FLOAT_EQ(panel.GetComponent<UIPanelComponent>().m_BorderWidth, 0.0f);
            EXPECT_FLOAT_EQ(button.GetComponent<UIButtonComponent>().m_BorderWidth, 0.0f);
            EXPECT_EQ(meter.GetComponent<UIProgressBarComponent>().m_Segments, 1);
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

            // Both plots are isolated from the table, HUD and tooltip. Measure
            // each plot's own background noise before looking for its accent.
            const auto checkChart = [&](const std::string& name, u32 top, u32 bottom)
            {
                const auto crop = [&](const std::vector<u8>& pixels)
                {
                    std::vector<u8> region;
                    const auto left = static_cast<u32>(650 * scale);
                    const auto right = static_cast<u32>(1200 * scale);
                    const auto start = static_cast<u32>(top * scale);
                    const auto end = static_cast<u32>(bottom * scale);
                    region.reserve(static_cast<sizet>(right - left) * (end - start) * 4);
                    for (u32 y = start; y < end; ++y)
                    {
                        const auto row = pixels.data() + static_cast<sizet>(h - 1 - y) * w * 4;
                        region.insert(region.end(), row + left * 4, row + right * 4);
                    }
                    return region;
                };
                const auto before = crop(off);
                const auto after = crop(on);
                const auto noise = VisualEvidence::Rgba8Rmse(before, crop(repeat));
                VisualEvidence::ExpectCapturesAreDistinct({ before, after }, { name + " off", name + " on" }, noise);
                VisualEvidence::ExpectFrameHasSubject(after, name, [](u32 r, u32 g, u32 b)
                                                      { return b > g + 30 && g > r + 30; });
                std::cout << "[UIData] " << cell << ' ' << name << " noise=" << noise
                          << " RMSE=" << VisualEvidence::Rgba8Rmse(before, after) << '\n';
            };
            checkChart("line", 140, 350);
            checkChart("bars", 390, 560);

            u32 popup = 0, escaped = 0;
            u32 selectedInk = 0, optionInk = 0, fieldInk = 0, placeholderInk = 0, tailInk = 0;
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
                    // Measure white glyphs away from the dropdown arrow. The
                    // red popup and the dark fields alone cannot satisfy this.
                    if (on[i] > 170 && on[i + 1] > 170 && on[i + 2] > 170)
                    {
                        if (px > 652 && px < 795 && py > 21 && py < 49)
                            ++selectedInk;
                        if (px > 652 && px < 795 && py > 51 && py < 79)
                            ++optionInk;
                        if (px > 881 && px < 1039 && py > 21 && py < 55)
                            ++fieldInk;
                        if (px > 1061 && px < 1219 && py > 21 && py < 55)
                            ++placeholderInk;
                        if (px > 980 && px < 1036 && py > 70 && py < 94)
                            ++tailInk;
                    }
                    if (px > 660 && px < 810 && on[i] > 200 && on[i + 1] < 30 && on[i + 2] < 30)
                    {
                        if (py > 80 && py < 99)
                            ++popup;
                        if (py > 101 && py < 110)
                            ++escaped;
                    }
                    if (px > 40 && px < 290 && py > 40 && py < 100 && on[i] > 170)
                        ++ink;
                    if (px > 40 && px < 580 && py > 599 && py < 610 && on[i] > 170)
                        ++clipped;
                    if (px > 1020 && px < 1190 && py > 690 && py < 716)
                        ++tooltip;
                }
            std::cout << "[UIData] " << cell << " changed=" << changed << " HUD ink=" << ink
                      << " leaked ink=" << clipped << " tooltip=" << tooltip << " rows=" << state->Window.Count << '\n';
            std::cout << "[UIData] " << cell << " popup=" << popup << " escaped=" << escaped << '\n';
            std::cout << "[UIData] " << cell << " selected=" << selectedInk << " option=" << optionInk
                      << " field=" << fieldInk << " placeholder=" << placeholderInk << " tail=" << tailInk << '\n';
            EXPECT_GT(selectedInk, 50u);
            EXPECT_GT(optionInk, 50u);
            EXPECT_GT(fieldInk, 50u);
            EXPECT_GT(placeholderInk, 50u);
            EXPECT_GT(tailInk, 50u);
            EXPECT_GT(popup, 100u);
            EXPECT_EQ(escaped, 0u);
            EXPECT_GT(changed, 10000u);
            EXPECT_GT(ink, 20u);
            EXPECT_EQ(clipped, 0u);
            EXPECT_GT(tooltip, 100u);
            if (cell == "Forward_1920x1080_1x_Native")
                CheckThemeFont(dropdown, field, empty, scale);
            GetScene().DestroyEntity(canvas);
        }
    };

    TEST_F(UIDataVisualEvidence, BoundWidgetsAtDisplayResolution)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        // Restoring the project also resets the required game module. Keep the
        // test view registered until every cell has finished publishing rows.
        ProjectIsolation::ScopedProjectRestore project;
        Project::SetAssetManager(Ref<RuntimeAssetManager>::Create(false));
        ProjectIsolation::ScopedMemoryAssetGuard assets;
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
