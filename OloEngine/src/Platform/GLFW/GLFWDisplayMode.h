#pragma once

#include "OloEngine/Core/Window.h"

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

    // What a window keeps between display-mode switches.
    struct DisplayState
    {
        // Where it was when it last left windowed mode, so it can go back there.
        WindowedRect Windowed;
        // Its monitor's desktop mode, read before the window took the monitor into an exclusive
        // mode: while it holds one, GLFW reports that mode as the monitor's current mode.
        VideoMode Desktop;
    };

    // The monitor the window is on: its fullscreen monitor, else the monitor whose area overlaps
    // the window the most, else the primary monitor. Null only when GLFW reports no monitor.
    [[nodiscard]] GLFWmonitor* MonitorOf(GLFWwindow* window);

    [[nodiscard]] TArray<VideoMode> VideoModes(GLFWmonitor* monitor);
    // The monitor's mode right now (an exclusive mode while a window holds one).
    [[nodiscard]] VideoMode CurrentMode(GLFWmonitor* monitor);
    // The desktop mode of the window's monitor, also while the window holds it in an exclusive mode.
    [[nodiscard]] VideoMode DesktopMode(GLFWwindow* window, const DisplayState& state);

    // Switch `window` from `current` to the requested mode. `state` keeps the last windowed rect
    // (updated when the window leaves windowed mode, used when it comes back) and the desktop
    // mode an exclusive mode hides. Logs and returns false when nothing could be applied (no monitor).
    [[nodiscard]] bool Apply(GLFWwindow* window, WindowMode current, DisplayState& state, const DisplayModeRequest& request);
} // namespace OloEngine::GLFWDisplay
