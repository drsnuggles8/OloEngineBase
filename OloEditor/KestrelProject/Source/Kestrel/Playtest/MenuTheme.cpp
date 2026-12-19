#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuTheme.h"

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
                .IdName = "GlacierInstrument",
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
                .IdName = "AlpineEnamel",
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
                .IdName = "TimberAndBrass",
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

    namespace
    {
        // The length of the whitespace character at the start of `text` (0 if none), for the
        // characters C#'s string.Trim() removes: ASCII space and controls \t..\r, U+0085,
        // U+00A0, U+1680, U+2000..U+200A, U+2028, U+2029, U+202F, U+205F and U+3000.
        [[nodiscard]] sizet LeadingSpace(const std::string_view text)
        {
            if (text.empty())
                return 0;
            const auto c0 = static_cast<u8>(text[0]);
            if (c0 == ' ' || (c0 >= '\t' && c0 <= '\r'))
                return 1;
            if (text.size() >= 2 && c0 == 0xC2 && (static_cast<u8>(text[1]) == 0x85 || static_cast<u8>(text[1]) == 0xA0))
                return 2;
            if (text.size() >= 3)
            {
                const auto c1 = static_cast<u8>(text[1]);
                const auto c2 = static_cast<u8>(text[2]);
                if (c0 == 0xE1 && c1 == 0x9A && c2 == 0x80)
                    return 3;
                if (c0 == 0xE2 && c1 == 0x80 && ((c2 >= 0x80 && c2 <= 0x8A) || c2 == 0xA8 || c2 == 0xA9 || c2 == 0xAF))
                    return 3;
                if (c0 == 0xE2 && c1 == 0x81 && c2 == 0x9F)
                    return 3;
                if (c0 == 0xE3 && c1 == 0x80 && c2 == 0x80)
                    return 3;
            }
            return 0;
        }

        // `text` without leading or trailing whitespace, as C#'s string.Trim() reads it.
        [[nodiscard]] std::string_view Trimmed(std::string_view text)
        {
            while (const sizet n = LeadingSpace(text))
                text.remove_prefix(n);
            // From the end: try each length a whitespace character can have.
            for (bool trimmed = true; trimmed && !text.empty();)
            {
                trimmed = false;
                for (const sizet n : { sizet{ 1 }, sizet{ 2 }, sizet{ 3 } })
                {
                    if (text.size() >= n && LeadingSpace(text.substr(text.size() - n)) == n)
                    {
                        text.remove_suffix(n);
                        trimmed = true;
                        break;
                    }
                }
            }
            return text;
        }

        [[nodiscard]] const Theme* Find(const std::string_view key)
        {
            const auto trimmed = Trimmed(key);
            for (const auto& theme : kThemes)
            {
                if (EqualsIgnoringCase(theme.Key, trimmed) || EqualsIgnoringCase(theme.IdName, trimmed))
                    return &theme;
            }
            return nullptr;
        }
    } // namespace

    bool IsThemeKey(const std::string_view key)
    {
        return Find(key) != nullptr;
    }

    const Theme& ThemeFor(const std::string_view key)
    {
        const Theme* theme = Find(key);
        return theme ? *theme : kThemes[0];
    }

} // namespace Kestrel::Menu
