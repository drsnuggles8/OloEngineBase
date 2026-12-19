#include "OloEnginePCH.h"

#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/MouseCodes.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/UI/UIRenderer.h"

#include <algorithm>
#include <glm/glm.hpp>
#include <cmath>
#include <filesystem>
#include <format>

namespace Kestrel::Menu
{
    using namespace OloEngine;

    namespace
    {
        // KestrelChrome.CssToEngineType: the engine's font size renders a smaller em than a mockup's
        // pixel size, so text is drawn 1.2 times its mockup size.
        constexpr f32 kCssToEngineType = 1.2f;
        // The front end's type is larger than the HUD's: full screens read from further away.
        constexpr f32 kMenuBodyBoost = 3.0f;

        [[nodiscard]] glm::vec4 WithAlpha(glm::vec4 color, const f32 alpha)
        {
            color.a = alpha;
            return color;
        }

        [[nodiscard]] glm::vec4 Darken(const glm::vec4& color, const f32 factor)
        {
            return { color.r * factor, color.g * factor, color.b * factor, color.a };
        }

        [[nodiscard]] u64 HashCombine(u64 seed, const std::string_view text)
        {
            // FNV-1a over the text, folded into the seed.
            u64 hash = 1469598103934665603ull ^ seed;
            for (const char c : text)
            {
                hash ^= static_cast<u8>(c);
                hash *= 1099511628211ull;
            }
            return hash;
        }

        [[nodiscard]] std::filesystem::path ResolveFontPath(const std::string_view relative)
        {
            const std::filesystem::path raw(relative);
            std::error_code ec;
            if (std::filesystem::is_regular_file(raw, ec) && !ec)
                return raw;
            if (Project::GetActive())
            {
                const auto inProject = Project::GetAssetFileSystemPath(raw);
                ec.clear();
                if (std::filesystem::is_regular_file(inProject, ec) && !ec)
                    return inProject;
            }
            const std::filesystem::path editor = std::filesystem::path("OloEditor") / raw;
            ec.clear();
            if (std::filesystem::is_regular_file(editor, ec) && !ec)
                return editor;
            return {};
        }
    } // namespace

    void Ui::LoadFonts()
    {
        for (const auto& theme : Themes())
        {
            for (const auto path : { theme.DisplayFont, theme.BodyFont })
            {
                const std::string key(path);
                if (m_Fonts.contains(key))
                    continue;
                Ref<OloEngine::Font> font;
                if (const auto resolved = ResolveFontPath(path); !resolved.empty())
                    font = OloEngine::Font::Create(resolved);
                if (!font || !font->IsLoaded())
                {
                    // No silent fallback: the screen still draws, in the engine's default font, and
                    // the log says which theme font is missing.
                    OLO_CORE_ERROR("[Menu] The {} theme's font {} could not be loaded; its screens use the default font", theme.DisplayName, path);
                    font = OloEngine::Font::GetDefault();
                }
                m_Fonts.emplace(key, std::move(font));
            }
        }
    }

    void Ui::Begin(const u32 width, const u32 height, const Theme& theme, const bool input)
    {
        m_Screen = { static_cast<f32>(width), static_cast<f32>(height) };
        m_Scale = std::max(0.25f, std::min(m_Screen.x / 1920.0f, m_Screen.y / 1080.0f));
        // Every frame calls Begin, with or without a screen: look the fonts up only when the theme changes.
        if (m_Theme != &theme || !m_DisplayFont || !m_BodyFont)
        {
            m_Theme = &theme;
            const auto display = m_Fonts.find(std::string(theme.DisplayFont));
            const auto body = m_Fonts.find(std::string(theme.BodyFont));
            m_DisplayFont = display != m_Fonts.end() ? display->second : OloEngine::Font::GetDefault();
            m_BodyFont = body != m_Fonts.end() ? body->second : OloEngine::Font::GetDefault();
        }

        const bool down = Input::IsMouseButtonPressed(Mouse::ButtonLeft);
        m_Input = input;
        m_Mouse = Input::GetMousePosition();
        m_MouseDown = input && down;
        m_MousePressed = input && down && !m_PreviousDown;
        m_MouseReleased = !down && m_PreviousDown;
        m_PreviousDown = down;
        m_Wheel = input ? Input::GetMouseScrollDelta().y : 0.0f;
        if (!down)
            m_Active = m_MouseReleased ? m_Active : 0;

        m_Recording.clear();
        m_ClipStack.Reset();
        m_IdUses.clear();
        m_InWindow = false;
        m_InScroll = false;
        m_RowColumns = 0;
    }

