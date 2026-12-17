#pragma once

#include "OloEngine/Core/Base.h"

// The look of KESTREL's front-end screens (main menu, settings, pause menu; issue #1759).
//
// The screens are drawn with ImGui by the app shell, outside any scene, so they cannot use the
// C# KestrelStyle the in-game HUD reads. The palette below copies KestrelStyle.cs's values
// (Surface, SurfaceRaised, Hover, Pressed, Disabled, Text, TextMuted, Accent): calm, dark and
// translucent, so the menus read as the same game as the HUD. When the UI themes land (#2071 /
// #2075) this is the one place the front end takes the chosen theme from.
namespace Kestrel::Menu
{
    // Text size for a screen of `height` pixels: 18 px at 1080p, scaled with the height (the
    // HUD's canvas scales the same way from its 1280x720 reference), never below 14 px.
    [[nodiscard]] f32 TextSize(f32 height);

    // Pushes the palette, spacing and text size for one menu window; pops them on destruction.
    class ScopedStyle
    {
      public:
        explicit ScopedStyle(f32 viewportHeight);
        ~ScopedStyle();
        ScopedStyle(const ScopedStyle&) = delete;
        ScopedStyle& operator=(const ScopedStyle&) = delete;

        [[nodiscard]] f32 Scale() const
        {
            return m_Scale;
        }

      private:
        f32 m_Scale = 1.0f;
    };

    // A heading line at `factor` times the body text size.
    void Heading(const char* text, f32 factor = 1.6f);
    // Muted, wrapped explanatory text.
    void Note(const char* text);
    // A warning line that does not rely on colour alone: it starts with "Note:".
    void Warning(const char* text);
} // namespace Kestrel::Menu
