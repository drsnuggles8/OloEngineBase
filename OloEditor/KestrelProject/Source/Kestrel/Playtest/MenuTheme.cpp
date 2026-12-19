#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuTheme.h"

#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Project/GameModule/GameModule.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace Kestrel::Menu
{
    namespace
    {
        // KestrelThemePresets' two colour helpers, so each token below reads as it does there.
        constexpr glm::vec4 Hex(const u32 rgb, const f32 alpha = 1.0f)
        {
            return { static_cast<f32>((rgb >> 16) & 0xFFu) / 255.0f, static_cast<f32>((rgb >> 8) & 0xFFu) / 255.0f,
                     static_cast<f32>(rgb & 0xFFu) / 255.0f, alpha };
        }

        constexpr glm::vec4 Rgba(const int r, const int g, const int b, const f32 a)
        {
            return { static_cast<f32>(r) / 255.0f, static_cast<f32>(g) / 255.0f, static_cast<f32>(b) / 255.0f, a };
        }

        const std::array<Theme, 3> kThemes{ {
            Theme{
                .Key = "glacier-instrument",
                .DisplayName = "Glacier Instrument",
                .Summary = "Frosted slate-glass with ice-cyan telemetry",
                .IsLight = false,
                .Surface = Rgba(15, 24, 34, 0.84f),
                .SurfaceRaised = Rgba(28, 43, 59, 0.86f),
                .SurfaceInset = Rgba(10, 17, 25, 0.74f),
                .Hover = Rgba(41, 61, 82, 0.92f),
                .Pressed = Rgba(52, 82, 110, 0.96f),
                .ActiveFill = Rgba(34, 78, 108, 0.94f),
                .ActiveBorder = Rgba(86, 180, 233, 0.52f),
                .DisabledFill = Rgba(16, 25, 35, 0.55f),
                .Border = Rgba(186, 214, 240, 0.17f),
                .BorderSubtle = Rgba(186, 214, 240, 0.10f),
                .BorderStrong = Rgba(220, 238, 255, 0.24f),
                .Text = Hex(0xF0F5FA),
                .TextMuted = Hex(0xC6D8EA),
                .TextDisabled = Hex(0xA6BCD2),
                .TextInverse = Hex(0x0D1620),
                .ActiveText = Hex(0xE8F6FF),
                .Accent = Hex(0x56B4E9),
                .AccentHover = Hex(0x80CBF4),
                .AccentSoft = Rgba(86, 180, 233, 0.16f),
                .StateTestSoft = Rgba(230, 168, 46, 0.15f),
                .StateTestBorder = Rgba(230, 168, 46, 0.52f),
                .StateTestText = Hex(0xF5CA6B),
                .DisplayFont = "assets/fonts/opensans/OpenSans-SemiBold.ttf",
                .BodyFont = "assets/fonts/opensans/OpenSans-Regular.ttf",
                .HeadingSize = 17.0f,
                .BodySize = 13.0f,
                .MicroLabelSize = 10.0f,
                .MicroLabelTracking = 0.04f,
                .PanelRadius = 10.0f,
                .ControlRadius = 6.0f,
                .BorderWidth = 1.0f,
                .PanelPadding = 14.0f,
                .SectionGap = 12.0f,
                .RowGap = 6.0f },
            Theme{
                .Key = "alpine-enamel",
                .DisplayName = "Alpine Enamel",
                .Summary = "Light porcelain plaques with Alpine cobalt accent",
                .IsLight = true,
                .Surface = Rgba(246, 244, 238, 0.94f),
                .SurfaceRaised = Rgba(230, 226, 215, 0.98f),
                .SurfaceInset = Rgba(236, 233, 224, 0.96f),
                .Hover = Rgba(219, 214, 200, 0.98f),
                .Pressed = Rgba(201, 195, 179, 0.98f),
                .ActiveFill = Hex(0x1D4E89),
                .ActiveBorder = Hex(0x163E6E),
                .DisabledFill = Rgba(232, 229, 220, 0.86f),
                .Border = Hex(0xC5C0B4),
                .BorderSubtle = Hex(0xDBD7CB),
                .BorderStrong = Hex(0x18222D),
                .Text = Hex(0x18222D),
                .TextMuted = Hex(0x52606E),
                .TextDisabled = Hex(0x8B939B),
                .TextInverse = Hex(0xF8F7F3),
                .ActiveText = Hex(0xF8F7F3),
                .Accent = Hex(0x1D4E89),
                .AccentHover = Hex(0x163E6E),
                .AccentSoft = Hex(0xE4EDF7),
                .StateTestSoft = Hex(0xFDF3DF),
                .StateTestBorder = Hex(0xD6A548),
                .StateTestText = Hex(0x8A5605),
                .DisplayFont = "assets/fonts/roboto/Roboto-Bold.ttf",
                .BodyFont = "assets/fonts/roboto/Roboto-Regular.ttf",
                .HeadingSize = 17.0f,
                .BodySize = 13.0f,
                .MicroLabelSize = 10.0f,
                .MicroLabelTracking = 0.08f,
                .PanelRadius = 4.0f,
                .ControlRadius = 3.0f,
                .BorderWidth = 1.0f,
                .PanelPadding = 13.0f,
                .SectionGap = 12.0f,
                .RowGap = 5.0f },
            Theme{
                .Key = "timber-and-brass",
                .DisplayName = "Timber & Brass",
                .Summary = "Smoked Alpine larch with brushed-brass inlay",
                .IsLight = false,
                .Surface = Rgba(36, 29, 24, 0.94f),
                .SurfaceRaised = Rgba(51, 41, 34, 0.96f),
                .SurfaceInset = Rgba(26, 20, 17, 0.94f),
                .Hover = Rgba(68, 55, 46, 0.98f),
                .Pressed = Rgba(87, 68, 52, 0.98f),
                .ActiveFill = Hex(0xC8A15A),
                .ActiveBorder = Hex(0xE2BE78),
                .DisabledFill = Rgba(26, 20, 17, 0.72f),
                .Border = Rgba(200, 161, 90, 0.34f),
                .BorderSubtle = Rgba(200, 161, 90, 0.18f),
                .BorderStrong = Hex(0xC8A15A),
                .Text = Hex(0xF4ECE0),
                .TextMuted = Hex(0xDFD3C1),
                .TextDisabled = Hex(0xB8A994),
                .TextInverse = Hex(0x1D1611),
                .ActiveText = Hex(0x1D1611),
                .Accent = Hex(0xC8A15A),
                .AccentHover = Hex(0xE2BE78),
                .AccentSoft = Rgba(200, 161, 90, 0.20f),
                .StateTestSoft = Rgba(223, 160, 44, 0.16f),
                .StateTestBorder = Rgba(223, 160, 44, 0.58f),
                .StateTestText = Hex(0xF6CC76),
                .DisplayFont = "assets/fonts/caladea/Caladea-Bold.ttf",
                .BodyFont = "assets/fonts/opensans/OpenSans-Regular.ttf",
                .HeadingSize = 17.0f,
                .BodySize = 13.0f,
                .MicroLabelSize = 10.0f,
                .MicroLabelTracking = 0.05f,
                .PanelRadius = 8.0f,
                .ControlRadius = 5.0f,
                .BorderWidth = 1.0f,
                .PanelPadding = 14.0f,
                .SectionGap = 12.0f,
                .RowGap = 6.0f },
        } };

        [[nodiscard]] bool EqualsIgnoringCase(const std::string_view a, const std::string_view b)
        {
            return a.size() == b.size() && std::ranges::equal(a, b, [](const char x, const char y)
                                                              { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
        }
    } // namespace

    std::span<const Theme> Themes()
    {
        return kThemes;
    }

    bool IsThemeKey(const std::string_view key)
    {
        return std::ranges::any_of(kThemes, [key](const Theme& theme)
                                   { return EqualsIgnoringCase(theme.Key, key); });
    }

    const Theme& ThemeFor(const std::string_view key)
    {
        for (const auto& theme : kThemes)
        {
            if (EqualsIgnoringCase(theme.Key, key))
                return theme;
        }
        return kThemes[0];
    }

    u32 SavedThemeIndex()
    {
        const auto& theme = ThemeFor(OloEngine::UserSettings::Get().Interface.Theme);
        return static_cast<u32>(&theme - kThemes.data());
    }

    bool SaveThemeIndex(const u32 index)
    {
        if (index >= kThemes.size())
        {
            OLO_CORE_ERROR("[Theme] No theme {} (KESTREL has {})", index, kThemes.size());
            return false;
        }
        if (!OloEngine::UserSettings::IsInstalled())
        {
            // Only OloRuntime keeps player settings. In the editor's Play mode the HUD's own
            // switch restyles it until the scene stops; there is nothing to store, so nothing failed.
            OLO_CORE_INFO("[Theme] {} chosen; this host keeps no player settings, so it lasts until the scene stops",
                          kThemes[index].DisplayName);
            return true;
        }
        // The theme alone: a session-only window mode stays out of the file, and no display
        // apply is queued by a theme change.
        auto ui = OloEngine::UserSettings::Get().Interface;
        ui.Theme = std::string(kThemes[index].Key);
        const bool saved = OloEngine::UserSettings::SaveInterface(ui);
        OLO_CORE_INFO("[Theme] {} chosen, settings {}", kThemes[index].DisplayName, saved ? "saved" : "NOT saved");
        return saved;
    }

    namespace
    {
        i32 ScriptGetThemeId()
        {
            return static_cast<i32>(SavedThemeIndex());
        }

        bool ScriptSaveTheme(const i32 index)
        {
            return index >= 0 && SaveThemeIndex(static_cast<u32>(index));
        }
    } // namespace

    void RegisterThemeBindings(OloEngine::GameModuleRegistry& registry)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        registry.AddScriptBinding("Kestrel.InternalCalls::Ui_GetThemeId", reinterpret_cast<const void*>(&ScriptGetThemeId));
        registry.AddScriptBinding("Kestrel.InternalCalls::Ui_SaveTheme", reinterpret_cast<const void*>(&ScriptSaveTheme));
#else
        (void)registry;
#endif
    }
} // namespace Kestrel::Menu
