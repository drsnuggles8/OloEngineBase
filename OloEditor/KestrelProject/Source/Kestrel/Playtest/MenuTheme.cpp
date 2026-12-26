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

        const std::array<Theme, 4> kThemes{ {
            Theme{
                .Key = "glacier-instrument",
                .IdName = "GlacierInstrument",
                .DisplayName = "Glacier Instrument",
                .Summary = "Frosted slate-glass with ice-cyan telemetry",
                .IsLight = false,
                .Style = Form::Instrument,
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
                .StateClosed = Hex(0xE05252),
                .StateTest = Hex(0xE6A82E),
                .StateTestSoft = Rgba(230, 168, 46, 0.15f),
                .StateTestBorder = Rgba(230, 168, 46, 0.52f),
                .StateTestText = Hex(0xF5CA6B),
                .StateNeutralBorder = Rgba(150, 170, 191, 0.30f),
                .DisplayFont = "assets/fonts/opensans/OpenSans-SemiBold.ttf",
                .BodyFont = "assets/fonts/opensans/OpenSans-Regular.ttf",
                .NumericFont = "assets/fonts/roboto/Roboto-Medium.ttf",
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
                .Summary = "Enamelled signs in cream, cobalt and yellow",
                .IsLight = true,
                .Style = Form::Signs,
                .Surface = Hex(0xF6F2E6),
                .SurfaceRaised = Hex(0xFBF8EF),
                .SurfaceInset = Hex(0xECE7D8),
                .Hover = Hex(0xFFFFFF),
                .Pressed = Hex(0xDCD6C2),
                .ActiveFill = Hex(0x123D78),
                .ActiveBorder = Hex(0x0A2447),
                .DisabledFill = Hex(0xD3D0C4),
                .Border = Hex(0x123D78),
                .BorderSubtle = Hex(0xB9B5A5),
                .BorderStrong = Hex(0x0A2447),
                .Text = Hex(0x12171D),
                .TextMuted = Hex(0x444C55),
                .TextDisabled = Hex(0x45494C),
                .TextInverse = Hex(0xF6F2E6),
                .ActiveText = Hex(0xF6F2E6),
                .Accent = Hex(0x123D78),
                .AccentHover = Hex(0x1C57A4),
                .AccentSoft = Hex(0xDDE6F2),
                .StateClosed = Hex(0xAE1F19),
                .StateTest = Hex(0xF2BB13),
                .StateTestSoft = Hex(0xFBEFC4),
                .StateTestBorder = Hex(0x171310),
                .StateTestText = Hex(0x6B4A00),
                .StateNeutralBorder = Hex(0x8B8D8C),
                .DisplayFont = "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Bold.ttf",
                .BodyFont = "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Medium.ttf",
                .NumericFont = "assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-SemiBold.ttf",
                .HeadingSize = 24.0f,
                .BodySize = 16.0f,
                .MicroLabelSize = 13.5f,
                .MicroLabelTracking = 0.0f,
                .PanelRadius = 4.0f,
                .ControlRadius = 4.0f,
                .BorderWidth = 1.5f,
                .PanelPadding = 20.0f,
                .SectionGap = 14.0f,
                .RowGap = 10.0f },
            Theme{
                .Key = "timber-and-brass",
                .IdName = "TimberAndBrass",
                .DisplayName = "Timber & Brass",
                .Summary = "Larch boards under a snowy gable, brass knobs and dials",
                .IsLight = false,
                .Style = Form::Boards,
                .Surface = Hex(0x3D2713),
                .SurfaceRaised = Hex(0x4E3319),
                .SurfaceInset = Hex(0x2A1A0D),
                .Hover = Hex(0x6B4826),
                .Pressed = Hex(0x2F1F10),
                .ActiveFill = Hex(0xD0A552),
                .ActiveBorder = Hex(0x3D2B0C),
                .DisabledFill = Hex(0x3A342C),
                .Border = Hex(0xC99F4B),
                .BorderSubtle = Rgba(201, 159, 75, 0.35f),
                .BorderStrong = Hex(0xE8C97C),
                .Text = Hex(0xF6EBD3),
                .TextMuted = Hex(0xECDCBA),
                .TextDisabled = Hex(0xCFC2AB),
                .TextInverse = Hex(0x23160A),
                .ActiveText = Hex(0x23160A),
                .Accent = Hex(0xD9B25A),
                .AccentHover = Hex(0xF0CF80),
                .AccentSoft = Rgba(217, 178, 90, 0.22f),
                .StateClosed = Hex(0xB5301C),
                .StateTest = Hex(0xEFAE35),
                .StateTestSoft = Rgba(239, 174, 53, 0.16f),
                .StateTestBorder = Rgba(239, 174, 53, 0.60f),
                .StateTestText = Hex(0xFFE3A0),
                .StateNeutralBorder = Hex(0x8D7446),
                .DisplayFont = "assets/fonts/vollkorn/Vollkorn-Bold.ttf",
                .BodyFont = "assets/fonts/alegreya-sans/AlegreyaSans-Medium.ttf",
                .NumericFont = "assets/fonts/alegreya-sans/AlegreyaSans-Bold.ttf",
                .HeadingSize = 22.0f,
                .BodySize = 16.0f,
                .MicroLabelSize = 14.0f,
                .MicroLabelTracking = 0.0f,
                .PanelRadius = 8.0f,
                .ControlRadius = 5.0f,
                .BorderWidth = 1.5f,
                .PanelPadding = 26.0f,
                .SectionGap = 14.0f,
                .RowGap = 10.0f },
            Theme{
                .Key = "map-and-notebook",
                .IdName = "MapAndNotebook",
                .DisplayName = "Map & Notebook",
                .Summary = "A walking map, torn pages and luggage tags, written on by hand",
                .IsLight = true,
                .Style = Form::Notebook,
                .Surface = Hex(0xF2EAD5),
                .SurfaceRaised = Hex(0xFFFAF0),
                .SurfaceInset = Hex(0xEAE0C6),
                .Hover = Hex(0xFFE27A),
                .Pressed = Hex(0xE0C14C),
                .ActiveFill = Hex(0x1C2742),
                .ActiveBorder = Hex(0xA81F17),
                .DisabledFill = Hex(0xDDD3BD),
                .Border = Hex(0x1C2742),
                .BorderSubtle = Hex(0xB9AD8D),
                .BorderStrong = Hex(0x1C2742),
                .Text = Hex(0x1C2742),
                .TextMuted = Hex(0x4A463F),
                .TextDisabled = Hex(0x524D44),
                .TextInverse = Hex(0xFFFAF0),
                .ActiveText = Hex(0xFFFAF0),
                .Accent = Hex(0x3A4F86),
                .AccentHover = Hex(0x35508F),
                .AccentSoft = Hex(0xDFE1E2),
                .StateClosed = Hex(0xA81F17),
                .StateTest = Hex(0xD9A426),
                .StateTestSoft = Hex(0xFBEBB8),
                .StateTestBorder = Hex(0x7A5410),
                .StateTestText = Hex(0x6A4706),
                .StateNeutralBorder = Hex(0x7D7668),
                .DisplayFont = "assets/fonts/caveat/Caveat-Bold.ttf",
                .BodyFont = "assets/fonts/patrick-hand/PatrickHand-Regular.ttf",
                .NumericFont = "assets/fonts/courier-prime/CourierPrime-Bold.ttf",
                .HeadingSize = 34.0f,
                .BodySize = 17.5f,
                .MicroLabelSize = 15.5f,
                .MicroLabelTracking = 0.0f,
                .PanelRadius = 3.0f,
                .ControlRadius = 3.0f,
                .BorderWidth = 1.4f,
                .PanelPadding = 32.0f,
                .SectionGap = 14.0f,
                .RowGap = 8.0f },
        } };

        [[nodiscard]] bool EqualsIgnoringCase(const std::string_view a, const std::string_view b)
        {
            return a.size() == b.size() && std::ranges::equal(a, b, [](const char x, const char y)
                                                              { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
        }
    } // namespace

    const Theme& FrontTheme()
    {
        // The panels are see-through: the picture stays visible behind a list or a field.
        static const Theme s_Front{
            .Key = "front",
            .IdName = "Front",
            .DisplayName = "Main menu",
            .Summary = "Light letters on the evening picture",
            .IsLight = false,
            .Style = Form::Instrument,
            .Surface = Rgba(14, 20, 30, 0.90f),
            .SurfaceRaised = Rgba(38, 46, 60, 0.72f),
            .SurfaceInset = Rgba(8, 14, 24, 0.62f),
            .Hover = Rgba(66, 74, 90, 0.86f),
            .Pressed = Rgba(92, 84, 66, 0.92f),
            .ActiveFill = Rgba(255, 200, 97, 0.95f),
            .ActiveBorder = Rgba(255, 222, 160, 0.80f),
            .DisabledFill = Rgba(20, 26, 36, 0.60f),
            .Border = Rgba(255, 240, 210, 0.26f),
            .BorderSubtle = Rgba(255, 240, 210, 0.16f),
            .BorderStrong = Rgba(255, 240, 210, 0.44f),
            .Text = Hex(0xFDF6E8),
            .TextMuted = Hex(0xE3DCCD),
            .TextDisabled = Hex(0xB4AEA2),
            .TextInverse = Hex(0x141009),
            .ActiveText = Hex(0x1C1408),
            .Accent = Hex(0xFFD27A),
            .AccentHover = Hex(0xFFE2A6),
            .AccentSoft = Rgba(255, 200, 97, 0.18f),
            .StateTestSoft = Rgba(70, 48, 12, 0.88f),
            .StateTestBorder = Rgba(230, 168, 46, 0.62f),
            .StateTestText = Hex(0xFFD98A),
            .StateNeutralBorder = Rgba(255, 240, 210, 0.22f),
            .DisplayFont = "assets/fonts/jost/Jost-Bold.ttf",
            .BodyFont = "assets/fonts/jost/Jost-Medium.ttf",
            .NumericFont = "assets/fonts/jost/Jost-Medium.ttf",
            .HeadingSize = 40.0f,
            .BodySize = 19.0f,
            .MicroLabelSize = 13.0f,
            .MicroLabelTracking = 0.04f,
            .PanelRadius = 6.0f,
            .ControlRadius = 4.0f,
            .BorderWidth = 1.0f,
            .PanelPadding = 14.0f,
            .SectionGap = 14.0f,
            .RowGap = 7.0f,
        };
        return s_Front;
    }

    namespace
    {
        // Alpine Enamel (owner decision of 2026-12-25, #2283), as KestrelThemePresets.Default.
        constexpr sizet kDefaultTheme = 1;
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
        return theme ? *theme : kThemes[kDefaultTheme];
    }

} // namespace Kestrel::Menu
