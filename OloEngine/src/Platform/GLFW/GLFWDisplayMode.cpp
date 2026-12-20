#include "OloEnginePCH.h"
#include "Platform/GLFW/GLFWDisplayMode.h"

#include "OloEngine/Core/Log.h"

#include <GLFW/glfw3.h>

#include <algorithm>

namespace OloEngine
{
    std::string_view ToString(const WindowMode mode) noexcept
    {
        switch (mode)
        {
            case WindowMode::Windowed:
                return "Windowed";
            case WindowMode::BorderlessFullscreen:
                return "Borderless";
            case WindowMode::ExclusiveFullscreen:
                return "Exclusive";
        }
        return "Windowed";
    }

    bool TryParseWindowMode(const std::string_view token, WindowMode& out) noexcept
    {
        for (const auto mode : { WindowMode::Windowed, WindowMode::BorderlessFullscreen, WindowMode::ExclusiveFullscreen })
        {
            if (token == ToString(mode))
            {
                out = mode;
                return true;
            }
        }
        return false;
    }
} // namespace OloEngine

namespace OloEngine::GLFWDisplay
{
    namespace
    {
        struct Rect
        {
            int X = 0;
            int Y = 0;
            int Width = 0;
            int Height = 0;
        };

        [[nodiscard]] int Overlap(const Rect& a, const Rect& b)
        {
            const int w = std::min(a.X + a.Width, b.X + b.Width) - std::max(a.X, b.X);
            const int h = std::min(a.Y + a.Height, b.Y + b.Height) - std::max(a.Y, b.Y);
            return w > 0 && h > 0 ? w * h : 0;
        }

        [[nodiscard]] Rect MonitorRect(GLFWmonitor* monitor)
        {
            Rect rect;
            glfwGetMonitorPos(monitor, &rect.X, &rect.Y);
            if (const GLFWvidmode* mode = glfwGetVideoMode(monitor))
            {
                rect.Width = mode->width;
                rect.Height = mode->height;
            }
            return rect;
        }

        [[nodiscard]] Rect WorkArea(GLFWmonitor* monitor)
        {
            Rect rect;
            glfwGetMonitorWorkarea(monitor, &rect.X, &rect.Y, &rect.Width, &rect.Height);
            if (rect.Width <= 0 || rect.Height <= 0)
                rect = MonitorRect(monitor);
            return rect;
        }

        [[nodiscard]] const char* MonitorName(GLFWmonitor* monitor)
        {
            const char* name = glfwGetMonitorName(monitor);
            return name ? name : "unnamed monitor";
        }
    } // namespace

    GLFWmonitor* MonitorOf(GLFWwindow* window)
    {
        if (GLFWmonitor* fullscreen = glfwGetWindowMonitor(window))
            return fullscreen;

        Rect windowRect;
        glfwGetWindowPos(window, &windowRect.X, &windowRect.Y);
        glfwGetWindowSize(window, &windowRect.Width, &windowRect.Height);

        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        GLFWmonitor* best = nullptr;
        int bestOverlap = 0;
        for (int i = 0; i < count; ++i)
        {
            if (const int overlap = Overlap(windowRect, MonitorRect(monitors[i])); overlap > bestOverlap)
            {
                best = monitors[i];
                bestOverlap = overlap;
            }
        }
        return best ? best : glfwGetPrimaryMonitor();
    }

    TArray<VideoMode> VideoModes(GLFWmonitor* monitor)
    {
        TArray<VideoMode> modes;
        if (!monitor)
            return modes;
        int count = 0;
        const GLFWvidmode* list = glfwGetVideoModes(monitor, &count);
        modes.Reserve(std::max(count, 0));
        for (int i = 0; i < count; ++i)
        {
            if (list[i].width <= 0 || list[i].height <= 0)
                continue;
            modes.Add({ static_cast<u32>(list[i].width), static_cast<u32>(list[i].height), static_cast<u32>(std::max(list[i].refreshRate, 0)) });
        }
        // Largest first; the same size and rate reported at several bit depths is one mode.
        modes.Sort([](const VideoMode& a, const VideoMode& b)
                   {
                       if (a.Width != b.Width)
                           return a.Width > b.Width;
                       if (a.Height != b.Height)
                           return a.Height > b.Height;
                       return a.RefreshRate > b.RefreshRate; });
        TArray<VideoMode> unique;
        unique.Reserve(modes.Num());
        for (const VideoMode& mode : modes)
        {
            if (unique.IsEmpty() || !(unique.Last() == mode))
                unique.Add(mode);
        }
        return unique;
    }

    VideoMode CurrentMode(GLFWmonitor* monitor)
    {
        if (!monitor)
            return {};
        const GLFWvidmode* mode = glfwGetVideoMode(monitor);
        if (!mode)
            return {};
        return { static_cast<u32>(mode->width), static_cast<u32>(mode->height), static_cast<u32>(std::max(mode->refreshRate, 0)) };
    }

    VideoMode DesktopMode(GLFWwindow* window, const DisplayState& state)
    {
        if (glfwGetWindowMonitor(window) && state.Desktop.Width > 0 && state.Desktop.Height > 0)
            return state.Desktop;
        return CurrentMode(MonitorOf(window));
    }