    void Ui::End()
    {
        OLO_CORE_ASSERT(!m_InWindow && !m_InScroll, "[Menu] a window or scroll region was left open");
        // A release ends any hold, clicked or not.
        if (m_MouseReleased)
            m_Active = 0;
        std::swap(m_Ready, m_Recording);
    }

    void Ui::Render(const u32 width, const u32 height) const
    {
        (void)width;
        (void)height;
        for (const auto& command : m_Ready)
        {
            const glm::vec2 size = command.Area.Size();
            switch (command.Type)
            {
                case Command::Kind::Panel:
                    UIRenderer::DrawPanel(command.Area.Min, size, command.Panel, -1, m_Scale);
                    break;
                case Command::Kind::Text:
                    UIRenderer::DrawUIText(command.Area.Min, size, command.Label, -1, m_Scale);
                    break;
                case Command::Kind::PushClip:
                    UIRenderer::PushClipRect(command.Area.Min, size);
                    break;
                case Command::Kind::PopClip:
                    UIRenderer::PopClipRect();
                    break;
            }
        }
    }

    // ---- Styles ----------------------------------------------------------------------

    UIPanelComponent Ui::Card() const
    {
        // KestrelChrome.Card: rounded, bordered, a vertical gradient and a soft shadow.
        UIPanelComponent panel;
        const auto& theme = *m_Theme;
        panel.m_BackgroundColor = theme.Surface;
        panel.m_CornerRadii = glm::vec4(theme.PanelRadius * 1.4f);
        panel.m_BorderWidth = theme.BorderWidth;
        panel.m_BorderColor = theme.Border;
        panel.m_Gradient = true;
        panel.m_GradientEnd = theme.IsLight ? Darken(theme.Surface, 0.965f) : Darken(theme.Surface, 0.72f);
        panel.m_ShadowOffset = { 0.0f, theme.IsLight ? 5.0f : 9.0f };
        panel.m_ShadowBlur = theme.IsLight ? 16.0f : 28.0f;
        panel.m_ShadowColor = theme.IsLight ? glm::vec4(0.09f, 0.13f, 0.18f, 0.20f) : glm::vec4(0.0f, 0.0f, 0.0f, 0.42f);
        // A card over the game is near opaque: the menu reads over any terrain.
        panel.m_BackgroundColor.a = std::max(panel.m_BackgroundColor.a, 0.94f);
        return panel;
    }

    UIPanelComponent Ui::Control(const glm::vec4& fill, const glm::vec4& border, const bool dashed) const
    {
        // KestrelChrome.Control / Inset: control radius, a one-unit border, no shadow.
        UIPanelComponent panel;
        panel.m_BackgroundColor = fill;
        panel.m_CornerRadii = glm::vec4(m_Theme->ControlRadius);
        panel.m_BorderWidth = m_Theme->BorderWidth;
        panel.m_BorderColor = border;
        panel.m_DashedBorder = dashed;
        return panel;
    }

    const Ref<OloEngine::Font>& Ui::FontFor(const Font font) const
    {
        return font == Font::Display ? m_DisplayFont : m_BodyFont;
    }

    f32 Ui::BodySize() const
    {
        return (m_Theme->BodySize + kMenuBodyBoost) * kCssToEngineType;
    }

    f32 Ui::ControlHeight() const
    {
        return BodySize() * 2.3f;
    }

    // ---- Recording -------------------------------------------------------------------

    void Ui::AddPanel(const Rect& area, const UIPanelComponent& panel)
    {
        Command command;
        command.Type = Command::Kind::Panel;
        command.Area = area;
        command.Panel = panel;
        m_Recording.push_back(std::move(command));
    }

    void Ui::AddText(const Rect& area, const std::string_view text, const Font font, const f32 sizeUnits, const glm::vec4& color,
                     const UITextAlignment alignment, const f32 tracking)
    {
        if (text.empty())
            return;
        Command command;
        command.Type = Command::Kind::Text;
        command.Area = area;
        command.Label.m_Text = std::string(text);
        command.Label.m_FontAsset = FontFor(font);
        command.Label.m_FontSize = sizeUnits;
        command.Label.m_Color = color;
        command.Label.m_Alignment = alignment;
        command.Label.m_Kerning = tracking;
        m_Recording.push_back(std::move(command));
    }

