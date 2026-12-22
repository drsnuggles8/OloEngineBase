#pragma once

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/LaunchProgress.h"
#include "OloEngine/Core/LaunchTimeline.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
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
            const auto* module = UserSettings::IsInstalled() ? GameModuleHost::GetActive() : nullptr;
            const auto* shell = module ? module->GetAppShell() : nullptr;
            const auto style = shell && shell->LoadingStyle ? shell->LoadingStyle(UserSettings::Get().Interface.Theme) : m_InitialStyle;
            const auto colour = [](glm::vec4 value)
            {
                return ImGui::ColorConvertFloat4ToU32({ value.r, value.g, value.b, 1.0f });
            };
            const auto ink = colour(style.Text);
            const auto accent = colour(style.Accent);
            const auto background = colour(style.Background);
            const auto origin = viewport->Pos;
            const auto size = viewport->Size;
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

      private:
        LaunchProgressChannel m_Channel;
        GameLoadingStyle m_InitialStyle;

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