    bool Apply(GLFWwindow* window, const WindowMode current, DisplayState& state, const DisplayModeRequest& request)
    {
        GLFWmonitor* monitor = MonitorOf(window);
        if (!monitor)
        {
            OLO_CORE_ERROR("[Window] Cannot switch to {}: GLFW reports no monitor", ToString(request.Mode));
            return false;
        }

        // Remember the windowed rect before leaving windowed mode.
        WindowedRect& windowed = state.Windowed;
        if (current == WindowMode::Windowed && request.Mode != WindowMode::Windowed)
        {
            glfwGetWindowPos(window, &windowed.X, &windowed.Y);
            glfwGetWindowSize(window, &windowed.Width, &windowed.Height);
            windowed.HasPosition = true;
        }

        // While the window holds the monitor in an exclusive mode GLFW reports that mode as the
        // monitor's own, so the desktop mode is the one read before the window took it.
        const VideoMode desktop = DesktopMode(window, state);
        // Leave an exclusive mode before any other: that restores the monitor's desktop mode,
        // whose size and work area the windowed and borderless placements below read.
        if (glfwGetWindowMonitor(window) && request.Mode != WindowMode::ExclusiveFullscreen)
            glfwSetWindowMonitor(window, nullptr, 0, 0, static_cast<int>(desktop.Width), static_cast<int>(desktop.Height), GLFW_DONT_CARE);
        switch (request.Mode)
        {
            case WindowMode::Windowed:
            {
                const Rect area = WorkArea(monitor);
                int width = request.Width > 0 ? static_cast<int>(request.Width) : windowed.Width;
                int height = request.Height > 0 ? static_cast<int>(request.Height) : windowed.Height;
                // A window larger than the work area would hide its own title bar.
                width = std::clamp(width, 320, std::max(320, area.Width));
                height = std::clamp(height, 200, std::max(200, area.Height));
                const bool keepPosition = windowed.HasPosition && width == windowed.Width && height == windowed.Height &&
                                          Overlap({ windowed.X, windowed.Y, width, height }, area) > 0;
                const int x = keepPosition ? windowed.X : area.X + (area.Width - width) / 2;
                const int y = keepPosition ? windowed.Y : area.Y + (area.Height - height) / 2;
                glfwSetWindowAttrib(window, GLFW_DECORATED, GLFW_TRUE);
                glfwSetWindowMonitor(window, nullptr, x, y, width, height, GLFW_DONT_CARE);
                windowed = { x, y, width, height, true };
                OLO_CORE_INFO("[Window] Windowed {}x{} on {}", width, height, MonitorName(monitor));
                return true;
            }
            case WindowMode::BorderlessFullscreen:
            {
                const Rect bounds = MonitorRect(monitor);
                glfwSetWindowAttrib(window, GLFW_DECORATED, GLFW_FALSE);
                glfwSetWindowAttrib(window, GLFW_FLOATING, GLFW_FALSE);
                glfwSetWindowMonitor(window, nullptr, bounds.X, bounds.Y, bounds.Width, bounds.Height, GLFW_DONT_CARE);
                OLO_CORE_INFO("[Window] Borderless fullscreen {}x{} on {}", bounds.Width, bounds.Height, MonitorName(monitor));
                return true;
            }
            case WindowMode::ExclusiveFullscreen:
            {
                // A zero size is the desktop's mode, its rate included unless one is asked for;
                // a size with a zero rate takes the monitor's choice of rate.
                const bool atDesktop = request.Width == 0 || request.Height == 0;
                VideoMode target = atDesktop ? VideoMode{ desktop.Width, desktop.Height, request.RefreshRate > 0 ? request.RefreshRate : desktop.RefreshRate }
                                             : VideoMode{ request.Width, request.Height, request.RefreshRate };
                const VideoMode wanted = target;
                const bool offered = VideoModes(monitor).ContainsByPredicate(
                    [&](const VideoMode& mode)
                    { return mode.Width == wanted.Width && mode.Height == wanted.Height &&
                             (wanted.RefreshRate == 0 || mode.RefreshRate == wanted.RefreshRate); });
                if (!offered)
                {
                    // Refused, not replaced by another mode: the caller reports a switch that did
                    // not happen, and the window keeps the mode it has.
                    OLO_CORE_ERROR("[Window] {}x{}@{} is not a video mode of {}; the window keeps its mode", wanted.Width, wanted.Height,
                                   wanted.RefreshRate, MonitorName(monitor));
                    return false;
                }
                if (!glfwGetWindowMonitor(window))
                    state.Desktop = desktop;
                glfwSetWindowMonitor(window, monitor, 0, 0, static_cast<int>(target.Width), static_cast<int>(target.Height),
                                     target.RefreshRate > 0 ? static_cast<int>(target.RefreshRate) : GLFW_DONT_CARE);
                OLO_CORE_INFO("[Window] Exclusive fullscreen {}x{}@{} on {}", target.Width, target.Height, target.RefreshRate,
                              MonitorName(monitor));
                return true;
            }
        }
        return false;
    }
} // namespace OloEngine::GLFWDisplay
