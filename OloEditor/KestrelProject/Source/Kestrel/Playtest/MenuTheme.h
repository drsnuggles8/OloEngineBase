#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/vec4.hpp>

#include <span>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
} // namespace OloEngine

// The three KESTREL UI themes (#2071, #2075) as the front end's screens read them: the main menu,
// Settings and the pause menu (#1759), which the app shell draws natively over any scene, paused
// or not, where the C# KestrelStyle cannot run.
//
// Every value is KestrelThemePresets' (Assets/Scripts/Source/UI/KestrelTheme.cs), token for token
// and in the same units. KestrelMenuThemeTest reads each preset from the loaded C# assembly and
// fails on any token that differs, so a theme edit in KestrelTheme.cs must be made here too.
namespace Kestrel::Menu
{
    struct Theme
    {
        std::string_view Key;
        std::string_view DisplayName;
        std::string_view Summary;
        bool IsLight = false;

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

        // Warnings use the Test (caution) state colours: a soft fill, a border and readable ink.
        glm::vec4 StateTestSoft{};
        glm::vec4 StateTestBorder{};
        glm::vec4 StateTestText{};

        // Bundled font files, relative to the runtime's working directory (OloEditor/).
        std::string_view DisplayFont;
        std::string_view BodyFont;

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

    // Glacier Instrument, Alpine Enamel, Timber & Brass, in KestrelThemeId order.
    [[nodiscard]] std::span<const Theme> Themes();
    // The theme a key names (KestrelTheme.Key, case-insensitive); Glacier Instrument, the
    // default, for an empty or unknown key.
    [[nodiscard]] const Theme& ThemeFor(std::string_view key);
    // Whether `key` names one of the three themes.
    [[nodiscard]] bool IsThemeKey(std::string_view key);

    // The player's theme is one setting, UserSettings' Interface.Theme (per user, beside the
    // display and graphics settings): the Settings screen's Interface tab and the HUD's Theme
    // popover both change it. The C# HUD reads and writes it through these bindings
    // (KestrelThemePreferences): Kestrel.InternalCalls::Ui_GetThemeId returns the theme's index
    // in Themes(), Ui_SaveTheme(index) makes it live and saves the settings file. A host that
    // installs no player settings (the editor) stores nothing: the HUD keeps its own choice.
    void RegisterThemeBindings(OloEngine::GameModuleRegistry& registry);
    // What the bindings do, for native callers and tests.
    [[nodiscard]] u32 SavedThemeIndex();
    bool SaveThemeIndex(u32 index);
} // namespace Kestrel::Menu
