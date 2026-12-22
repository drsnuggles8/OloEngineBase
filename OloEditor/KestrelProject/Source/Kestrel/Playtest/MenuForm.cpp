#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuForm.h"

#include "OloEngine/Core/Assert.h"

#include <utility>

namespace Kestrel::Menu
{
    using namespace OloEngine;

    namespace
    {
        constexpr glm::vec4 kNone{ 0.0f };

        constexpr glm::vec4 Rgb(const u32 rgb, const f32 alpha = 1.0f)
        {
            return { static_cast<f32>((rgb >> 16) & 0xFFu) / 255.0f, static_cast<f32>((rgb >> 8) & 0xFFu) / 255.0f, static_cast<f32>(rgb & 0xFFu) / 255.0f, alpha };
        }

        glm::vec4 Shade(const glm::vec4& color, const f32 factor)
        {
            return { color.r * factor, color.g * factor, color.b * factor, color.a };
        }

        // PartShape, with its constructor's defaults.
        struct Cut
        {
            UIOutline Outline = UIOutline::Rounded;
            glm::vec4 Corners{ 0.0f };
            f32 Rim = 0.0f;
            f32 Size = 0.0f;
            f32 LineInset = 0.0f;
            f32 LineWidth = 0.0f;
            f32 Sheen = 1.0f;
            f32 Depth = 2.0f;
            f32 ShadowDrop = 6.0f;
            f32 ShadowBlur = 6.0f;
            f32 ShadowAlpha = 0.42f;
            bool Radial = false;
        };

        // PartPaint.
        struct Coat
        {
            glm::vec4 Fill{ 0.0f };
            glm::vec4 Hover{ 0.0f };
            glm::vec4 Pressed{ 0.0f };
            glm::vec4 Rim{ 0.0f };
            glm::vec4 Line{ 0.0f };
            glm::vec4 Ink{ 0.0f };
            glm::vec4 End{ 0.0f };
            Material Texture = Material::None;
        };

        // KestrelForms.Sign.
        Cut CutSign(const Part part)
        {
            switch (part)
            {
                case Part::Board:
                    return { .Outline = UIOutline::Notched, .Corners = { 0, 0, 28, 28 }, .Rim = 5, .Sheen = 0.3f };
                case Part::Title:
                    return { .Outline = UIOutline::Arched, .Corners = glm::vec4(3), .Rim = 3.5f, .Size = 14, .LineInset = 6.5f, .LineWidth = 2 };
                case Part::Station:
                    return { .Outline = UIOutline::Notched, .Corners = glm::vec4(13), .Rim = 3.5f, .LineInset = 7, .LineWidth = 2 };
                case Part::Button:
                    return { .Outline = UIOutline::Notched, .Corners = glm::vec4(7), .Rim = 2.8f, .LineInset = 5, .LineWidth = 1.4f, .ShadowDrop = 4, .ShadowBlur = 4 };
                case Part::Tab:
                    return { .Outline = UIOutline::Rounded, .Corners = { 16, 16, 0, 0 }, .Rim = 3, .Depth = 0, .ShadowAlpha = 0 };
                case Part::Disc:
                    return { .Outline = UIOutline::Ellipse, .Rim = 3.4f, .LineInset = 5.5f, .LineWidth = 1.6f };
                case Part::Card:
                    return { .Outline = UIOutline::Rounded, .Corners = glm::vec4(4), .Rim = 1.5f, .Sheen = 0, .Depth = 0, .ShadowAlpha = 0 };
            }
            return {};
        }

        // KestrelForms.Board.
        Cut CutBoard(const Part part)
        {
            switch (part)
            {
                case Part::Board:
                    return { .Outline = UIOutline::Scalloped, .Corners = { 0, 0, 9, 0 }, .Rim = 3, .Size = 26, .Sheen = 0.12f, .Depth = 3, .ShadowBlur = 9, .ShadowAlpha = 0.5f };
                case Part::Title:
                    return { .Outline = UIOutline::Gabled, .Rim = 3, .Size = 44, .Sheen = 0.12f, .Depth = 3 };
                case Part::Station:
                    return { .Outline = UIOutline::Notched, .Corners = glm::vec4(10), .Rim = 4, .Sheen = 0.12f, .Depth = 3 };
                case Part::Button:
                    return { .Outline = UIOutline::Cut, .Corners = glm::vec4(8), .Rim = 3, .Sheen = 0.4f, .ShadowDrop = 4, .ShadowBlur = 4 };
                case Part::Tab:
                    return { .Outline = UIOutline::Cut, .Corners = { 0, 0, 10, 10 }, .Rim = 2, .Sheen = 0.35f, .Depth = 1, .ShadowDrop = 2, .ShadowBlur = 3 };
                case Part::Disc:
                    return { .Outline = UIOutline::Ellipse, .Rim = 2, .LineInset = 4.5f, .LineWidth = 1.2f, .Sheen = 0.45f, .ShadowDrop = 3, .ShadowBlur = 3, .ShadowAlpha = 0.55f, .Radial = true };
                case Part::Card:
                    return { .Outline = UIOutline::Cut, .Corners = glm::vec4(7), .Rim = 1.5f, .Sheen = 0, .Depth = 0, .ShadowAlpha = 0 };
            }
            return {};
        }

