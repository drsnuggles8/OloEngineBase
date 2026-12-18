#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Events/Event.h"
#include "OloEngine/Renderer/GraphicsContext.h"

#include <sstream>
#include <string_view>
#include <utility>

namespace OloEngine
{
    // How the window occupies its monitor (issue #1759).
    //   Windowed              a decorated window of the requested size, centred on its monitor.
    //   BorderlessFullscreen  an undecorated window covering the whole monitor at the desktop's
    //                         own mode ("fullscreen windowed"): alt-tab and other windows work
    //                         and the monitor never changes mode.
    //   ExclusiveFullscreen   the monitor is switched to the requested video mode and the window
    //                         owns it (GLFW full-screen window).
    enum class WindowMode : u8
    {
        Windowed,
        BorderlessFullscreen,
        ExclusiveFullscreen
    };

    [[nodiscard]] std::string_view ToString(WindowMode mode) noexcept;
    // The token ToString writes; false (and `out` untouched) for anything else.
    [[nodiscard]] bool TryParseWindowMode(std::string_view token, WindowMode& out) noexcept;

    // One video mode of a monitor. RefreshRate 0 means "the monitor's current rate".
    struct VideoMode
    {
        u32 Width = 0;
        u32 Height = 0;
        u32 RefreshRate = 0;

        [[nodiscard]] bool operator==(const VideoMode&) const = default;
    };

    // What SetDisplayMode is asked for. Width and Height 0 mean "the monitor's desktop mode"
    // (for ExclusiveFullscreen its rate too, unless RefreshRate names one; for Windowed, the
    // window's last windowed size). A size with RefreshRate 0 takes the monitor's choice of rate.
    struct DisplayModeRequest
    {
        WindowMode Mode = WindowMode::Windowed;
        u32 Width = 0;
        u32 Height = 0;
        u32 RefreshRate = 0;
    };

    struct WindowProps
    {
        std::string Title;
        u32 Width;
        u32 Height;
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
        // Switch how the window occupies its monitor. Synchronous: GLFW delivers the resize
        // callbacks before it returns, so call it between frames (never while a backend is
        // recording the frame). Returns false, with the reason logged, when the mode could not
        // be applied; the window then keeps its previous mode.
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
