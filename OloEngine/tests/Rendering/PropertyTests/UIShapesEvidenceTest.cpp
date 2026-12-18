// OLO_TEST_LAYER: L8
#include "OloEnginePCH.h"
#include "RendererAttachedTest.h"
#include "RenderPropertyTest.h"
#include "TestRenderBackend.h"

#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/UI/UITheme.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <vector>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

namespace OloEngine::Tests
{
    namespace
    {
        struct CardPath
        {
            RenderingPath Path;
            const char* Name;
        };
        constexpr CardPath Paths[] = {
            { RenderingPath::Forward, "Forward" },
            { RenderingPath::ForwardPlus, "ForwardPlus" },
            { RenderingPath::Deferred, "Deferred" }
        };

        constexpr glm::vec4 Ink{ 0.92f, 0.95f, 0.98f, 1 };
        constexpr glm::vec4 Muted{ 0.62f, 0.72f, 0.81f, 1 };
        constexpr glm::vec4 Frost{ 0.66f, 0.81f, 0.94f, 0.24f };
        constexpr glm::vec4 Recess{ 0.08f, 0.11f, 0.14f, 1 };
        constexpr glm::vec4 Amber{ 0.95f, 0.68f, 0.16f, 1 };
        constexpr glm::vec4 Cyan{ 0.34f, 0.71f, 0.91f, 1 };
        constexpr glm::vec4 Red{ 1, 0.54f, 0.54f, 1 };

        bool Enabled(const char* key)
        {
            const char* value = std::getenv(key);
            return value && std::string_view(value) == "1";
        }
    } // namespace

    class UIShapesEvidenceTest : public RendererAttachedTest, public ::testing::WithParamInterface<CardPath>
    {
      protected:
        // Scene YAML is emitted in UUID order. Keep the fixture's painter
        // order stable when opening the exported scene in a fresh project.
        u64 m_NextWidgetID = 207800;
        Entity m_Canvas;
        Entity m_Bar;
        const u32 m_Scale = Enabled("OLO_UI_4K") ? 2 : 1;

        bool RunsInVulkanProcess() const override
        {
            return true;
        }

        Entity Widget(const char* name, f32 x, f32 y, f32 width, f32 height)
        {
            Entity entity = GetScene().CreateEntityWithUUID(UUID(m_NextWidgetID++), name);
            entity.SetParent(m_Canvas);
            auto& rect = entity.AddComponent<UIRectTransformComponent>();
            rect.m_AnchorMin = rect.m_AnchorMax = rect.m_Pivot = glm::vec2(0);
            rect.m_AnchoredPosition = { x, y };
            rect.m_SizeDelta = { width, height };
            return entity;
        }

        UIPanelComponent& Panel(f32 x, f32 y, f32 w, f32 h, glm::vec4 color, f32 radius, glm::vec4 border = Frost)
        {
            auto& panel = Widget("Surface", x, y, w, h).AddComponent<UIPanelComponent>();
            panel.m_BackgroundColor = color;
            panel.m_CornerRadii = glm::vec4(radius);
            panel.m_BorderColor = border;
            panel.m_BorderWidth = 1;
            return panel;
        }

        void Label(const char* value, f32 x, f32 y, f32 width, f32 size, glm::vec4 color, bool center = false)
        {
            auto& label = Widget(value, x, y, width, size + 4).AddComponent<UITextComponent>();
            label.m_Text = value;
            label.m_FontSize = size;
            label.m_Color = color;
            label.m_Alignment = center ? UITextAlignment::MiddleCenter : UITextAlignment::MiddleLeft;
        }

        void Icon(const char* name, f32 x, f32 y, f32 size, glm::vec4 color)
        {
            auto& icon = Widget(name, x, y, size, size).AddComponent<UIImageComponent>();
            icon.m_IconName = name;
            icon.m_Color = color;
        }

