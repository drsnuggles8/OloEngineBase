#pragma once

#include "OloEngine/Core/Window.h"

#include <vector>

struct GLFWwindow;
struct GLFWmonitor;

// The display-mode half of the GLFW windows (issue #1759), shared by WindowsWindow and
// LinuxWindow so both switch between windowed, borderless and exclusive fullscreen the same way.
namespace OloEngine::GLFWDisplay
{
    // Where a windowed window was before it left windowed mode, so it can go back there.
    struct WindowedRect
    {
        int X = 0;
        int Y = 0;
        int Width = 1280;
        int Height = 720;
        bool HasPosition = false;
    };

    // The monitor the window is on: its fullscreen monitor, else the monitor whose area overlaps
    // the window the most, else the primary monitor. Null only when GLFW reports no monitor.
    [[nodiscard]] GLFWmonitor* MonitorOf(GLFWwindow* window);

    [[nodiscard]] std::vector<VideoMode> VideoModes(GLFWmonitor* monitor);
    [[nodiscard]] VideoMode DesktopMode(GLFWmonitor* monitor);

    // Switch `window` from `current` to the requested mode. `windowed` keeps the last windowed
    // rect: it is updated when the window leaves windowed mode and used when it comes back.
    // Logs and returns false when nothing could be applied (no monitor).
    [[nodiscard]] bool Apply(GLFWwindow* window, WindowMode current, WindowedRect& windowed, const DisplayModeRequest& request);
} // namespace OloEngine::GLFWDisplay