    f32 Ui::LineHeight(const Font font, const f32 sizeUnits) const
    {
        const auto& asset = FontFor(font);
        const auto* data = asset ? asset->GetSlugData() : nullptr;
        const f32 pixels = Accessibility::ResolveFontSize(sizeUnits) * m_Scale;
        if (!data)
            return pixels * 1.3f;
        const auto& metrics = data->Metrics;
        const f64 span = static_cast<f64>(metrics.AscenderY) - static_cast<f64>(metrics.DescenderY);
        if (!std::isfinite(span) || std::abs(span) < 1e-12)
            return pixels * 1.3f;
        return static_cast<f32>(metrics.LineHeight / span) * pixels;
    }

    TArray<FString> Ui::Wrap(const std::string_view text, const Font font, const f32 sizeUnits, const f32 width) const
    {
        TArray<FString> lines;
        const auto& asset = FontFor(font);
        const auto* data = asset ? asset->GetSlugData() : nullptr;
        const f32 pixels = Accessibility::ResolveFontSize(sizeUnits) * m_Scale;
        f64 fsScale = 0.0;
        if (data)
        {
            const f64 span = static_cast<f64>(data->Metrics.AscenderY) - static_cast<f64>(data->Metrics.DescenderY);
            if (std::isfinite(span) && std::abs(span) > 1e-12)
                fsScale = 1.0 / span;
        }
        const auto measure = [&](const std::string_view line)
        {
            if (fsScale <= 0.0)
                return static_cast<f32>(line.size()) * pixels * 0.5f;
            return asset->MeasureLine(line, static_cast<f32>(fsScale), 0.0f) * pixels;
        };

        sizet start = 0;
        while (start <= text.size())
        {
            const sizet newline = text.find('\n', start);
            const std::string_view paragraph = text.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
            std::string line;
            sizet word = 0;
            while (word < paragraph.size())
            {
                const sizet space = paragraph.find(' ', word);
                const std::string_view next = paragraph.substr(word, space == std::string_view::npos ? std::string_view::npos : space - word);
                std::string candidate = line.empty() ? std::string(next) : line + " " + std::string(next);
                if (!line.empty() && measure(candidate) > width)
                {
                    lines.Add(FString(std::string_view(line)));
                    line = std::string(next);
                }
                else
                {
                    line = std::move(candidate);
                }
                if (space == std::string_view::npos)
                    break;
                word = space + 1;
            }
            lines.Add(FString(std::string_view(line)));
            if (newline == std::string_view::npos)
                break;
            start = newline + 1;
        }
        return lines;
    }

    void Ui::Paragraph(const std::string_view text, const Font font, const f32 sizeUnits, const glm::vec4& color)
    {
        const Rect cell = Allocate(0.0f);
        const f32 width = cell.Size().x;
        const f32 line = LineHeight(font, sizeUnits);
        const auto lines = Wrap(text, font, sizeUnits, width);
        f32 y = cell.Min.y;
        for (const auto& value : lines)
        {
            AddText({ { cell.Min.x, y }, { cell.Max.x, y + line } }, value.ToView(), font, sizeUnits, color, UITextAlignment::MiddleLeft);
            y += line;
        }
        Advance(y - cell.Min.y);
    }

    u64 Ui::NextId(const std::string_view label)
    {
        const u64 base = HashCombine(HashCombine(0, m_Window.Id), label);
        const u32 use = m_IdUses[base]++;
        return HashCombine(base, std::to_string(use));
    }

    Ui::Interaction Ui::Interact(const u64 id, const Rect& area, const bool enabled)
    {
        Interaction result;
        if (!enabled || !m_Input)
            return result;
        bool visible = true;
        if (!m_ClipStack.IsEmpty())
            visible = m_ClipStack.Last().Contains(m_Mouse);
        result.Hovered = visible && area.Contains(m_Mouse);
        if (result.Hovered && m_MousePressed)
            m_Active = id;
        result.Held = m_Active == id && m_MouseDown;
        result.Clicked = m_Active == id && m_MouseReleased && result.Hovered;
        return result;
    }