        void Switch(f32 x, const char* label, const char* icon, const char* key, glm::vec4 color, bool active, bool enabled)
        {
            auto& button = Widget(label, x, 191, 112, 74).AddComponent<UIButtonComponent>();
            button.m_CornerRadii = glm::vec4(6);
            button.m_NormalColor = { 0.12f, 0.18f, 0.24f, 1 };
            button.m_SelectedColor = { 0.30f, 0.27f, 0.20f, 1 };
            button.m_DisabledColor = { 0.10f, 0.15f, 0.19f, 1 };
            button.m_BorderColor = active ? Amber : Frost;
            button.m_BorderWidth = 1;
            button.m_Selected = active;
            button.m_Interactable = enabled;
            Panel(x + 2, 192, 108, 3, color, 1, color);
            Panel(x + 45, 201, 22, 22, active ? Amber : Recess, 11, color);
            Icon(icon, x + 49, 205, 14, active ? Recess : color);
            Label(label, x, 222, 112, 16, active ? Amber : (enabled ? Ink : Muted), true);
            Label(key, x, 242, 112, 12, Muted, true);
        }

        void Metric(f32 x, const char* title, const char* value, const char* hint)
        {
            Panel(x, 459, 112, 66, Recess, 6);
            Label(title, x + 10, 465, 92, 12, Muted);
            Label(value, x + 10, 481, 92, 17, Ink);
            Label(hint, x + 10, 500, 94, 12, Muted);
        }

        void BuildScene() override
        {
            GetScene().SetRenderingPath(GetParam().Path);
            GetScene().CreateEntity("Camera").AddComponent<CameraComponent>().Primary = true;
            EnableRendering(1920 * m_Scale, 1080 * m_Scale);
            m_Canvas = GetScene().CreateEntity("Glacier Instrument");
            m_Canvas.AddComponent<UICanvasComponent>().m_ScaleMode = UICanvasScaleMode::ScaleWithScreenSize;
            auto& canvasRect = m_Canvas.AddComponent<UIRectTransformComponent>();
            canvasRect.m_AnchorMin = glm::vec2(0);
            canvasRect.m_AnchorMax = glm::vec2(1);
            canvasRect.m_SizeDelta = glm::vec2(0);

            auto& sky = Panel(0, 0, 1920, 1080, { 0.72f, 0.79f, 0.84f, 1 }, 0);
            sky.m_Gradient = true;
            sky.m_GradientEnd = { 0.94f, 0.97f, 0.99f, 1 };
            auto& card = Panel(1522, 78, 382, 654, { 0.06f, 0.095f, 0.135f, 0.84f }, 10);
            card.m_ShadowColor = { 0, 0, 0, 0.45f };
            card.m_ShadowOffset = { 0, 9 };
            card.m_ShadowBlur = 28;
            Label("L I F T   # 1   /   T E L E M E T R Y", 1538, 89, 310, 12, Cyan);
            Label("Valley lift", 1538, 103, 310, 22, Ink);
            Label("Rope tow, built 1950  /  Build cost 2,340", 1538, 128, 325, 14, Muted);
            Panel(1860, 104, 28, 28, Recess, 6);
            Icon("close", 1867, 111, 14, Muted);
            Panel(1523, 156, 380, 1, Frost, 0);
            Label("OPERATING STATE", 1538, 168, 350, 13, Muted);
            Switch(1538, "Closed", "stop", "Ctrl+L", Red, false, true);
            Switch(1657, "Test", "test", "Ctrl+T", Amber, true, true);
            Switch(1776, "Open", "open", "Ctrl+G", { 0.19f, 0.42f, 0.34f, 1 }, false, false);
            Panel(1538, 272, 350, 25, Recess, 4);
            Panel(1538, 272, 2, 25, Cyan, 0, Cyan);
            Label("Open unavailable until test passes and return piste is open.", 1549, 276, 335, 13, Muted);
            Panel(1538, 309, 350, 72, { 0.26f, 0.25f, 0.21f, 1 }, 6, Amber);
            Icon("test", 1549, 320, 14, Amber);
            Label("Test run in progress", 1568, 316, 165, 15, Amber);
            Label("18 sim s left  /  64 %", 1740, 316, 142, 14, Amber);
            m_Bar = Widget("Progress", 1550, 342, 326, 8);
            auto& bar = m_Bar.AddComponent<UIProgressBarComponent>();
            const auto theme = UITheme::Parse("Styles: {TestRun: {Segments: 18, SegmentGap: 1, CornerRadius: 2}}");
            ASSERT_TRUE(theme);
            theme->Styles().at("TestRun").Shape.Apply(bar);
            bar.m_Value = 0.64f;
            bar.m_BackgroundColor = Recess;
            bar.m_FillColor = Amber;
            Label("Carriers cycling empty / no public riders during test", 1550, 354, 324, 13, Muted);
            Panel(1538, 393, 350, 54, { 0.29f, 0.20f, 0.23f, 1 }, 6, Red);
            Label("!  Return piste: closed", 1550, 400, 190, 15, Red);
            Label("Valley Run #1 connected to base", 1550, 421, 195, 13, Muted);
            Panel(1750, 406, 126, 28, Cyan, 0).m_Pill = true;
            Label("Open return piste", 1750, 411, 126, 14, Recess, true);
            Metric(1538, "RIDERS", "0 / 600", "per hour");
            Metric(1657, "QUEUE", "0 skiers", "wait 0 min");
            Metric(1776, "LINE", "180 m", "42 m rise / 30 kW");
            Panel(1538, 537, 350, 129, Recess, 6);
            Label("OPERATORS & WAGES", 1550, 546, 320, 13, Muted);
            Label("Assigned staff", 1550, 568, 150, 15, Ink);
            Label("1 on duty  /  1 hired", 1740, 568, 140, 14, Ink);
            Label("Resort operator limit", 1550, 598, 210, 15, Ink);
            Panel(1770, 595, 106, 26, { 0.05f, 0.08f, 0.10f, 1 }, 13);
            Panel(1801, 597, 44, 22, { 0.10f, 0.18f, 0.24f, 1 }, 11, Cyan);
            Label("-      Auto      +", 1770, 599, 106, 14, Cyan, true);
            Label("Wage  12 / hr per operator", 1550, 637, 215, 14, Muted);
            Label("Running today  18", 1754, 637, 125, 14, Muted);
            Panel(1523, 680, 380, 51, Recess, 0).m_CornerRadii = { 0, 0, 10, 10 };
            Label("First opening ends the undo refund.", 1538, 688, 235, 13, Muted);
            Label("Esc closes panel", 1538, 704, 235, 13, Muted);
            Panel(1787, 691, 101, 30, { 0.22f, 0.14f, 0.16f, 1 }, 15, Red);
            Icon("demolish", 1799, 699, 14, Red);
            Label("Demolish", 1820, 696, 66, 15, Red);
        }

