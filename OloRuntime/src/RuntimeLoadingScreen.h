#pragma once

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/ImGui/ImGuiLayer.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Renderer/Texture.h"
#include <algorithm>
#include <cfloat>
#include <fmt/format.h>
#include "Platform/OpenGL/OpenGLContext.h"

#include <imgui.h>

namespace OloEngine
{
    // One presenter, always on the game/context thread. During Application
    // construction the native painter and boot shader cover startup. Once ImGui is attached
    // we can draw even before a scene or render graph exists.
    class RuntimeLoadingScreen
    {
      public:
        explicit RuntimeLoadingScreen(std::string_view initialTheme = {})
        {
            if (const auto* module = GameModuleHost::GetLinked())
            {
                if (const auto* shell = module->GetAppShell(); shell && shell->LoadingStyle)
                    m_InitialStyle = shell->LoadingStyle(initialTheme);
            }
            m_Channel.Present = [this]()
            { Present(); };
            m_Channel.PresenterReady = []()
            {
                auto* app = Application::TryGet();
                return app && app->GetImGuiLayer();
            };
            LaunchProgressChannel::Active = &m_Channel;
        }

        void Draw() const
        {
            const auto progress = m_Channel.Read();
            auto* const viewport = ImGui::GetMainViewport();
            auto* draw = ImGui::GetForegroundDrawList(viewport);
            const auto& app = Application::Get();
            const auto& title = app.GetSpecification().Name;
            const auto style = Style();
            const auto colour = [](glm::vec4 value)
            {
                return ImGui::ColorConvertFloat4ToU32({ value.r, value.g, value.b, 1.0f });
            };
            const auto ink = colour(style.Text);
            const auto accent = colour(style.Accent);
            const auto background = colour(style.Background);
            const auto origin = viewport->Pos;
            const auto size = viewport->Size;
            if (m_Picture)
            {
                if (const u64 picture = ImGuiLayer::GetTextureID(*m_Picture); picture != 0 && size.x > 0.0f && size.y > 0.0f)
                {
                    DrawPicture(*draw, picture, style, progress, origin, size);
                    LaunchTimeline::Drawn(LaunchTimeline::Frame::Loading);
                    return;
                }
            }
            const auto centre = viewport->GetCenter();
            const float scale = std::min(size.x / 640.0f, std::min(size.y / 300.0f, ImGui::GetFontSize() / 16.0f));
            if (scale <= 0.0f)
                return;
            const auto point = [&](float x, float y)
            {
                return ImVec2(centre.x + scale * x, centre.y + scale * y);
            };
            draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), background);
            draw->AddRectFilled(point(-280, -100), point(280, 100), colour(style.Surface), style.Radius * scale);
            draw->AddRectFilled(point(-244, -60), point(-238, -26), accent, 2 * scale);
            draw->AddText(ImGui::GetFont(), 32 * scale, point(-220, -60), ink, title.c_str());
            draw->AddText(ImGui::GetFont(), 17 * scale, point(-244, 4), ink, progress.Label);
            const auto count = fmt::format("{} / {}", progress.Completed, progress.Total);
            const float width = ImGui::GetFont()->CalcTextSizeA(17 * scale, FLT_MAX, 0, count.c_str()).x;
            const auto right = point(244, 4);
            draw->AddText(ImGui::GetFont(), 17 * scale, { right.x - width, right.y }, ink, count.c_str());
            draw->AddRectFilled(point(-244, 46), point(244, 54), background, 4 * scale);
            draw->AddRectFilled(point(-244, 46), point(-244 + progress.Fraction() * 488, 54), accent, 4 * scale);
            LaunchTimeline::Drawn(LaunchTimeline::Frame::Loading);
        }

        // Reads the game's loading picture, once. Only where a texture may be created: never while a
        // frame draws.
        void LoadPicture()
        {
            if (m_Picture || m_PictureTried)
                return;
            const auto file = Style().Picture;
            if (file.empty())
                return;
            m_PictureTried = true;
            // Plain, not sRGB: ImGui draws display colours, and so are the picture's.
            m_Picture = Texture2D::Create(file.string());
            if (!m_Picture || !m_Picture->IsLoaded())
            {
                OLO_CORE_ERROR("[Runtime] The loading picture {} could not be read; the plain loading panel is shown", file.string());
                m_Picture = nullptr;
            }
        }
        // The picture outlives the screen that showed it: ImGui draws a frame after the frame was
        // described, and the next loading screen shows the same one.
        [[nodiscard]] Ref<Texture2D> GetPicture() const
        {
            return m_Picture;
        }
        void SetPicture(Ref<Texture2D> picture)
        {
            m_Picture = std::move(picture);
        }

      private:
        LaunchProgressChannel m_Channel;
        GameLoadingStyle m_InitialStyle;
        Ref<Texture2D> m_Picture;
        bool m_PictureTried = false;

        [[nodiscard]] GameLoadingStyle Style() const
        {
            const auto* module = UserSettings::IsInstalled() ? GameModuleHost::GetActive() : nullptr;
            const auto* shell = module ? module->GetAppShell() : nullptr;
            return shell && shell->LoadingStyle ? shell->LoadingStyle(UserSettings::Get().Interface.Theme) : m_InitialStyle;
        }

        // The picture over the whole screen with the progress on its band.
        void DrawPicture(ImDrawList& draw, const u64 picture, const GameLoadingStyle& style, const LaunchProgress& progress, const ImVec2 origin,
                         const ImVec2 size) const
        {
            const auto colour = [](const glm::vec4& value)
            { return ImGui::ColorConvertFloat4ToU32({ value.r, value.g, value.b, value.a }); };
            const f32 width = static_cast<f32>(std::max(1u, m_Picture->GetWidth()));
            const f32 height = static_cast<f32>(std::max(1u, m_Picture->GetHeight()));
            const f32 cover = std::max(size.x / width, size.y / height);
            const ImVec2 drawn(width * cover, height * cover);
            // Centred, and standing on the screen's lower edge: the band is never cut off.
            const ImVec2 min(origin.x + (size.x - drawn.x) * 0.5f, origin.y + size.y - drawn.y);
            // A picture from a file lies upside down in its texture on both backends (ImGuiLayer.h).
            draw.AddImage(static_cast<ImTextureID>(picture), min, ImVec2(min.x + drawn.x, min.y + drawn.y), ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));

            const f32 left = std::max(min.x + style.PictureBand.x * drawn.x, origin.x + 16.0f);
            const f32 right = std::min(min.x + style.PictureBand.z * drawn.x, origin.x + size.x - 16.0f);
            const f32 top = min.y + style.PictureBand.y * drawn.y;
            const f32 tall = (style.PictureBand.w - style.PictureBand.y) * drawn.y;
            if (right <= left || tall <= 0.0f)
                return;
            const f32 text = tall * 0.34f;
            const auto ink = colour(style.PictureText);
            draw.AddText(ImGui::GetFont(), text, ImVec2(left, top + tall * 0.12f), ink, progress.Label);
            const auto count = fmt::format("{} / {}", progress.Completed, progress.Total);
            const f32 countWidth = ImGui::GetFont()->CalcTextSizeA(text, FLT_MAX, 0.0f, count.c_str()).x;
            draw.AddText(ImGui::GetFont(), text, ImVec2(right - countWidth, top + tall * 0.12f), ink, count.c_str());
            const f32 barTop = top + tall * 0.66f;
            const f32 bar = std::max(4.0f, tall * 0.09f);
            draw.AddRectFilled(ImVec2(left, barTop), ImVec2(right, barTop + bar), colour(style.PictureTrack), bar * 0.5f);
            draw.AddRectFilled(ImVec2(left, barTop), ImVec2(left + (right - left) * progress.Fraction(), barTop + bar), colour(style.PictureAccent), bar * 0.5f);
        }

        void Present()
        {
            auto* instance = Application::TryGet();
            if (!instance || !instance->PumpLoadingEvents() || !instance->GetImGuiLayer())
                return;
            auto& app = *instance;
            auto& window = app.GetWindow();
            auto* context = window.GetGraphicsContext();
            if (!context || !window.GetFramebufferWidth() || !window.GetFramebufferHeight())
                return;
            // ImGui is attached after the renderer, so a texture can be made from here on. Not inside a
            // Vulkan frame that is being recorded.
            if (!context->DrivesFrameRendering() || !app.IsRecordingFrame())
                LoadPicture();

            const auto draw = [this]()
            {
                ImGuiLayer::Begin();
                Draw();
                ImGuiLayer::End();
            };
            if (!context->DrivesFrameRendering())
            {
                if (!m_Channel.NeedsRedraw())
                    return;
                const LaunchTimeline::ScopedActivity panel(LaunchTimeline::Activity::Panel);
                OpenGLContext::DrawLoadingFrame(draw);
                window.SwapBuffers();
                m_Channel.DidRedraw();
                return;
            }
            // Vulkan owns the acquired image during an update. Never nest
            // another acquire. The ordinary ImGui pass draws the latest step.
            if (app.IsRecordingFrame())
                return;
            struct Restore
            {
                GraphicsContext* Context;
                GraphicsContext::FrameRenderCallback Callback;
                ~Restore()
                {
                    Context->SetFrameRenderCallback(std::move(Callback));
                }
            } restore{ context, context->ExchangeFrameRenderCallback([&](const GraphicsContext::FrameRenderTarget& target)
                                                                     {
                                                                         if (!target.Width || !target.Height)
                                                                             return false;
                                                                         draw();
                                                                         return false; // The Vulkan overlay owns the clear and present transition.
                                                                     }) };
            window.SwapBuffers();
        }
    };
} // namespace OloEngine