    Ui::Rect Ui::Allocate(const f32 heightUnits)
    {
        OLO_CORE_ASSERT(m_InWindow, "[Menu] a widget outside a window");
        const Rect& content = m_Window.Content;
        const f32 height = Px(heightUnits);
        if (m_RowColumns > 0)
        {
            const f32 gap = Px(m_Theme->RowGap * 1.5f);
            const f32 width = (content.Size().x - gap * static_cast<f32>(m_RowColumns - 1)) / static_cast<f32>(m_RowColumns);
            const f32 x = content.Min.x + (width + gap) * static_cast<f32>(m_RowColumn);
            return { { x, m_Window.CursorY }, { x + width, m_Window.CursorY + height } };
        }
        return { { content.Min.x, m_Window.CursorY }, { content.Max.x, m_Window.CursorY + height } };
    }

    void Ui::Advance(const f32 heightPixels)
    {
        if (m_RowColumns > 0)
        {
            m_RowHeight = std::max(m_RowHeight, heightPixels);
            ++m_RowColumn;
            if (m_RowColumn < m_RowColumns)
                return;
            // A full row ends itself; EndRow then has nothing left to close.
            const f32 height = m_RowHeight;
            m_RowColumn = 0;
            m_RowHeight = 0.0f;
            m_Window.CursorY += height + Px(m_Theme->RowGap * 1.5f);
            return;
        }
        m_Window.CursorY += heightPixels + Px(m_Theme->RowGap * 1.5f);
    }

    void Ui::BeginRow(const u32 columns)
    {
        m_RowColumns = std::max(1u, columns);
        m_RowColumn = 0;
        m_RowHeight = 0.0f;
    }

    void Ui::EndRow()
    {
        if (m_RowColumn > 0)
            m_Window.CursorY += m_RowHeight + Px(m_Theme->RowGap * 1.5f);
        m_RowColumns = 0;
        m_RowColumn = 0;
        m_RowHeight = 0.0f;
    }

    // ---- Windows ---------------------------------------------------------------------

    void Ui::BeginWindow(const std::string_view id, const f32 width, const bool fillHeight, const bool dim)
    {
        OLO_CORE_ASSERT(!m_InWindow, "[Menu] windows do not nest");
        m_InWindow = true;
        m_Window = {};
        m_Window.Id = std::string(id);

        if (dim)
        {
            UIPanelComponent shade;
            shade.m_BackgroundColor = m_Theme->IsLight ? glm::vec4(0.09f, 0.13f, 0.18f, 0.35f) : glm::vec4(0.0f, 0.0f, 0.0f, 0.45f);
            AddPanel({ { 0.0f, 0.0f }, m_Screen }, shade);
        }

        const f32 margin = Px(24.0f);
        const f32 pixelWidth = std::min(Px(width), m_Screen.x - 2.0f * margin);
        f32 pixelHeight = m_Screen.y - 2.0f * margin;
        if (!fillHeight)
        {
            const auto measured = m_WindowHeights.find(m_Window.Id);
            if (measured != m_WindowHeights.end())
                pixelHeight = std::min(measured->second, pixelHeight);
            else
                pixelHeight *= 0.6f;
        }
        const glm::vec2 min{ (m_Screen.x - pixelWidth) * 0.5f, (m_Screen.y - pixelHeight) * 0.5f };
        m_Window.Area = { min, min + glm::vec2(pixelWidth, pixelHeight) };
        const f32 padding = Px(m_Theme->PanelPadding * 2.0f);
        m_Window.Content = { m_Window.Area.Min + glm::vec2(padding), m_Window.Area.Max - glm::vec2(padding) };
        m_Window.CursorY = m_Window.Content.Min.y;
        m_Window.Panel = static_cast<u32>(m_Recording.size());
        AddPanel(m_Window.Area, Card());
    }

    void Ui::EndWindow()
    {
        OLO_CORE_ASSERT(m_InWindow && !m_InScroll, "[Menu] EndWindow without BeginWindow, or inside a scroll region");
        EndRow();
        const f32 padding = Px(m_Theme->PanelPadding * 2.0f);
        // The space the content used, with the gap after its last line taken back, for the
        // next frame's height.
        const f32 used = m_Window.CursorY - Px(m_Theme->RowGap * 1.5f) - m_Window.Area.Min.y + padding;
        m_WindowHeights[m_Window.Id] = std::max(used, Px(60.0f));
        m_InWindow = false;
    }

    // ---- Text ------------------------------------------------------------------------

    void Ui::Title(const std::string_view text, const f32 factor)
    {
        const f32 size = (m_Theme->HeadingSize + 11.0f) * kCssToEngineType * factor;
        Paragraph(text, Font::Display, size, m_Theme->Text);
    }