        // KestrelForms.Page.
        Cut CutPage(const Part part)
        {
            switch (part)
            {
                case Part::Board:
                    return { .Outline = UIOutline::Torn, .Corners = { 5, 1, 0, 1 }, .Rim = 1, .Size = 8, .Sheen = 0, .ShadowDrop = 8, .ShadowBlur = 9, .ShadowAlpha = 0.5f };
                case Part::Title:
                    return { .Outline = UIOutline::Torn, .Corners = { 0, 3, 0, 3 }, .Rim = 0, .Size = 5, .Sheen = 0, .Depth = 0, .ShadowDrop = 1, .ShadowBlur = 2, .ShadowAlpha = 0.2f };
                case Part::Station:
                    return { .Outline = UIOutline::Torn, .Corners = { 0, 4, 0, 4 }, .Rim = 1, .Size = 7, .Sheen = 0, .Depth = 0, .ShadowDrop = 3, .ShadowBlur = 4, .ShadowAlpha = 0.35f };
                case Part::Button:
                    return { .Outline = UIOutline::Tag, .Corners = { 10, 3, 3, 10 }, .Rim = 1.8f, .Size = 7, .Sheen = 0, .Depth = 1, .ShadowDrop = 3, .ShadowBlur = 3, .ShadowAlpha = 0.35f };
                case Part::Tab:
                    return { .Outline = UIOutline::Cut, .Corners = { 11, 11, 0, 0 }, .Rim = 1.4f, .Sheen = 0, .Depth = 0, .ShadowAlpha = 0 };
                case Part::Disc:
                    return { .Outline = UIOutline::Ellipse, .Rim = 2.4f, .Sheen = 0, .Depth = 0, .ShadowAlpha = 0 };
                case Part::Card:
                    return { .Outline = UIOutline::Rounded, .Rim = 1.2f, .Sheen = 0, .Depth = 0, .ShadowAlpha = 0 };
            }
            return {};
        }

        // KestrelForms.SignPaint.
        Coat CoatSign(const Theme& theme, const Paint paint)
        {
            switch (paint)
            {
                case Paint::Board:
                    return { theme.Surface, theme.Surface, theme.Surface, theme.Border, kNone, theme.Text };
                case Paint::Title:
                case Paint::Main:
                    return { theme.ActiveFill, theme.AccentHover, Shade(theme.ActiveFill, 0.7f), theme.ActiveBorder, theme.ActiveText, theme.ActiveText };
                case Paint::Off:
                    return { theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, kNone, theme.TextDisabled };
                case Paint::Plain:
                    break;
            }
            return { theme.SurfaceRaised, theme.Hover, theme.Pressed, theme.Border, kNone, theme.Text };
        }

        // KestrelForms.BoardPaint.
        Coat CoatBoard(const Theme& theme, const Part part, const Paint paint)
        {
            const glm::vec4 dark = Rgb(0x1A0F06), soot = theme.TextInverse, brassLine = Rgb(0xFFF2C0, 0.7f);
            switch (part)
            {
                case Part::Board:
                    return { theme.Surface, theme.Surface, theme.Surface, dark, kNone, theme.Text, kNone, Material::WoodDark };
                case Part::Title:
                    return { Rgb(0x684625), Rgb(0x684625), Rgb(0x684625), dark, kNone, theme.Text, kNone, Material::WoodLight };
                case Part::Station:
                    return { theme.Surface, theme.Hover, theme.Pressed, theme.Border, kNone, theme.Text, kNone, Material::WoodDark };
                case Part::Disc:
                    if (paint == Paint::Plain)
                        return { Rgb(0xF0CF80), Rgb(0xFFE9A8), Rgb(0xC9A04E), Rgb(0x3D2B0C), brassLine, soot, Rgb(0xA57D34) };
                    if (paint == Paint::Off)
                        return { Rgb(0x4A4136), Rgb(0x4A4136), Rgb(0x4A4136), theme.StateNeutralBorder, kNone, theme.TextDisabled, Rgb(0x2A231B) };
                    break;
                default:
                    break;
            }
            switch (paint)
            {
                case Paint::Main:
                    return { Rgb(0xE8C97C), Rgb(0xF6DB96), Rgb(0xC9A04E), Rgb(0x3D2B0C), brassLine, soot, Rgb(0xB98F42) };
                case Paint::Off:
                    return { theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, kNone, theme.TextDisabled };
                default:
                    return { theme.SurfaceRaised, theme.Hover, theme.Pressed, theme.Border, kNone, theme.Text };
            }
        }

