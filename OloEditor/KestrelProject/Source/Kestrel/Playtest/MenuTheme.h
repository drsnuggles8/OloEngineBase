#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/vec4.hpp>

#include <span>
#include <string_view>

// The KESTREL UI themes (#2071, #2075, #2095) as the front end's screens read them: the main menu,
// Settings and the pause menu (#1759), which the app shell draws natively over any scene, paused
// or not, where the C# KestrelStyle cannot run.
//
// Every value is KestrelThemePresets' (Assets/Scripts/Source/UI/KestrelTheme.cs), token for token
// and in the same units. KestrelMenuThemeTest reads each preset from the loaded C# assembly and
// fails on any token that differs, so a theme edit in KestrelTheme.cs must be made here too.
//
// The player's theme is one setting, UserSettings' Interface.Theme (per user, beside the display
// and graphics settings), by the theme's Key: the Settings screen's Interface tab writes it with
// the other settings, and the HUD follows a change on its next update (PlayerSettings.Revision).
namespace Kestrel::Menu
{
    // KestrelForm: how the theme's parts are cut (MenuForm.h).
    enum class Form : u8
    {
        Instrument,
        Signs,
        Boards,
        Notebook,
    };

    struct Theme
    {
        std::string_view Key;
        // The KestrelThemeId name, which KestrelThemePresets.TryParseKey accepts as well as the key.
        std::string_view IdName;
        std::string_view DisplayName;
        std::string_view Summary;
        bool IsLight = false;
        Form Style = Form::Instrument;

        glm::vec4 Surface{};
        glm::vec4 SurfaceRaised{};
        glm::vec4 SurfaceInset{};
        glm::vec4 Hover{};
        glm::vec4 Pressed{};
        glm::vec4 ActiveFill{};
        glm::vec4 ActiveBorder{};
        glm::vec4 DisabledFill{};

        glm::vec4 Border{};
        glm::vec4 BorderSubtle{};
        glm::vec4 BorderStrong{};

        glm::vec4 Text{};
        glm::vec4 TextMuted{};
        glm::vec4 TextDisabled{};
        glm::vec4 TextInverse{};
        glm::vec4 ActiveText{};

        glm::vec4 Accent{};
        glm::vec4 AccentHover{};
        glm::vec4 AccentSoft{};

        // The Closed and Test states' own colours: the pointers' signs (PointerShapes.h).
        glm::vec4 StateClosed{};
        glm::vec4 StateTest{};
        // Warnings use the Test (caution) state colours: a soft fill, a border and readable ink.
        glm::vec4 StateTestSoft{};
        glm::vec4 StateTestBorder{};
        glm::vec4 StateTestText{};
        // The edge of what cannot be used now, in a theme with a form.
        glm::vec4 StateNeutralBorder{};

        // Bundled font files, relative to the runtime's working directory (OloEditor/).
        std::string_view DisplayFont;
        std::string_view BodyFont;
        // Buttons at rest, in a theme with a form.
        std::string_view NumericFont;

        // Type sizes in mockup pixels, metrics in mockup pixels at 1920 x 1080 (KestrelChrome).
        f32 HeadingSize = 17.0f;
        f32 BodySize = 13.0f;
        f32 MicroLabelSize = 10.0f;
        f32 MicroLabelTracking = 0.0f;
        f32 PanelRadius = 10.0f;
        f32 ControlRadius = 6.0f;
        f32 BorderWidth = 1.0f;
        f32 PanelPadding = 14.0f;
        f32 SectionGap = 12.0f;
        f32 RowGap = 6.0f;
    };

    // Glacier Instrument, Alpine Enamel, Timber & Brass, Map & Notebook, in KestrelThemeId order.
    [[nodiscard]] std::span<const Theme> Themes();
    // The theme a key names, as KestrelThemePresets.TryParseKey reads it (the HUD reads the same
    // setting): its Key or its KestrelThemeId name, case-insensitive, around spaces. Glacier
    // Instrument, the default, for an empty or unknown key.
    [[nodiscard]] const Theme& ThemeFor(std::string_view key);
    // The style of the main menu with its New game and Load pages (#2208): light ink on a dark evening
    // picture, in Jost, whatever theme the player chose. It is not one of the themes: nothing in the
    // game uses it and Settings does not offer it.
    [[nodiscard]] const Theme& FrontTheme();
    // Whether `key` names one of the themes.
    [[nodiscard]] bool IsThemeKey(std::string_view key);
} // namespace Kestrel::Menu