    void Ui::Text(const std::string_view text, const Ink ink)
    {
        const glm::vec4 color = ink == Ink::Muted ? m_Theme->TextMuted : ink == Ink::Accent ? m_Theme->Accent
                                                                                             : m_Theme->Text;
        Paragraph(text, Font::Body, BodySize(), color);
    }

    void Ui::Note(const std::string_view text)
    {
        Paragraph(text, Font::Body, (m_Theme->BodySize + kMenuBodyBoost - 1.5f) * kCssToEngineType, m_Theme->TextMuted);
    }

    void Ui::Warning(const std::string_view text)
    {
        const std::string value = text.starts_with("Note:") ? std::string(text) : "Note: " + std::string(text);
        const Rect cell = Allocate(0.0f);
        const f32 pad = Px(m_Theme->PanelPadding * 0.8f);
        const f32 size = BodySize();
        const auto lines = Wrap(value, Font::Body, size, cell.Size().x - 2.0f * pad);
        const f32 line = LineHeight(Font::Body, size);
        const f32 height = line * static_cast<f32>(lines.Num()) + 2.0f * pad;
        AddPanel({ cell.Min, { cell.Max.x, cell.Min.y + height } }, Control(m_Theme->StateTestSoft, m_Theme->StateTestBorder));
        f32 y = cell.Min.y + pad;
        for (const auto& wrapped : lines)
        {
            AddText({ { cell.Min.x + pad, y }, { cell.Max.x - pad, y + line } }, wrapped.ToView(), Font::Body, size, m_Theme->StateTestText,
                    UITextAlignment::MiddleLeft);
            y += line;
        }
        Advance(height);
    }

