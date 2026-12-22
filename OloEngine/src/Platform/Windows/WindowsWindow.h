#pragma once

#include "OloEngine/Core/Window.h"
#include "OloEngine/Renderer/GraphicsContext.h"
#include "Platform/GLFW/GLFWDisplayMode.h"

#include <GLFW/glfw3.h>

namespace OloEngine
{
    class WindowsWindow : public Window
    {
      public:
        explicit WindowsWindow(const WindowProps& props);
        ~WindowsWindow() override;

        void OnUpdate() override;
        void PollEvents() override;
        void SwapBuffers() override;

        [[nodiscard("Store this!")]] unsigned int GetWidth() const noexcept override
        {
            return m_Data.Width;
        }
        [[nodiscard("Store this!")]] unsigned int GetHeight() const noexcept override
        {
            return m_Data.Height;
        }

        // Add framebuffer size methods
        [[nodiscard("Store this!")]] unsigned int GetFramebufferWidth() const override;
        [[nodiscard("Store this!")]] unsigned int GetFramebufferHeight() const override;

        // Window attributes
        void SetEventCallback(const EventCallbackFn& callback) override
        {
            m_Data.EventCallback = callback;
        }
        void SetVSync(bool enabled) override;
        [[nodiscard("Store this!")]] bool IsVSync() const override
        {
            return m_Data.VSync;
        }

        [[nodiscard("Store this!")]] void* GetNativeWindow() const noexcept override
        {
            return m_Window;
        }

        [[nodiscard("Store this!")]] GraphicsContext* GetGraphicsContext() const noexcept override
        {
            return m_Context.get();
        }

        void SetTitle(const std::string& title) override;
        [[nodiscard]] const std::string& GetTitle() const override
        {
            return m_Data.Title;
        }

        bool SetDisplayMode(const DisplayModeRequest& request) override;
        [[nodiscard]] WindowMode GetWindowMode() const override
        {
            return m_Mode;
        }
        [[nodiscard]] TArray<VideoMode> GetVideoModes() const override;
        [[nodiscard]] VideoMode GetDesktopMode() const override;
        [[nodiscard]] VideoMode GetCurrentVideoMode() const override;

      private:
        virtual void Init(const WindowProps& props);
        virtual void Shutdown();

      private:
        GLFWwindow* m_Window{};
        bool m_StartupPainter = false;
        bool m_StartupPainted = false;
        Scope<GraphicsContext> m_Context;

        struct WindowData
        {
            std::string Title;
            unsigned int Width{};
            unsigned int Height{};
            bool VSync{};

            EventCallbackFn EventCallback;
        };

        WindowData m_Data;
        WindowMode m_Mode = WindowMode::Windowed;
        GLFWDisplay::DisplayState m_Display;
    };

} // namespace OloEngine