        void Capture(bool play, bool filled)
        {
            m_Bar.GetComponent<UIProgressBarComponent>().m_Value = filled ? 0.64f : 0;
            EditorCamera camera(60.0f, 16.0f / 9.0f, 0.05f, 1000.0f);
            camera.SetViewportSize(1920.0f * m_Scale, 1080.0f * m_Scale);
            camera.SetPose({ 0, 2, 8 }, 0, 0);
            if (play)
                RunFrames(3);
            else
                RunEditorFrames(camera, 3);
            std::vector<u8> pixels;
            u32 width = 0, height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, 1920 * m_Scale);
            ASSERT_EQ(height, 1080 * m_Scale);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(width) * height * 4);
            const auto stride = width * 4;
            std::vector<u8> top(pixels.size());
            for (u32 y = 0; y < height; ++y)
                std::copy_n(pixels.data() + (height - y - 1) * stride, stride, top.data() + y * stride);
            const auto name = TestRenderBackend::EvidenceName(filled ? "Instrument" : "InstrumentOff") + GetParam().Name +
                              (play ? "_Play_" : "_Edit_") + std::to_string(height);
            const auto destination = std::filesystem::path("assets/tests/visual") / (name + ".png");
            std::filesystem::create_directories(destination.parent_path());
            ASSERT_NE(stbi_write_png(destination.string().c_str(), width, height, 4, top.data(), stride), 0);
            u32 gold = 0;
            for (u32 y = 342 * m_Scale; y < 350 * m_Scale; ++y)
                for (u32 x = 1550 * m_Scale; x < 1876 * m_Scale; ++x)
                {
                    const auto i = y * stride + x * 4;
                    if (top[i] > 170 && top[i + 1] > 100 && top[i + 2] < 100)
                        ++gold;
                }
            std::cout << name << " amber bar pixels " << gold << '\n';
            if (filled)
                EXPECT_GT(gold, 800 * m_Scale * m_Scale);
            else
                EXPECT_EQ(gold, 0u);
        }

        void CheckLabelOcclusion()
        {
            // Draw matching labels before and after the opaque panel. Magenta
            // distinguishes glyphs from both the panel and the bright sky.
            constexpr glm::vec4 ink{ 1, 0, 1, 1 };
            Label("Lift", 100, 100, 120, 32, ink);
            Panel(80, 80, 320, 80, Recess, 6);
            Label("Lift", 240, 100, 120, 32, ink);
            RunFrames(3);
            std::vector<u8> pixels;
            u32 width = 0, height = 0;
            ASSERT_TRUE(ReadbackComposite(pixels, width, height));
            ASSERT_EQ(width, 1920 * m_Scale);
            ASSERT_EQ(height, 1080 * m_Scale);
            ASSERT_EQ(pixels.size(), static_cast<sizet>(width) * height * 4);
            const auto inkPixels = [&](u32 left)
            {
                u32 count = 0;
                for (u32 y = 100 * m_Scale; y < 136 * m_Scale; ++y)
                {
                    for (u32 x = left * m_Scale; x < (left + 120) * m_Scale; ++x)
                    {
                        const auto i = ((height - 1 - y) * width + x) * 4;
                        if (pixels[i] > 170 && pixels[i + 1] < 100 && pixels[i + 2] > 170)
                        {
                            ++count;
                        }
                    }
                }
                return count;
            };
            const auto visible = inkPixels(240);
            const auto covered = inkPixels(100);
            std::cout << GetParam().Name << " label pixels visible=" << visible << " covered=" << covered << '\n';
            EXPECT_GT(visible, 50u);
            EXPECT_EQ(covered, 0u);
        }

        void MeasureBusyHud()
        {
            for (int i = 0; i < 32; ++i)
            {
                const f32 y = 70.0f + i * 30.0f;
                Panel(20, y, 380, 28, Recess, 6);
                Icon("lift", 26, y + 4, 20, Cyan);
                Label("Valley lift", 52, y + 4, 100, 15, Ink);
                auto& bar = Widget("Load", 160, y + 10, 224, 8).AddComponent<UIProgressBarComponent>();
                bar.m_Segments = 16;
                bar.m_Value = 0.64f;
            }
            RunFrames(30);
            auto& pool = GPUPassTimerPool::GetInstance();
            auto previous = pool.GetLastFrameTimings().FrameNumber;
            std::vector<f64> samples;
            for (int i = 0; i < 180 && samples.size() < 120; ++i)
            {
                RunFrames(1);
                const auto frame = pool.GetLastFrameTimings();
                if (frame.FrameNumber <= previous || frame.IsStale() || !frame.Frame.IsValid())
                    continue;
                previous = frame.FrameNumber;
                for (const auto& pass : frame.Passes)
                    if (pass.Name.ToView() == "UICompositePass" && pass.Sample.IsValid() && !pass.IsSubPass)
                        samples.push_back(pass.Sample.ValueOr(0));
            }
            ASSERT_EQ(samples.size(), 120u);
            std::ranges::sort(samples);
            std::cout << TestRenderBackend::EvidenceName("Instrument") << GetParam().Name
                      << " busy HUD UICompositePass 1080p n=120 median_ms=" << (samples[59] + samples[60]) / 2
                      << " p95_ms=" << samples[113] << '\n';
        }
    };

    TEST_P(UIShapesEvidenceTest, SelectedLiftCard)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        auto& settings = Renderer3D::GetRendererSettings();
        settings.Path = GetParam().Path;
        settings.EditorDebugDrawsEnabled = false;
        Renderer3D::ApplyRendererSettings();
        if (const char* path = std::getenv("OLO_UI_EXPORT_SCENE"); path && *path)
        {
            ASSERT_TRUE(SceneSerializer(GetSceneRef()).Serialize(path));
        }
        for (bool play : { false, true })
        {
            Capture(play, false);
            Capture(play, true);
        }
        if (m_Scale == 1 && Enabled("OLO_UI_TIMING"))
            MeasureBusyHud();
        CheckLabelOcclusion();
    }

    INSTANTIATE_TEST_SUITE_P(AllPaths, UIShapesEvidenceTest, ::testing::ValuesIn(Paths),
                             [](const ::testing::TestParamInfo<CardPath>& info)
                             { return std::string(info.param.Name); });
} // namespace OloEngine::Tests
