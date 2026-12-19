#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Events/Event.h"
#include "OloEngine/Renderer/GraphicsContext.h"

#include <sstream>
#include <utility>

namespace OloEngine
{
    struct WindowProps
    {
        std::string Title;
        u32 Width;
        u32 Height;
        bool Visible = true;

        explicit WindowProps(std::string title = "OloEngine", const u32 width = 1280, const u32 height = 720)
            : Title(std::move(title)), Width(width), Height(height)
        {
        }
    };

    // Interface representing a desktop system based Window
    class Window
    {
      public:
        using EventCallbackFn = std::function<void(Event&)>;

        virtual ~Window() = default;

        virtual void OnUpdate() = 0;
        virtual void PollEvents() = 0;
        virtual void SwapBuffers() = 0;

        [[nodiscard("Store this!")]] virtual u32 GetWidth() const = 0;
        [[nodiscard("Store this!")]] virtual u32 GetHeight() const = 0;

        // Add new methods for framebuffer size
        virtual u32 GetFramebufferWidth() const = 0;
        virtual u32 GetFramebufferHeight() const = 0;

        // Window attributes
        virtual void SetEventCallback(const EventCallbackFn& callback) = 0;
        virtual void SetVSync(bool enabled) = 0;
        [[nodiscard("Store this!")]] virtual bool IsVSync() const = 0;

        [[nodiscard("Store this!")]] virtual void* GetNativeWindow() const = 0;

        // The window's rendering context. Non-owning; null only before Init.
        // Needed by the frame-render seam (#691): a backend whose swap
        // path owns frame recording is handed the frame's work through
        // GraphicsContext::SetFrameRenderCallback.
        [[nodiscard("Store this!")]] virtual GraphicsContext* GetGraphicsContext() const = 0;

        virtual void SetTitle(const std::string& title) = 0;
        // The title last set (or the one the window was created with).
        [[nodiscard]] virtual const std::string& GetTitle() const = 0;

        static Scope<Window> Create(const WindowProps& props = WindowProps());

      public:
        static f32 s_HighDPIScaleFactor;
    };
} // namespace OloEngine