        // KestrelForms.PagePaint.
        Coat CoatPage(const Theme& theme, const Part part, const Paint paint)
        {
            const glm::vec4 paper = Rgb(0xF6EED9), edge = Rgb(0x8D7F62);
            switch (part)
            {
                case Part::Board:
                    return { theme.Surface, theme.Surface, theme.Surface, edge, kNone, theme.Text, kNone, Material::Paper };
                case Part::Title:
                    return { Rgb(0xE8DC9C, 0.85f), Rgb(0xE8DC9C), Rgb(0xE8DC9C), kNone, kNone, theme.Text };
                case Part::Tab:
                    if (paint == Paint::Plain)
                        return { Rgb(0xE2D5B8), theme.Hover, theme.Pressed, edge, kNone, theme.Text };
                    break;
                default:
                    break;
            }
            switch (paint)
            {
                case Paint::Main:
                    return { theme.ActiveFill, theme.AccentHover, Rgb(0x10172A), theme.ActiveFill, kNone, theme.ActiveText };
                case Paint::Off:
                    return { theme.DisabledFill, theme.DisabledFill, theme.DisabledFill, theme.StateNeutralBorder, kNone, theme.TextDisabled };
                default:
                {
                    const bool slip = part == Part::Station;
                    return { slip ? paper : theme.SurfaceRaised, theme.Hover, theme.Pressed, slip || part == Part::Card ? edge : theme.Border, kNone, theme.Text };
                }
            }
        }
    } // namespace

    u64 HandleOf(const Material material)
    {
        switch (material)
        {
            case Material::WoodDark:
                return 15170209480030616001ull;
            case Material::WoodLight:
                return 4104756637174435833ull;
            case Material::Paper:
                return 5124575719183915533ull;
            case Material::None:
                break;
        }
        return 0;
    }

    std::string_view PathOf(const Material material)
    {
        switch (material)
        {
            case Material::WoodDark:
                return "Assets/Materials/UI/WoodDarkColor.jpg";
            case Material::WoodLight:
                return "Assets/Materials/UI/WoodLightColor.jpg";
            case Material::Paper:
                return "Assets/Materials/UI/PaperColor.jpg";
            case Material::None:
                break;
        }
        return {};
    }

    std::string_view LetteringOf(const Theme& theme, const Part part, const bool on)
    {
        if (theme.Style != Form::Notebook)
            return on ? theme.DisplayFont : theme.NumericFont;
        // The notebook's tags are typed, its tabs written by hand, its round buttons drawn large.
        return part == Part::Button ? theme.NumericFont : part == Part::Disc ? theme.DisplayFont
                                                                             : theme.BodyFont;
    }

    PartStyle StyleOf(const Theme& theme, const Part part, const Paint paint)
    {
        OLO_CORE_ASSERT(HasForm(theme), "[Menu] a theme without a form has no parts");
        const Cut cut = theme.Style == Form::Boards ? CutBoard(part) : theme.Style == Form::Notebook ? CutPage(part)
                                                                                                     : CutSign(part);
        const Coat coat = theme.Style == Form::Boards ? CoatBoard(theme, part, paint) : theme.Style == Form::Notebook ? CoatPage(theme, part, paint)
                                                                                                                      : CoatSign(theme, paint);
        // As KestrelChrome.Dress puts a shape and a paint on a panel.
        PartStyle style;
        auto& panel = style.Rest;
        panel.m_BackgroundColor = coat.Fill;
        panel.m_CornerRadii = cut.Corners;
        panel.m_BorderWidth = cut.Rim;
        panel.m_BorderColor = coat.Rim;
        panel.m_Gradient = coat.End.a > 0.0f;
        panel.m_GradientEnd = panel.m_Gradient ? coat.End : coat.Fill;
        panel.m_Outline = cut.Outline;
        panel.m_OutlineSize = cut.Size;
        panel.m_LineColor = coat.Line;
        panel.m_LineWidth = coat.Line.a > 0.0f ? cut.LineWidth : 0.0f;
        panel.m_LineInset = cut.LineInset;
        panel.m_Sheen = cut.Sheen;
        panel.m_Depth = cut.Depth;
        panel.m_Radial = cut.Radial;
        panel.m_ShadowOffset = { 1.0f, cut.ShadowDrop };
        panel.m_ShadowBlur = cut.ShadowBlur;
        panel.m_ShadowColor = { 0.03f, 0.06f, 0.10f, cut.ShadowAlpha };
        style.Hover = coat.Hover;
        style.Pressed = coat.Pressed;
        style.Ink = coat.Ink;
        style.Texture = coat.Texture;
        return style;
    }
} // namespace Kestrel::Menu
