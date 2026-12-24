#include "OloEnginePCH.h"

#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Playtest/FrameRateCounter.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UTF8.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Texture.h"
#include "OloEngine/UI/UIRenderer.h"

#include <algorithm>
#include <array>
#include <glm/glm.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <utility>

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

        // ASCII's own codes for the keys that edit or end a line of text.
        constexpr u32 kBackspace = 0x08;
        constexpr u32 kEnter = 0x0D;
        constexpr u32 kDelete = 0x7F;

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

    std::span<const FontCodepointRange> FontRanges()
    {
        // General Punctuation (U+2000-U+206F): dashes, typographic quotes, ellipsis, bullet.
        static constexpr std::array<FontCodepointRange, 3> kRanges{ FontCodepointRanges::Latin1, FontCodepointRanges::LatinExtA,
                                                                    FontCodepointRange{ 0x2000, 0x206F } };
        return kRanges;
    }

    glm::vec4 DimShade(const Theme& theme)
    {
        return theme.IsLight ? glm::vec4(0.09f, 0.13f, 0.18f, 0.35f) : glm::vec4(0.0f, 0.0f, 0.0f, 0.45f);
    }

    bool Ui::LoadFonts()
    {
        bool all = true;
        TArray<const Theme*> styles;
        for (const auto& theme : Themes())
            styles.Add(&theme);
        styles.Add(&FrontTheme());
        for (const Theme* const style : styles)
        {
            const Theme& theme = *style;
            for (const auto path : { theme.DisplayFont, theme.BodyFont })
            {
                const std::string key(path);
                if (m_Fonts.contains(key))
                    continue;
                Ref<OloEngine::Font> font;
                if (const auto resolved = ResolveFontPath(path); !resolved.empty())
                    font = OloEngine::Font::Create(resolved, FontRanges());
                if (!font || !font->IsLoaded())
                {
                    // No silent fallback: the screen still draws, in the engine's default font, and
                    // the log says which theme font is missing.
                    OLO_CORE_ERROR("[Menu] The {} theme's font {} could not be loaded; its screens use the default font", theme.DisplayName, path);
                    font = OloEngine::Font::GetDefault();
                    all = false;
                }
                m_Fonts.emplace(key, std::move(font));
            }
        }
        return all;
    }

    TArray<u32> Ui::MissingGlyphs(const std::string_view text) const
    {
        TArray<u32> missing;
        for (sizet i = 0; i < text.size();)
        {
            u32 codepoint = 0;
            sizet advance = 1;
            OloEngine::UTF8::DecodeCodepoint(text, i, codepoint, advance);
            i += std::max<sizet>(advance, 1);
            if (codepoint < 0x20)
                continue;
            for (const auto& [path, font] : m_Fonts)
            {
                if (!font || !font->FindGlyphWithFallback(codepoint).Glyph)
                    missing.Add(codepoint);
            }
        }
        return missing;
    }

    void Ui::OnMouseButton(const bool pressed, const glm::vec2 at)
    {
        m_Events.Add({ pressed ? InputEvent::Kind::Press : InputEvent::Kind::Release, at, Nav::None, 0.0f });
    }

    void Ui::OnScroll(const f32 notches, const glm::vec2 at)
    {
        if (std::isfinite(notches) && std::abs(notches) > 1e-6f)
            m_Events.Add({ InputEvent::Kind::Wheel, at, Nav::None, notches });
    }

    bool Ui::TakesText() const
    {
        // A click or key still waiting for its frame may move the focus: what follows it is not
        // for the field. The wheel never does.
        return m_LastTextField != 0 && std::ranges::all_of(m_Events, [](const InputEvent& event)
                                                           { return event.Type == InputEvent::Kind::Wheel; });
    }

    bool Ui::OnCharacter(const u32 codepoint)
    {
        if (!TakesText())
            return false;
        m_Typed.Add(codepoint);
        return true;
    }

    bool Ui::IsOverWindow(const glm::vec2 at) const
    {
        return std::ranges::any_of(m_LastWindows, [at](const Rect& window)
                                   { return window.Contains(at); });
    }

    bool Ui::OnKey(const KeyCode key)
    {
        if (!m_WasInteractive)
            return false;
        if (TakesText())
        {
            switch (key)
            {
                case Key::Backspace:
                    m_Typed.Add(kBackspace);
                    return true;
                case Key::Delete:
                    m_Typed.Add(kDelete);
                    return true;
                case Key::Enter:
                case Key::KPEnter:
                    m_Typed.Add(kEnter);
                    return true;
                // Space comes as a character, and the arrows do nothing in a text field.
                case Key::Space:
                case Key::Left:
                case Key::Right:
                    return true;
                default:
                    break;
            }
        }
        Nav nav = Nav::None;
        switch (key)
        {
            case Key::Down:
            case Key::Tab:
                nav = Nav::Next;
                break;
            case Key::Up:
                nav = Nav::Previous;
                break;
            case Key::Enter:
            case Key::KPEnter:
            case Key::Space:
                nav = Nav::Activate;
                break;
            case Key::Left:
                nav = Nav::Decrease;
                break;
            case Key::Right:
                nav = Nav::Increase;
                break;
            case Key::PageUp:
                nav = Nav::PageUp;
                break;
            case Key::PageDown:
                nav = Nav::PageDown;
                break;
            default:
                return false;
        }
        m_Events.Add({ InputEvent::Kind::Key, { 0.0f, 0.0f }, nav, 0.0f });
        return true;
    }

    void Ui::Begin(const u32 width, const u32 height, const Theme& theme, const bool input, const glm::vec2 cursor)
    {
        m_Screen = { static_cast<f32>(width), static_cast<f32>(height) };
        m_BaseScale = std::max(0.25f, std::min(m_Screen.x / 1920.0f, m_Screen.y / 1080.0f));
        m_Scale = m_BaseScale;
        // Every frame calls Begin, with or without a screen: look the fonts up only when the theme changes.
        if (m_Theme != &theme || !m_DisplayFont || !m_BodyFont)
        {
            m_Theme = &theme;
            const auto display = m_Fonts.find(std::string(theme.DisplayFont));
            const auto body = m_Fonts.find(std::string(theme.BodyFont));
            m_DisplayFont = display != m_Fonts.end() ? display->second : OloEngine::Font::GetDefault();
            m_BodyFont = body != m_Fonts.end() ? body->second : OloEngine::Font::GetDefault();
        }

        m_Input = input;
        m_Mouse = cursor;
        m_MousePressed = false;
        m_MouseReleased = false;
        m_Nav = Nav::None;
        m_FocusMoved = false;
        m_Wheel = 0.0f;
        if (!input)
        {
            // Another window (the feedback form) has the mouse and keys: what reached this kit
            // meanwhile is dropped, not replayed when it closes, and no hold survives it.
            m_Events.Reset();
            m_Typed.Reset();
            m_MouseDown = false;
            m_Active = 0;
        }
        // One event a frame, in arrival order: a press with the release right after it is one
        // (a click between two frames), and Up / Down move the focus over last frame's controls.
        i32 taken = 0;
        if (!m_Events.IsEmpty())
        {
            const auto& first = m_Events[0];
            taken = 1;
            switch (first.Type)
            {
                case InputEvent::Kind::Press:
                    m_MousePressed = true;
                    m_PressAt = first.At;
                    m_MouseDown = true;
                    if (m_Events.Num() > 1 && m_Events[1].Type == InputEvent::Kind::Release)
                    {
                        m_MouseReleased = true;
                        m_ReleaseAt = m_Events[1].At;
                        m_MouseDown = false;
                        taken = 2;
                    }
                    break;
                case InputEvent::Kind::Release:
                    m_MouseReleased = true;
                    m_ReleaseAt = first.At;
                    m_MouseDown = false;
                    break;
                case InputEvent::Kind::Wheel:
                    // Scrolls the region under the cursor where it was turned, after any click
                    // before it was taken.
                    m_Wheel = first.Notches;
                    m_WheelAt = first.At;
                    break;
                case InputEvent::Kind::Key:
                {
                    if (first.Key == Nav::PageUp || first.Key == Nav::PageDown)
                    {
                        // Scrolls the screen's scroll region; the focus stays where it is.
                        m_Nav = first.Key;
                        break;
                    }
                    const i32 count = m_LastFocusOrder.Num();
                    i32 at = -1;
                    for (i32 i = 0; i < count; ++i)
                    {
                        if (m_LastFocusOrder[i] == m_FocusId)
                            at = i;
                    }
                    if (count == 0)
                        break;
                    if (first.Key == Nav::Next || first.Key == Nav::Previous || at < 0)
                    {
                        // A move, or the first key on a screen with no focus: focus a control.
                        if (first.Key == Nav::Previous)
                            at = at < 0 ? count - 1 : (at + count - 1) % count;
                        else
                            at = at < 0 ? 0 : first.Key == Nav::Next ? (at + 1) % count
                                                                     : at;
                        m_FocusId = m_LastFocusOrder[at];
                        m_FocusMoved = true;
                    }
                    else
                    {
                        m_Nav = first.Key;
                    }
                    break;
                }
            }
        }
        if (taken > 0)
            m_Events.RemoveAt(0, taken);

        m_Recording.clear();
        m_Windows.Reset();
        m_ClipStack.Reset();
        m_IdUses.clear();
        m_InWindow = false;
        m_InScroll = false;
        m_RowColumns = 0;
        m_FocusOrder.Reset();
        m_Interactive = false;
        m_TextField = 0;
        m_FirstWindow.clear();
    }

    bool Ui::BeginWaiting()
    {
        if (m_Events.IsEmpty() && m_Typed.IsEmpty())
            return false;
        Begin(static_cast<u32>(m_Screen.x), static_cast<u32>(m_Screen.y), *m_Theme, m_Input, m_Mouse);
        return true;
    }

    void Ui::End()
    {
        OLO_CORE_ASSERT(!m_InWindow && !m_InScroll, "[Menu] a window or scroll region was left open");
        // A release ends any hold, clicked or not.
        if (m_MouseReleased)
            m_Active = 0;
        m_FocusScreen = m_FirstWindow;
        std::swap(m_LastFocusOrder, m_FocusOrder);
        std::swap(m_LastWindows, m_Windows);
        m_WasInteractive = m_Interactive;
        m_LastTextField = m_TextField;
        m_Typed.Reset();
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
                    UIRenderer::DrawPanel(command.Area.Min, size, command.Panel, -1, command.Scale);
                    break;
                case Command::Kind::Text:
                    UIRenderer::DrawUIText(command.Area.Min, size, command.Label, -1, command.Scale, command.Fit);
                    break;
                case Command::Kind::Picture:
                    // File-loaded textures are flipped vertically on load (stbi_set_flip_vertically_on_load_thread(1)),
                    // while the UI pass uses a Y-down projection; flip V so the top row draws at the top.
                    UIRenderer::DrawRect(command.Area.Min, size, command.Image, { 0.0f, 1.0f }, { 1.0f, 0.0f });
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
        // The label's size as drawn, after the player's UI text scale: the control grows with it.
        return Accessibility::ResolveFontSize(BodySize()) * 2.3f;
    }

    // ---- Recording -------------------------------------------------------------------

    void Ui::AddPanel(const Rect& area, const UIPanelComponent& panel)
    {
        Command command;
        command.Type = Command::Kind::Panel;
        command.Area = area;
        command.Scale = m_Scale;
        command.Panel = panel;
        m_Recording.push_back(std::move(command));
    }

    void Ui::AddText(const Rect& area, const std::string_view text, const Font font, const f32 sizeUnits, const glm::vec4& color,
                     const UITextAlignment alignment, const f32 tracking, const bool fit)
    {
        if (text.empty())
            return;
        Command command;
        command.Type = Command::Kind::Text;
        command.Area = area;
        command.Scale = m_Scale;
        command.Fit = fit;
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

    f32 Ui::TextWidth(const std::string_view text, const Font font, const f32 sizeUnits) const
    {
        const auto& asset = FontFor(font);
        const auto* data = asset ? asset->GetSlugData() : nullptr;
        const f32 pixels = Accessibility::ResolveFontSize(sizeUnits) * m_Scale;
        if (!data)
            return static_cast<f32>(text.size()) * pixels * 0.5f;
        const f64 span = static_cast<f64>(data->Metrics.AscenderY) - static_cast<f64>(data->Metrics.DescenderY);
        if (!std::isfinite(span) || std::abs(span) < 1e-12)
            return static_cast<f32>(text.size()) * pixels * 0.5f;
        return asset->MeasureLine(text, static_cast<f32>(1.0 / span), 0.0f) * pixels;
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
                // A word wider than the line on its own (a URL, a path) breaks between characters,
                // never inside a UTF-8 sequence.
                while (measure(line) > width && line.size() > 1)
                {
                    sizet cut = 0;
                    for (sizet at = 1; at <= line.size(); ++at)
                    {
                        if (at < line.size() && (static_cast<u8>(line[at]) & 0xC0u) == 0x80u)
                            continue;
                        if (measure(std::string_view(line).substr(0, at)) > width)
                            break;
                        cut = at;
                    }
                    if (cut == 0)
                    {
                        // Not even one character fits: it goes alone on its line.
                        cut = 1;
                        while (cut < line.size() && (static_cast<u8>(line[cut]) & 0xC0u) == 0x80u)
                            ++cut;
                    }
                    if (cut >= line.size())
                        break;
                    lines.Add(FString(std::string_view(line).substr(0, cut)));
                    line.erase(0, cut);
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

    bool Ui::Visible(const glm::vec2 point) const
    {
        return m_ClipStack.IsEmpty() || m_ClipStack.Last().Contains(point);
    }

    Ui::Interaction Ui::Interact(const u64 id, const Rect& area, const bool enabled, const bool focusable)
    {
        Interaction result;
        if (!enabled)
            return result;
        // Every enabled control takes the next place in the focus order (a control's own parts,
        // such as a stepper's arrows, do not).
        if (focusable)
            m_FocusOrder.Add(id);
        m_Interactive = true;
        if (!m_Input)
            return result;
        result.Focused = focusable && id == m_FocusId;
        if (result.Focused)
        {
            result.Activated = m_Nav == Nav::Activate;
            result.Clicked = result.Activated;
            result.Step = m_Nav == Nav::Decrease ? -1 : m_Nav == Nav::Increase ? 1
                                                                               : 0;
            // A control the keys focused or acted on is scrolled into view next frame.
            if (m_InScroll && (m_FocusMoved || (m_Nav != Nav::None && m_Nav != Nav::PageUp && m_Nav != Nav::PageDown)))
            {
                auto& scroll = m_Scrolls[m_Scroll.Id];
                if (area.Min.y < m_Scroll.Area.Min.y)
                    scroll.Offset -= m_Scroll.Area.Min.y - area.Min.y;
                else if (area.Max.y > m_Scroll.Area.Max.y)
                    scroll.Offset += area.Max.y - m_Scroll.Area.Max.y;
            }
        }
        result.Hovered = Visible(m_Mouse) && area.Contains(m_Mouse);
        if (m_MousePressed && Visible(m_PressAt) && area.Contains(m_PressAt))
        {
            m_Active = id;
            // The mouse took over: no control keeps the keyboard's focus ring.
            m_FocusId = 0;
        }
        result.Held = m_Active == id && m_MouseDown;
        if (m_Active == id && m_MouseReleased && Visible(m_ReleaseAt) && area.Contains(m_ReleaseAt))
            result.Clicked = true;
        return result;
    }

    void Ui::Focus(UIPanelComponent& panel) const
    {
        panel.m_BorderColor = m_Theme->Accent;
        panel.m_BorderWidth = std::max(2.0f, m_Theme->BorderWidth * 2.0f);
        panel.m_DashedBorder = false;
    }

    Ui::Rect Ui::Allocate(const f32 heightUnits)
    {
        OLO_CORE_ASSERT(m_InWindow, "[Menu] a widget outside a window");
        const Rect& content = m_Window.Content;
        const f32 height = Px(heightUnits);
        if (m_RowColumns > 0)
        {
            const f32 gap = Px(m_Theme->RowGap * 1.5f);
            if (m_RowColumns == 2 && m_RowFirstShare > 0.0f)
            {
                const f32 split = content.Min.x + (content.Size().x - gap) * std::min(m_RowFirstShare, 1.0f);
                return m_RowColumn == 0 ? Rect{ { content.Min.x, m_Window.CursorY }, { split, m_Window.CursorY + height } }
                                        : Rect{ { split + gap, m_Window.CursorY }, { content.Max.x, m_Window.CursorY + height } };
            }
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

    void Ui::BeginRow(const u32 columns, const f32 firstShare)
    {
        m_RowFirstShare = firstShare;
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

    void Ui::BeginWindow(const std::string_view id, const f32 width, const bool fillHeight, const bool dim, const Place place)
    {
        OLO_CORE_ASSERT(!m_InWindow, "[Menu] windows do not nest");
        m_InWindow = true;
        m_Window = {};
        m_Window.Id = std::string(id);

        if (dim)
        {
            UIPanelComponent shade;
            shade.m_BackgroundColor = DimShade(*m_Theme);
            AddPanel({ { 0.0f, 0.0f }, m_Screen }, shade);
        }

        if (m_FirstWindow.empty())
        {
            m_FirstWindow = m_Window.Id;
            // Another screen than last frame's: no focus, and a key meant for the old screen does
            // nothing here (Esc then Enter never activates the new screen's third button).
            if (m_FirstWindow != m_FocusScreen)
            {
                m_FocusId = 0;
                m_Nav = Nav::None;
                m_FocusMoved = false;
                m_MousePressed = false;
                m_MouseReleased = false;
                m_Wheel = 0.0f;
                m_Active = 0;
                m_Events.Reset();
                m_Typed.Reset();
            }
        }
        // A window taller than the screen (large UI text, a long warning) is drawn smaller, so all
        // of it stays on screen and reachable. Its height in units does not depend on the scale:
        // widths, text and gaps all scale together, so the text wraps the same at any scale.
        m_Scale = m_BaseScale;
        const f32 margin = Px(24.0f);
        const auto measured = m_WindowHeights.find(m_Window.Id);
        if (!fillHeight && measured != m_WindowHeights.end())
        {
            const f32 available = (m_Screen.y - 2.0f * margin) / m_BaseScale;
            if (measured->second > available)
                m_Scale = m_BaseScale * available / measured->second;
        }
        const f32 pixelWidth = std::min(Px(width), m_Screen.x - 2.0f * margin);
        f32 pixelHeight = m_Screen.y - 2.0f * margin;
        if (!fillHeight)
            pixelHeight = measured != m_WindowHeights.end() ? std::min(Px(measured->second), pixelHeight) : pixelHeight * 0.6f;
        const glm::vec2 min = place == Place::TopRight ? glm::vec2(m_Screen.x - margin - pixelWidth, margin)
                                                       : glm::vec2((m_Screen.x - pixelWidth) * 0.5f, (m_Screen.y - pixelHeight) * 0.5f);
        m_Window.Area = { min, min + glm::vec2(pixelWidth, pixelHeight) };
        const f32 padding = Px(m_Theme->PanelPadding * 2.0f);
        m_Window.Content = { m_Window.Area.Min + glm::vec2(padding), m_Window.Area.Max - glm::vec2(padding) };
        m_Window.CursorY = m_Window.Content.Min.y;
        m_Window.Panel = static_cast<u32>(m_Recording.size());
        AddPanel(m_Window.Area, Card());
        m_Windows.Add(m_Window.Area);
    }

    void Ui::EndWindow()
    {
        OLO_CORE_ASSERT(m_InWindow && !m_InScroll, "[Menu] EndWindow without BeginWindow, or inside a scroll region");
        EndRow();
        const f32 padding = Px(m_Theme->PanelPadding * 2.0f);
        // The space the content used, with the gap after its last line taken back, for the
        // next frame's height.
        const f32 used = m_Window.CursorY - Px(m_Theme->RowGap * 1.5f) - m_Window.Area.Min.y + padding;
        m_WindowHeights[m_Window.Id] = std::max(used, Px(60.0f)) / m_Scale;
        m_InWindow = false;
        m_Scale = m_BaseScale;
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

    void Ui::Toast(const std::string_view text, const bool caution)
    {
        OLO_CORE_ASSERT(!m_InWindow, "[Menu] a toast is drawn between windows");
        if (text.empty())
            return;
        const f32 pad = Px(m_Theme->PanelPadding);
        const f32 size = BodySize();
        const f32 widest = std::min(Px(760.0f), m_Screen.x - Px(48.0f));
        const f32 width = std::min(TextWidth(text, Font::Body, size) + 2.0f * pad + 2.0f, widest);
        const auto lines = Wrap(text, Font::Body, size, width - 2.0f * pad);
        const f32 line = LineHeight(Font::Body, size);
        const glm::vec2 min{ (m_Screen.x - width) * 0.5f, Px(96.0f) };
        const Rect area{ min, { min.x + width, min.y + line * static_cast<f32>(lines.Num()) + 2.0f * pad } };
        // The caution fill is a tint, made to lie on a card.
        const auto card = Card();
        AddPanel(area, card);
        if (caution)
        {
            auto tint = Control(m_Theme->StateTestSoft, m_Theme->StateTestBorder);
            tint.m_CornerRadii = card.m_CornerRadii;
            AddPanel(area, tint);
        }
        f32 y = area.Min.y + pad;
        for (const auto& wrapped : lines)
        {
            AddText({ { area.Min.x + pad, y }, { area.Max.x - pad, y + line } }, wrapped.ToView(), Font::Body, size,
                    caution ? m_Theme->StateTestText : m_Theme->Text, UITextAlignment::MiddleCenter);
            y += line;
        }
    }

    void Ui::Corner(const std::string_view text)
    {
        OLO_CORE_ASSERT(!m_InWindow, "[Menu] the corner is drawn between windows");
        if (text.empty())
            return;
        constexpr f32 size = FrameRateCounter::kType;
        const f32 pad = Px(6.0f), height = Px(FrameRateCounter::BoxHeight());
        const glm::vec2 min{ Px(FrameRateCounter::kInset), m_Screen.y - Px(FrameRateCounter::kInset) - height };
        const Rect area{ min, { min.x + TextWidth(text, Font::Body, size) + 2.0f * pad + 2.0f, min.y + height } };
        auto plate = Control(m_Theme->Surface, m_Theme->BorderSubtle);
        AddPanel(area, plate);
        AddText({ { area.Min.x + pad, area.Min.y }, { area.Max.x - pad, area.Max.y } }, text, Font::Body, size, m_Theme->Text, UITextAlignment::MiddleLeft);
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
        auto panel = Control(fill, border, !enabled);
        if (state.Focused)
            Focus(panel);
        AddPanel(area, panel);
        AddText(area, label, primary ? Font::Display : Font::Body, BodySize(), ink, UITextAlignment::MiddleCenter, 0.0f, /*fit=*/true);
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
        // The ids first, so Left / Right can hand the focus to the neighbour after the loop: a
        // focus moved inside it would reach the next tab and step again.
        std::array<u64, 8> ids{};
        OLO_CORE_ASSERT(labels.size() <= ids.size(), "[Menu] at most 8 tabs");
        const sizet tabs = std::min(labels.size(), ids.size());
        for (sizet i = 0; i < tabs; ++i)
            ids[i] = NextId(labels[i]);
        u64 focusNext = 0;
        for (sizet i = 0; i < tabs; ++i)
        {
            const Rect tab{ { strip.Min.x + inset + width * static_cast<f32>(i), strip.Min.y + inset },
                            { strip.Min.x + inset + width * static_cast<f32>(i + 1), strip.Max.y - inset } };
            const bool on = i == selected;
            const auto state = Interact(ids[i], tab, true);
            if (state.Clicked)
                chosen = static_cast<u32>(i);
            // Left / Right on the focused tab open its neighbour and move the focus with it.
            if (state.Step != 0)
            {
                const i32 next = std::clamp<i32>(static_cast<i32>(i) + state.Step, 0, static_cast<i32>(labels.size()) - 1);
                chosen = static_cast<u32>(next);
                focusNext = ids[static_cast<sizet>(next)];
            }
            glm::vec4 fill = on ? m_Theme->ActiveFill : WithAlpha(m_Theme->SurfaceRaised, 0.0f);
            if (!on && state.Held)
                fill = m_Theme->Pressed;
            else if (!on && state.Hovered)
                fill = m_Theme->Hover;
            auto panel = Control(fill, on ? m_Theme->ActiveBorder : WithAlpha(m_Theme->BorderSubtle, 0.0f));
            if (state.Focused)
                Focus(panel);
            AddPanel(tab, panel);
            AddText(tab, labels[i], on ? Font::Display : Font::Body, BodySize(), on ? m_Theme->ActiveText : m_Theme->Text,
                    UITextAlignment::MiddleCenter, 0.0f, /*fit=*/true);
        }
        if (focusNext != 0)
            m_FocusId = focusNext;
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
                UITextAlignment::MiddleLeft, 0.0f, /*fit=*/true);
        const Rect field{ { split, row.Min.y }, row.Max };
        // One focus stop for the row: Left / Right step it, Enter steps forward.
        const auto rowState = Interact(NextId(std::string(label) + "#row"), field, enabled && (canDecrease || canIncrease));
        auto fieldPanel = Control(enabled ? m_Theme->SurfaceInset : m_Theme->DisabledFill, m_Theme->BorderSubtle, !enabled);
        if (rowState.Focused)
            Focus(fieldPanel);
        AddPanel(field, fieldPanel);
        const f32 arrow = field.Size().y;
        const Rect left{ field.Min, { field.Min.x + arrow, field.Max.y } };
        const Rect right{ { field.Max.x - arrow, field.Min.y }, field.Max };
        i32 step = 0;
        if (rowState.Step < 0 && canDecrease)
            step = -1;
        else if ((rowState.Step > 0 || rowState.Activated) && canIncrease)
            step = 1;
        for (const auto& [area, glyph, allowed, delta] : { std::tuple{ left, "<", canDecrease, -1 }, std::tuple{ right, ">", canIncrease, 1 } })
        {
            const bool active = enabled && allowed;
            const auto state = Interact(NextId(std::string(label) + glyph), area, active, /*focusable=*/false);
            if (state.Clicked)
                step = delta;
            if (active && (state.Hovered || state.Held))
                AddPanel(area, Control(state.Held ? m_Theme->Pressed : m_Theme->Hover, WithAlpha(m_Theme->Border, 0.0f)));
            AddText(area, glyph, Font::Display, size, active ? m_Theme->Accent : m_Theme->TextDisabled, UITextAlignment::MiddleCenter);
        }
        AddText({ { left.Max.x, field.Min.y }, { right.Min.x, field.Max.y } }, value, Font::Body, size,
                enabled ? m_Theme->Text : m_Theme->TextDisabled, UITextAlignment::MiddleCenter, 0.0f, /*fit=*/true);
        Advance(row.Size().y);
        return step;
    }

    bool Ui::Toggle(const std::string_view label, bool& value, const bool enabled)
    {
        const u64 id = NextId(label);
        const Rect row = Allocate(ControlHeight());
        const auto state = Interact(id, row, enabled);
        const f32 size = BodySize();
        if (enabled && (state.Hovered || state.Held || state.Focused))
        {
            auto highlight = Control(state.Held ? m_Theme->Pressed : state.Hovered ? m_Theme->Hover
                                                                                   : WithAlpha(m_Theme->Hover, 0.0f),
                                     WithAlpha(m_Theme->Border, 0.0f));
            if (state.Focused)
                Focus(highlight);
            AddPanel(row, highlight);
        }
        const f32 trackHeight = row.Size().y * 0.5f;
        const f32 trackWidth = trackHeight * 1.9f;
        const f32 pad = Px(m_Theme->PanelPadding * 0.6f);
        const Rect track{ { row.Max.x - pad - trackWidth, row.Min.y + (row.Size().y - trackHeight) * 0.5f },
                          { row.Max.x - pad, row.Min.y + (row.Size().y + trackHeight) * 0.5f } };
        AddText({ { row.Min.x + pad, row.Min.y }, { track.Min.x - Px(80.0f), row.Max.y } }, label, Font::Body, size,
                enabled ? m_Theme->Text : m_Theme->TextDisabled, UITextAlignment::MiddleLeft, 0.0f, /*fit=*/true);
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
        if (!state.Clicked && state.Step == 0)
            return false;
        value = !value;
        return true;
    }

    bool Ui::Slider(const std::string_view label, i32& value, const i32 min, const i32 max, const std::string_view suffix)
    {
        return DrawSlider(label, value, min, max, std::format("{}{}", max, suffix), [suffix](const i32 now)
                          { return std::format("{}{}", now, suffix); });
    }

    bool Ui::Slider(const std::string_view label, i32& value, const i32 min, const i32 max, const std::string_view shown,
                    const std::string_view widest)
    {
        // The text of the value the frame began with: one frame behind a drag.
        return DrawSlider(label, value, min, max, widest, [shown](i32)
                          { return std::string(shown); });
    }

    bool Ui::DrawSlider(const std::string_view label, i32& value, const i32 min, const i32 max, const std::string_view widest,
                        const std::function<std::string(i32)>& text)
    {
        const u64 id = NextId(label);
        const Rect row = Allocate(ControlHeight());
        const f32 size = BodySize();
        const f32 split = row.Min.x + row.Size().x * 0.40f;
        AddText({ row.Min, { split, row.Max.y } }, label, Font::Body, size, m_Theme->Text, UITextAlignment::MiddleLeft, 0.0f, /*fit=*/true);
        // Room for the widest readout at the drawn text size, so it never runs into the track.
        const f32 readout = TextWidth(widest, Font::Body, size) + Px(m_Theme->PanelPadding);
        const Rect track{ { split, row.Min.y + row.Size().y * 0.3f }, { row.Max.x - readout, row.Max.y - row.Size().y * 0.3f } };
        // The hit area is the row's height, so the thin track is easy to grab.
        const Rect hit{ { track.Min.x, row.Min.y }, { track.Max.x, row.Max.y } };
        const auto state = Interact(id, hit, true);
        // A change is a different value at the end of the frame: a press and release between two
        // frames that ends where it started changed nothing.
        const i32 entry = value;
        const auto setFrom = [&](const f32 x)
        {
            if (max <= min || track.Size().x <= 0.0f)
                return;
            const f32 t = std::clamp((x - track.Min.x) / track.Size().x, 0.0f, 1.0f);
            value = min + static_cast<i32>(std::lround(t * static_cast<f32>(max - min)));
        };
        // Where the press landed, then the drag, then where it was let go: a press and release
        // between two frames still sets the value.
        if (m_Active == id && m_MousePressed)
            setFrom(m_PressAt.x);
        if (state.Held)
            setFrom(m_Mouse.x);
        else if (m_Active == id && m_MouseReleased)
            setFrom(m_ReleaseAt.x); // a drag ends where it was let go, on the track or past its end
        if (state.Step != 0 && max > min)
        {
            // Left / Right move a twentieth of the range (5 % of a volume).
            value = std::clamp(value + state.Step * std::max(1, (max - min) / 20), min, max);
        }
        UIPanelComponent back = Control(m_Theme->SurfaceInset, state.Hovered || state.Held ? m_Theme->ActiveBorder : m_Theme->BorderSubtle);
        if (state.Focused)
            Focus(back);
        back.m_Pill = true;
        AddPanel(track, back);
        const f32 fraction = max > min ? static_cast<f32>(std::clamp(value, min, max) - min) / static_cast<f32>(max - min) : 0.0f;
        if (fraction > 0.0f)
        {
            UIPanelComponent fill = Control(m_Theme->Accent, WithAlpha(m_Theme->Accent, 0.0f));
            fill.m_Pill = true;
            AddPanel({ track.Min, { track.Min.x + track.Size().x * fraction, track.Max.y } }, fill);
        }
        AddText({ { track.Max.x, row.Min.y }, row.Max }, text(value), Font::Body, size, m_Theme->Text,
                UITextAlignment::MiddleRight);
        Advance(row.Size().y);
        return value != entry;
    }

    bool Ui::TextField(const std::string_view label, std::string& text, bool& selected, const u32 maxCharacters)
    {
        const u64 id = NextId(label);
        const Rect row = Allocate(ControlHeight());
        const f32 size = BodySize();
        const f32 split = row.Min.x + row.Size().x * 0.18f;
        const Rect field{ { split, row.Min.y }, row.Max };
        // The first frame of its screen: ready to type.
        if (m_FocusScreen != m_FirstWindow && m_FocusId == 0)
            m_FocusId = id;
        const auto state = Interact(id, field, true);
        // Enter that reached the field as a key: it came after another key or click.
        bool entered = state.Activated;
        // A character is its lead byte with the continuation bytes after it.
        const auto isLead = [](const char c)
        { return (static_cast<u8>(c) & 0xC0u) != 0x80u; };
        // Typed into this field, even when a key after it has moved the focus on by now.
        if (m_Input && m_LastTextField == id)
        {
            for (const u32 codepoint : m_Typed)
            {
                if (codepoint == kEnter)
                {
                    // What was typed after it is for the screen that follows.
                    entered = true;
                    break;
                }
                if (codepoint == kDelete || (codepoint == kBackspace && selected))
                {
                    text.clear();
                    selected = false;
                    continue;
                }
                if (codepoint == kBackspace)
                {
                    sizet cut = text.empty() ? 0 : text.size() - 1;
                    while (cut > 0 && !isLead(text[cut]))
                        --cut;
                    text.resize(cut);
                    continue;
                }
                const bool drawable = codepoint >= 0x20 && (codepoint < 0x7F || codepoint > 0x9F) &&
                                      std::ranges::any_of(FontRanges(), [codepoint](const FontCodepointRange& range)
                                                          { return codepoint >= range.First && codepoint <= range.Last; });
                if (!drawable)
                    continue;
                if (std::exchange(selected, false))
                    text.clear();
                if (static_cast<u32>(std::ranges::count_if(text, isLead)) < maxCharacters)
                    OloEngine::UTF8::EncodeCodepoint(codepoint, text);
            }
        }
        // After the characters: OnCharacter takes none while a click waits, so they came before it.
        if (m_Active == id || state.Clicked)
        {
            // A click in the field keeps the text and puts the caret at its end.
            m_FocusId = id;
            selected = selected && state.Activated;
        }
        const bool focused = m_FocusId == id;
        if (focused)
            m_TextField = id;

        AddText({ row.Min, { split, row.Max.y } }, label, Font::Body, size, m_Theme->Text, UITextAlignment::MiddleLeft, 0.0f, /*fit=*/true);
        auto panel = Control(m_Theme->SurfaceInset, m_Theme->Border);
        if (focused)
            Focus(panel);
        AddPanel(field, panel);
        const f32 pad = Px(m_Theme->PanelPadding * 0.6f);
        const Rect inner{ { field.Min.x + pad, field.Min.y }, { field.Max.x - pad, field.Max.y } };
        const f32 width = std::min(TextWidth(text, Font::Body, size), inner.Size().x);
        const f32 line = LineHeight(Font::Body, size);
        const f32 top = (field.Min.y + field.Max.y - line) * 0.5f;
        if (focused && selected && !text.empty())
            AddPanel({ { inner.Min.x, top }, { inner.Min.x + width, top + line } }, Control(m_Theme->ActiveFill, WithAlpha(m_Theme->Border, 0.0f)));
        AddText(inner, text, Font::Body, size, focused && selected ? m_Theme->ActiveText : m_Theme->Text, UITextAlignment::MiddleLeft, 0.0f,
                /*fit=*/true);
        if (focused && !selected)
        {
            UIPanelComponent caret;
            caret.m_BackgroundColor = m_Theme->Accent;
            const f32 x = std::min(inner.Min.x + width + Px(2.0f), inner.Max.x);
            AddPanel({ { x, top }, { x + std::max(1.0f, Px(2.0f)), top + line } }, caret);
        }
        Advance(row.Size().y);
        return entered;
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
        if (m_Input && m_Scroll.Area.Contains(m_WheelAt) && std::abs(m_Wheel) > 1e-6f)
            scroll.Offset -= m_Wheel * Px(60.0f);
        // Page Up / Page Down: the keyboard's way through a long page (the Controls table has no
        // control to focus), most of a visible height at a time.
        if (m_Input && (m_Nav == Nav::PageUp || m_Nav == Nav::PageDown))
            scroll.Offset += (m_Nav == Nav::PageDown ? 1.0f : -1.0f) * visible * 0.85f;
        scroll.Offset = std::clamp(scroll.Offset, 0.0f, std::max(0.0f, scroll.Content - visible));

        Command clip;
        clip.Type = Command::Kind::PushClip;
        clip.Area = m_Scroll.Area;
        // The lamp of a focused entry hangs in front of its line.
        if (m_Window.Bare)
            clip.Area.Min.x -= Px(40.0f);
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

    // ---- The main menu (#2208) --------------------------------------------------------

    void Ui::Picture(const Ref<Texture2D>& picture, const glm::vec2 min, const glm::vec2 size)
    {
        if (!picture)
            return;
        Command command;
        command.Type = Command::Kind::Picture;
        command.Area = { min, min + size };
        command.Image = picture;
        m_Recording.push_back(std::move(command));
    }

    void Ui::Shape(const glm::vec2 min, const glm::vec2 size, const glm::vec4& color, const f32 radius)
    {
        UIPanelComponent panel;
        panel.m_BackgroundColor = color;
        // Panels take their radii in units; the shape comes in pixels.
        panel.m_CornerRadii = glm::vec4(radius / std::max(m_Scale, 0.01f));
        AddPanel({ min, min + size }, panel);
    }

    void Ui::BeginColumn(const std::string_view id, const glm::vec2 at, const f32 width)
    {
        BeginWindow(id, width);
        // The same window, without its card and its padding, at a place of its own.
        m_Recording.erase(m_Recording.begin() + m_Window.Panel, m_Recording.end());
        const auto measured = m_WindowHeights.find(m_Window.Id);
        const f32 height = measured != m_WindowHeights.end() ? measured->second : 0.0f;
        const f32 screen = m_Screen.y / m_BaseScale;
        constexpr f32 margin = 24.0f;
        // Like a window that is taller than the screen, one that would reach over an edge is drawn
        // smaller, so large text (Settings > Interface) keeps every entry reachable.
        const f32 available = std::max(at.y < 0.0f ? screen + at.y - margin : screen - at.y - margin, margin);
        m_Scale = height > available ? m_BaseScale * available / height : m_BaseScale;
        const f32 top = at.y < 0.0f ? m_Screen.y + at.y * m_BaseScale - Px(height) : at.y * m_BaseScale;
        const glm::vec2 min{ at.x * m_BaseScale, top };
        const f32 pixelWidth = std::min(width * m_BaseScale, m_Screen.x - min.x - margin * m_BaseScale);
        m_Window.Area = { min, min + glm::vec2(pixelWidth, Px(height)) };
        m_Window.Content = m_Window.Area;
        m_Window.CursorY = min.y;
        m_Window.Bare = true;
    }

    void Ui::Fine(const std::string_view text)
    {
        Paragraph(text, Font::Body, 14.0f * kCssToEngineType, m_Theme->TextMuted);
    }

    void Ui::Headline(const std::string_view text, const f32 size, const f32 tracking)
    {
        const f32 units = size * kCssToEngineType;
        const Rect cell = Allocate(0.0f);
        const f32 line = LineHeight(Font::Display, units);
        AddText({ cell.Min, { cell.Max.x, cell.Min.y + line } }, text, Font::Display, units, m_Theme->Text, UITextAlignment::MiddleLeft, tracking, /*fit=*/true);
        Advance(line);
    }

    namespace
    {
        // How far an entry the player is on moves, and where its lamp hangs, in units.
        constexpr f32 kEntryStep = 18.0f;
        constexpr f32 kLampSize = 9.0f;
        constexpr f32 kLampGap = 17.0f;
    } // namespace

    void Ui::Lamp(const glm::vec2 before)
    {
        const f32 size = Px(kLampSize);
        const glm::vec2 centre = before - glm::vec2(Px(kLampGap), 0.0f);
        const glm::vec4 light = m_Theme->Accent;
        for (const auto& [scale, alpha] : { std::pair{ 3.4f, 0.16f }, std::pair{ 2.1f, 0.28f }, std::pair{ 1.0f, 1.0f } })
        {
            const f32 across = size * scale;
            Shape(centre - glm::vec2(across * 0.5f), glm::vec2(across), WithAlpha(light, alpha), across * 0.5f);
        }
    }

    bool Ui::Entry(const std::string_view label, const f32 size)
    {
        const u64 id = NextId(label);
        const f32 units = size * kCssToEngineType;
        const f32 line = LineHeight(Font::Display, units) * 1.12f;
        const Rect cell = Allocate(0.0f);
        // Its word is the target, not the empty line beside it.
        const f32 width = std::min(TextWidth(label, Font::Display, units) + Px(kEntryStep * 2.0f), cell.Size().x);
        const Rect area{ cell.Min, { cell.Min.x + width, cell.Min.y + line } };
        const auto state = Interact(id, area, true);
        const bool on = state.Focused || state.Hovered;
        const f32 step = on ? Px(kEntryStep) : 0.0f;
        const Rect text{ { area.Min.x + step, area.Min.y }, { std::max(area.Max.x, area.Min.x + step) + step, area.Max.y } };
        if (on)
            Lamp({ text.Min.x, (area.Min.y + area.Max.y) * 0.5f });
        AddText(text, label, Font::Display, units, state.Held ? m_Theme->AccentHover : on ? m_Theme->Accent
                                                                                          : m_Theme->Text,
                UITextAlignment::MiddleLeft);
        Advance(line);
        return state.Clicked;
    }

    bool Ui::PictureEntry(const std::string_view label, const std::string_view caption, const std::span<const std::string> lines,
                          const Ref<Texture2D>& picture, const glm::vec2 pictureSize)
    {
        const u64 id = NextId(label);
        const Rect cell = Allocate(0.0f);
        const f32 labelSize = 46.0f * kCssToEngineType;
        const f32 captionSize = 27.0f * kCssToEngineType;
        const f32 lineSize = 22.0f * kCssToEngineType;
        const glm::vec2 frame{ Px(pictureSize.x), Px(pictureSize.y) };
        const f32 left = cell.Min.x + (picture ? frame.x + Px(28.0f) : 0.0f);
        const f32 width = std::max(cell.Max.x - left, Px(60.0f));

        struct Line
        {
            FString Value;
            Font Face = Font::Body;
            f32 Size = 0.0f;
            glm::vec4 Color{};
        };
        // std::vector, not TArray: a type inside a function cannot state that it may be relocated.
        std::vector<Line> text;
        text.push_back({ FString(label), Font::Display, labelSize, m_Theme->Text });
        if (!caption.empty())
            text.push_back({ FString(caption), Font::Display, captionSize, m_Theme->Text });
        for (const auto& value : lines)
        {
            for (auto& wrapped : Wrap(value, Font::Body, lineSize, width))
                text.push_back({ std::move(wrapped), Font::Body, lineSize, m_Theme->TextMuted });
        }
        f32 textHeight = 0.0f;
        for (const auto& line : text)
            textHeight += LineHeight(line.Face, line.Size);
        const f32 height = std::max(textHeight, picture ? frame.y : 0.0f);
        const Rect area{ cell.Min, { cell.Max.x, cell.Min.y + height } };
        const auto state = Interact(id, area, true);
        const bool on = state.Focused || state.Hovered;
        if (on)
            Lamp({ area.Min.x, (area.Min.y + area.Max.y) * 0.5f });
        if (picture)
        {
            // A frame in the accent says it too, for a player who does not see the lamp.
            const f32 y = area.Min.y + (height - frame.y) * 0.5f;
            const f32 border = Px(on ? 3.0f : 1.0f);
            Shape(glm::vec2(area.Min.x, y) - glm::vec2(border), frame + glm::vec2(border * 2.0f), on ? m_Theme->Accent : m_Theme->BorderStrong, Px(3.0f));
            Picture(picture, { area.Min.x, y }, frame);
        }
        f32 y = area.Min.y + (height - textHeight) * 0.5f;
        for (sizet i = 0; const auto& line : text)
        {
            const f32 tall = LineHeight(line.Face, line.Size);
            AddText({ { left, y }, { left + width, y + tall } }, line.Value.ToView(), line.Face, line.Size, on && i == 0 ? m_Theme->Accent : line.Color,
                    UITextAlignment::MiddleLeft, 0.0f, /*fit=*/true);
            y += tall;
            ++i;
        }
        Advance(height);
        return state.Clicked;
    }
} // namespace Kestrel::Menu