    void Ui::Caps(const std::string_view text)
    {
        std::string upper(text);
        std::ranges::transform(upper, upper.begin(), [](const char c)
                               { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); });
        const f32 size = (m_Theme->MicroLabelSize + 2.0f) * kCssToEngineType;
        const Rect cell = Allocate(0.0f);
        const f32 line = LineHeight(Font::Display, size);
        AddText({ cell.Min, { cell.Max.x, cell.Min.y + line } }, upper, Font::Display, size, m_Theme->TextMuted, UITextAlignment::MiddleLeft,
                std::max(m_Theme->MicroLabelTracking, 0.06f));
        Advance(line);
    }

    void Ui::Separator()
    {
        EndRow();
        const Rect cell = Allocate(0.0f);
        UIPanelComponent rule;
        rule.m_BackgroundColor = m_Theme->BorderSubtle;
        AddPanel({ cell.Min, { cell.Max.x, cell.Min.y + std::max(1.0f, Px(m_Theme->BorderWidth)) } }, rule);
        Advance(std::max(1.0f, Px(m_Theme->BorderWidth)));
    }

    void Ui::Spacing(const f32 units)
    {
        EndRow();
        m_Window.CursorY += Px(units > 0.0f ? units : m_Theme->SectionGap);
    }

    // ---- Controls --------------------------------------------------------------------

    bool Ui::Button(const std::string_view label, const bool enabled, const bool primary)
    {
        const u64 id = NextId(label);
        const Rect area = Allocate(ControlHeight());
        const auto state = Interact(id, area, enabled);
        const auto& theme = *m_Theme;
        glm::vec4 fill = primary ? theme.ActiveFill : theme.SurfaceRaised;
        glm::vec4 border = primary ? theme.ActiveBorder : theme.Border;
        glm::vec4 ink = primary ? theme.ActiveText : theme.Text;
        if (!enabled)
        {
            fill = theme.DisabledFill;
            border = theme.BorderSubtle;
            ink = theme.TextDisabled;
        }
        else if (state.Held)
        {
            fill = theme.Pressed;
            ink = theme.Text;
        }
        else if (state.Hovered)
        {
            // The primary action lightens a quarter toward the accent's hover tone and keeps its
            // ink: a full AccentHover fill is too light for Glacier Instrument's light ink.
            fill = primary ? glm::mix(theme.ActiveFill, theme.AccentHover, 0.25f) : theme.Hover;
            border = primary ? theme.AccentHover : theme.BorderStrong;
        }
        AddPanel(area, Control(fill, border, !enabled));
        AddText(area, label, primary ? Font::Display : Font::Body, BodySize(), ink, UITextAlignment::MiddleCenter);
        Advance(area.Size().y);
        return state.Clicked;
    }

    u32 Ui::Tabs(const std::span<const std::string_view> labels, const u32 selected)
    {
        EndRow();
        const Rect strip = Allocate(ControlHeight() + 8.0f);
        AddPanel(strip, Control(m_Theme->SurfaceInset, m_Theme->BorderSubtle));
        const f32 inset = Px(4.0f);
        const f32 width = (strip.Size().x - 2.0f * inset) / static_cast<f32>(std::max<sizet>(1, labels.size()));
        u32 chosen = selected;
        for (sizet i = 0; i < labels.size(); ++i)
        {
            const Rect tab{ { strip.Min.x + inset + width * static_cast<f32>(i), strip.Min.y + inset },
                            { strip.Min.x + inset + width * static_cast<f32>(i + 1), strip.Max.y - inset } };
            const bool on = i == selected;
            const auto state = Interact(NextId(labels[i]), tab, true);
            if (state.Clicked)
                chosen = static_cast<u32>(i);
            glm::vec4 fill = on ? m_Theme->ActiveFill : WithAlpha(m_Theme->SurfaceRaised, 0.0f);
            if (!on && state.Held)
                fill = m_Theme->Pressed;
            else if (!on && state.Hovered)
                fill = m_Theme->Hover;
            auto panel = Control(fill, on ? m_Theme->ActiveBorder : WithAlpha(m_Theme->BorderSubtle, 0.0f));
            AddPanel(tab, panel);
            AddText(tab, labels[i], on ? Font::Display : Font::Body, BodySize(), on ? m_Theme->ActiveText : m_Theme->Text,
                    UITextAlignment::MiddleCenter);
        }
        Advance(strip.Size().y);
        return chosen;
    }

    i32 Ui::Stepper(const std::string_view label, const std::string_view value, const bool canDecrease, const bool canIncrease,
                    const bool enabled)
    {
        const Rect row = Allocate(ControlHeight());
        const f32 size = BodySize();
        const f32 split = row.Min.x + row.Size().x * 0.40f;
        AddText({ row.Min, { split, row.Max.y } }, label, Font::Body, size, enabled ? m_Theme->Text : m_Theme->TextDisabled,
                UITextAlignment::MiddleLeft);
        const Rect field{ { split, row.Min.y }, row.Max };
        AddPanel(field, Control(enabled ? m_Theme->SurfaceInset : m_Theme->DisabledFill, m_Theme->BorderSubtle, !enabled));
        const f32 arrow = field.Size().y;
        const Rect left{ field.Min, { field.Min.x + arrow, field.Max.y } };
        const Rect right{ { field.Max.x - arrow, field.Min.y }, field.Max };
        i32 step = 0;
        for (const auto& [area, glyph, allowed, delta] : { std::tuple{ left, "<", canDecrease, -1 }, std::tuple{ right, ">", canIncrease, 1 } })
        {
            const bool active = enabled && allowed;
            const auto state = Interact(NextId(std::string(label) + glyph), area, active);
            if (state.Clicked)
                step = delta;
            if (active && (state.Hovered || state.Held))
                AddPanel(area, Control(state.Held ? m_Theme->Pressed : m_Theme->Hover, WithAlpha(m_Theme->Border, 0.0f)));
            AddText(area, glyph, Font::Display, size, active ? m_Theme->Accent : m_Theme->TextDisabled, UITextAlignment::MiddleCenter);
        }
        AddText({ { left.Max.x, field.Min.y }, { right.Min.x, field.Max.y } }, value, Font::Body, size,
                enabled ? m_Theme->Text : m_Theme->TextDisabled, UITextAlignment::MiddleCenter);
        Advance(row.Size().y);
        return step;
    }

    bool Ui::Toggle(const std::string_view label, bool& value, const bool enabled)
    {
        const u64 id = NextId(label);
        const Rect row = Allocate(ControlHeight());
        const auto state = Interact(id, row, enabled);
        const f32 size = BodySize();
        if (enabled && (state.Hovered || state.Held))
            AddPanel(row, Control(state.Held ? m_Theme->Pressed : m_Theme->Hover, WithAlpha(m_Theme->Border, 0.0f)));
        const f32 trackHeight = row.Size().y * 0.5f;
        const f32 trackWidth = trackHeight * 1.9f;
        const f32 pad = Px(m_Theme->PanelPadding * 0.6f);
        const Rect track{ { row.Max.x - pad - trackWidth, row.Min.y + (row.Size().y - trackHeight) * 0.5f },
                          { row.Max.x - pad, row.Min.y + (row.Size().y + trackHeight) * 0.5f } };
        AddText({ { row.Min.x + pad, row.Min.y }, { track.Min.x - pad, row.Max.y } }, label, Font::Body, size,
                enabled ? m_Theme->Text : m_Theme->TextDisabled, UITextAlignment::MiddleLeft);
        UIPanelComponent trackPanel = Control(value && enabled ? m_Theme->Accent : m_Theme->SurfaceInset, value ? m_Theme->ActiveBorder : m_Theme->Border,
                                              !enabled);
        trackPanel.m_Pill = true;
        AddPanel(track, trackPanel);
        const f32 knob = trackHeight - Px(6.0f);
        const f32 knobX = value ? track.Max.x - Px(3.0f) - knob : track.Min.x + Px(3.0f);
        UIPanelComponent knobPanel = Control(enabled ? (value ? m_Theme->TextInverse : m_Theme->TextMuted) : m_Theme->TextDisabled,
                                             WithAlpha(m_Theme->Border, 0.0f));
        if (!m_Theme->IsLight && value)
            knobPanel.m_BackgroundColor = m_Theme->Text;
        knobPanel.m_Pill = true;
        AddPanel({ { knobX, track.Min.y + Px(3.0f) }, { knobX + knob, track.Max.y - Px(3.0f) } }, knobPanel);
        // Not colour alone (U-21): the state is also written.
        AddText({ { track.Min.x - Px(80.0f), row.Min.y }, { track.Min.x - pad, row.Max.y } }, value ? "On" : "Off", Font::Body, size,
                enabled ? m_Theme->TextMuted : m_Theme->TextDisabled, UITextAlignment::MiddleRight);
        Advance(row.Size().y);
        if (!state.Clicked)
            return false;
        value = !value;
        return true;
    }

    bool Ui::Slider(const std::string_view label, i32& value, const i32 min, const i32 max, const std::string_view suffix)
    {
        const u64 id = NextId(label);
        const Rect row = Allocate(ControlHeight());
        const f32 size = BodySize();
        const f32 split = row.Min.x + row.Size().x * 0.40f;
        AddText({ row.Min, { split, row.Max.y } }, label, Font::Body, size, m_Theme->Text, UITextAlignment::MiddleLeft);
        const f32 readout = Px(90.0f);
        const Rect track{ { split, row.Min.y + row.Size().y * 0.3f }, { row.Max.x - readout, row.Max.y - row.Size().y * 0.3f } };
        // The hit area is the row's height, so the thin track is easy to grab.
        const Rect hit{ { track.Min.x, row.Min.y }, { track.Max.x, row.Max.y } };
        const auto state = Interact(id, hit, true);
        bool changed = false;
        if (state.Held && max > min && track.Size().x > 0.0f)
        {
            const f32 t = std::clamp((m_Mouse.x - track.Min.x) / track.Size().x, 0.0f, 1.0f);
            const i32 next = min + static_cast<i32>(std::lround(t * static_cast<f32>(max - min)));
            changed = next != value;
            value = next;
        }
        UIPanelComponent back = Control(m_Theme->SurfaceInset, state.Hovered || state.Held ? m_Theme->ActiveBorder : m_Theme->BorderSubtle);
        back.m_Pill = true;
        AddPanel(track, back);
        const f32 fraction = max > min ? static_cast<f32>(std::clamp(value, min, max) - min) / static_cast<f32>(max - min) : 0.0f;
        if (fraction > 0.0f)
        {
            UIPanelComponent fill = Control(m_Theme->Accent, WithAlpha(m_Theme->Accent, 0.0f));
            fill.m_Pill = true;
            AddPanel({ track.Min, { track.Min.x + track.Size().x * fraction, track.Max.y } }, fill);
        }
        AddText({ { track.Max.x, row.Min.y }, row.Max }, std::format("{}{}", value, suffix), Font::Body, size, m_Theme->Text,
                UITextAlignment::MiddleRight);
        Advance(row.Size().y);
        return changed;
    }

    void Ui::TableRow(const std::string_view left, const std::string_view right, const f32 leftShare)
    {
        const Rect cell = Allocate(0.0f);
        const f32 size = BodySize();
        const f32 gap = Px(m_Theme->PanelPadding);
        const f32 split = cell.Min.x + (cell.Size().x - gap) * leftShare;
        const auto leftLines = Wrap(left, Font::Display, size, split - cell.Min.x);
        const auto rightLines = Wrap(right, Font::Body, size, cell.Max.x - split - gap);
        const f32 line = LineHeight(Font::Body, size);
        const f32 height = line * static_cast<f32>(std::max(leftLines.Num(), rightLines.Num()));
        f32 y = cell.Min.y;
        for (const auto& value : leftLines)
        {
            AddText({ { cell.Min.x, y }, { split, y + line } }, value.ToView(), Font::Display, size, m_Theme->Text, UITextAlignment::MiddleLeft);
            y += line;
        }
        y = cell.Min.y;
        for (const auto& value : rightLines)
        {
            AddText({ { split + gap, y }, { cell.Max.x, y + line } }, value.ToView(), Font::Body, size, m_Theme->TextMuted, UITextAlignment::MiddleLeft);
            y += line;
        }
        Advance(height);
    }

    // ---- Scrolling -------------------------------------------------------------------

    void Ui::BeginScroll(const std::string_view id, const f32 height, const f32 reserveBelow)
    {
        OLO_CORE_ASSERT(m_InWindow && !m_InScroll, "[Menu] a scroll region outside a window, or nested");
        EndRow();
        m_InScroll = true;
        m_Scroll = {};
        m_Scroll.Id = m_Window.Id + "/" + std::string(id);
        const f32 bottom = height > 0.0f ? m_Window.CursorY + Px(height) : m_Window.Content.Max.y - Px(reserveBelow);
        m_Scroll.Area = { { m_Window.Content.Min.x, m_Window.CursorY }, { m_Window.Content.Max.x, std::max(bottom, m_Window.CursorY) } };

        auto& scroll = m_Scrolls[m_Scroll.Id];
        const f32 visible = m_Scroll.Area.Size().y;
        if (m_Input && m_Scroll.Area.Contains(m_Mouse) && m_Wheel != 0.0f)
            scroll.Offset -= m_Wheel * Px(60.0f);
        scroll.Offset = std::clamp(scroll.Offset, 0.0f, std::max(0.0f, scroll.Content - visible));

        Command clip;
        clip.Type = Command::Kind::PushClip;
        clip.Area = m_Scroll.Area;
        m_Recording.push_back(std::move(clip));
        m_ClipStack.Add(m_Scroll.Area);
        // Content keeps a margin from the scroll bar.
        m_Window.Content.Max.x -= Px(14.0f);
        m_Window.CursorY = m_Scroll.Area.Min.y - scroll.Offset;
        m_Scroll.Start = m_Window.CursorY;
    }

    void Ui::EndScroll()
    {
        OLO_CORE_ASSERT(m_InScroll, "[Menu] EndScroll without BeginScroll");
        EndRow();
        auto& scroll = m_Scrolls[m_Scroll.Id];
        scroll.Content = m_Window.CursorY - m_Scroll.Start;
        const f32 visible = m_Scroll.Area.Size().y;
        m_LastScrollOverflowed = scroll.Content > visible + 0.5f;

        Command pop;
        pop.Type = Command::Kind::PopClip;
        m_Recording.push_back(std::move(pop));
        m_ClipStack.Pop();
        m_Window.Content.Max.x += Px(14.0f);

        if (m_LastScrollOverflowed)
        {
            // A slim bar on the right: where the view is in the content.
            const f32 barWidth = Px(5.0f);
            const Rect rail{ { m_Scroll.Area.Max.x - barWidth, m_Scroll.Area.Min.y }, m_Scroll.Area.Max };
            UIPanelComponent railPanel = Control(m_Theme->SurfaceInset, WithAlpha(m_Theme->Border, 0.0f));
            railPanel.m_Pill = true;
            AddPanel(rail, railPanel);
            const f32 thumb = std::max(Px(24.0f), visible * visible / scroll.Content);
            const f32 travel = visible - thumb;
            const f32 top = rail.Min.y + (scroll.Content > visible ? travel * scroll.Offset / (scroll.Content - visible) : 0.0f);
            UIPanelComponent thumbPanel = Control(m_Theme->TextMuted, WithAlpha(m_Theme->Border, 0.0f));
            thumbPanel.m_Pill = true;
            AddPanel({ { rail.Min.x, top }, { rail.Max.x, top + thumb } }, thumbPanel);
        }
        m_Window.CursorY = m_Scroll.Area.Max.y + Px(m_Theme->RowGap * 1.5f);
        m_InScroll = false;
    }
} // namespace Kestrel::Menu
