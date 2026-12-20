#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/WindowMode.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Events/Event.h"
#include "OloEngine/Renderer/GraphicsContext.h"

#include <sstream>
#include <string_view>
#include <utility>

namespace OloEngine
{
    struct WindowProps
    {
        std::string Title;
        u32 Width;
        u32 Height;
        bool Visible = true;
        // The mode the window is created in. Width/Height are the windowed size either way.
        WindowMode Mode = WindowMode::Windowed;
        // The video mode an ExclusiveFullscreen window asks the monitor for; a zero size is the
        // desktop's mode (its rate too, unless RefreshRate names one).
        VideoMode FullscreenMode{};

        explicit WindowProps(std::string title = "OloEngine", const u32 width = 1280, const u32 height = 720,
                             const WindowMode mode = WindowMode::Windowed, const VideoMode fullscreenMode = {})
            : Title(std::move(title)), Width(width), Height(height), Mode(mode), FullscreenMode(fullscreenMode)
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

        // --- Display mode (issue #1759) ---
        // Switch how the window occupies its monitor. Call it between frames (never while a
        // backend is recording the frame). On Windows GLFW delivers the resize callbacks before
        // it returns, so GetWidth/GetHeight hold the new size at once; on X11 the server reports
        // the new size with the next event poll, so they hold it from the next frame. Returns
        // false, with the reason logged, when the mode could not be applied; the window then
        // keeps its previous mode.
        virtual bool SetDisplayMode(const DisplayModeRequest& request) = 0;
        [[nodiscard]] virtual WindowMode GetWindowMode() const = 0;
        // The video modes of the monitor the window is on, largest first, duplicates removed.
        [[nodiscard]] virtual TArray<VideoMode> GetVideoModes() const = 0;
        // That monitor's desktop mode, also while the window holds it in an exclusive mode.
        [[nodiscard]] virtual VideoMode GetDesktopMode() const = 0;
        // That monitor's mode right now: the exclusive mode while the window holds one, else the
        // desktop's.
        [[nodiscard]] virtual VideoMode GetCurrentVideoMode() const = 0;

        static Scope<Window> Create(const WindowProps& props = WindowProps());

      public:
        static f32 s_HighDPIScaleFactor;
    };
} // namespace OloEngine
