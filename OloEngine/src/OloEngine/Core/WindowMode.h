#pragma once

#include "OloEngine/Core/Base.h"

#include <string_view>

// The display-mode value types (issue #1759), apart from Window.h so a headless build
// (OLO_HEADLESS: OloServer), which never includes Window.h, still sees ApplicationSpecification's
// window fields.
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
} // namespace OloEngine
