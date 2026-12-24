#pragma once

#include "Kestrel/Playtest/MenuTheme.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Scene/Components.h"

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace OloEngine
{
    class Font;
} // namespace OloEngine

// The styled screens of KESTREL's front end (#1759): the main menu, Settings and the pause menu,
// drawn in the game's own UI (the rounded, bordered, shadowed surfaces of #2080's UIShapes and the
// fonts and colours of #2075's three themes), not ImGui.
//
// An immediate-mode kit, because the app shell's screens are immediate-mode code over any scene,
// including a paused one whose scripts and UI entities do not run. Each frame the shell calls
// Begin, the widget calls (which read the mouse and answer clicks at once), and End; that records
// a list of panels and text. Render draws the last ended list in the running scene's UI pass
// (Scene::SetUIOverlay, GameAppShell's DrawOverlay), after the scene's own UI. Nothing is added to
// the scene, so the menus never reach a save, a state digest or an entity count.
//
// Layout is in mockup pixels at 1920 x 1080 (KestrelChrome's unit), scaled to the window: Scale()
// pixels per unit, the smaller of width / 1920 and height / 1080. Controls grow with the player's
// UI text scale; a window whose content is taller than the screen is drawn smaller to fit it.
//
// Input comes as events, not polled state, so the shell holds a ScopedGameplayInputCapture while
// a screen is up and the game under it sees no click, key or wheel: the shell passes the mouse's
// button and wheel events (OnMouseButton, OnScroll) and the keyboard's navigation keys (OnKey).
// A press and release between two frames is still a click. Up / Down / Tab move the focus over
// the screen's controls, Enter or Space activates the focused one, Left / Right change a stepper,
// a switch, a slider or the tabs.
namespace Kestrel::Menu
{
    // The characters the menu fonts carry: Latin-1 and Latin Extended-A (names in the credits) and
    // general punctuation (the en dash of a year range, typographic quotes). A character outside
    // them draws as a missing-glyph box.
    [[nodiscard]] std::span<const OloEngine::FontCodepointRange> FontRanges();

    // The shade a window with `dim` lays over the scene behind it: a cool slate wash on the light
    // theme, black on the dark ones.
    [[nodiscard]] glm::vec4 DimShade(const Theme& theme);

    enum class Ink : u8
    {
        Normal,
        Muted,
        Accent,
    };

    class Ui
    {
      public:
        // Loads every theme's fonts once (the shell's Start): never while a frame draws. False when
        // a theme font is missing (logged; its screens use the default font).
        bool LoadFonts();
        // The characters of `text` (UTF-8, from space up) that a loaded theme font has no glyph
        // for, once per font that lacks it: what would draw as a missing-glyph box. After LoadFonts.
        [[nodiscard]] OloEngine::TArray<u32> MissingGlyphs(std::string_view text) const;

        // Starts a frame at the window's framebuffer size with the cursor at `cursor` (framebuffer
        // pixels). `input` false ignores the mouse and keys (another window, such as the feedback
        // form, has them). Call every frame, with or without a screen, so a button held from
        // before a screen opened never reads as a click on it.
        void Begin(u32 width, u32 height, const Theme& theme, bool input, glm::vec2 cursor);
        // Starts an extra frame like the last one for clicks, keys and characters no frame has
        // taken yet. False, and no frame started, when none wait.
        [[nodiscard]] bool BeginWaiting();
        // Ends the frame: what it recorded is what Render draws until the next End.
        void End();
        // Draws the last ended frame. Called from the scene's UI pass; only draws.
        void Render(u32 width, u32 height) const;

        // The left mouse button went down or up at `at`; the next Begin takes it.
        void OnMouseButton(bool pressed, glm::vec2 at);
        // Wheel notches (y > 0 away from the user) at `at`, in order with the clicks and keys.
        void OnScroll(f32 notches, glm::vec2 at);
        // A character the player typed; the focused text field takes it on the next frame.
        // True when a text field has the focus.
        bool OnCharacter(u32 codepoint);
        // A navigation key while the last frame showed controls: true when it was the menu's.
        bool OnKey(OloEngine::KeyCode key);
        // Whether the last ended frame showed a control the player can use.
        [[nodiscard]] bool WantsInput() const
        {
            return m_WasInteractive;
        }
        // Whether a window of the last ended frame covers `at` (framebuffer pixels).
        [[nodiscard]] bool IsOverWindow(glm::vec2 at) const;

        [[nodiscard]] f32 Scale() const
        {
            return m_Scale;
        }
        [[nodiscard]] const Theme& CurrentTheme() const
        {
            return *m_Theme;
        }

        // Where a card stands: in the middle, or at the top right, where it leaves the scene it is
        // about in view (the picture mode).
        enum class Place : u8
        {
            Centre,
            TopRight,
        };
        // A card, `width` units wide (at most the screen). Its height fits
        // its content as the previous frame measured it, at most the screen's; `fillHeight` uses
        // the screen's height. `dim` darkens the scene behind it (the pause menu).
        void BeginWindow(std::string_view id, f32 width, bool fillHeight = false, bool dim = false, Place place = Place::Centre);
        // A window without a card, for the main menu (#2208): its content stands on the picture behind
        // it. `at` is its upper left corner in units from the screen's; a negative y puts its lower edge
        // that far above the screen's instead. EndWindow ends it.
        void BeginColumn(std::string_view id, glm::vec2 at, f32 width);
        void EndWindow();

        // Behind every window, before the first of a frame: a picture, and a plain shape with round
        // corners, both in framebuffer pixels. They take no input.
        void Picture(const OloEngine::Ref<OloEngine::Texture2D>& picture, glm::vec2 min, glm::vec2 size);
        void Shape(glm::vec2 min, glm::vec2 size, const glm::vec4& color, f32 radius);
        [[nodiscard]] glm::vec2 Screen() const
        {
            return m_Screen;
        }

        // Text, wrapped at the content width. Title uses the display font; `factor` scales it.
        void Title(std::string_view text, f32 factor = 1.0f);
        void Text(std::string_view text, Ink ink = Ink::Normal);
        void Note(std::string_view text);
        // The smallest print, for what only a tester looks up (the build).
        void Fine(std::string_view text);
        // A warning in the theme's caution colours that does not rely on colour alone: it starts
        // with "Note:" (U-21), added when the text does not already.
        void Warning(std::string_view text);
        // A short message at the top of the screen, over any window, that takes no input and
        // ends no window's focus. Call between windows. `caution` draws it in the
        // colours Warning uses; its words must say what is wrong (U-21).
        void Toast(std::string_view text, bool caution);
        // The frame-rate display's text in the lower left corner, small, over everything and taking
        // no input (FrameRateCounter.h). Call between windows; empty text draws nothing.
        void Corner(std::string_view text);
        // Small tracked capitals over a section.
        void Caps(std::string_view text);
        void Separator();
        void Spacing(f32 units = 0.0f);

        // The main menu's large widgets (#2208), sized in mockup pixels at 1920 x 1080. A line in the
        // display font; `tracking` spaces its letters, in ems.
        void Headline(std::string_view text, f32 size, f32 tracking = 0.0f);
        // A button that is only its word: the focused or pointed one turns to the accent, moves a little
        // and gets a lamp in front, so it is not told by colour alone (U-21). True when clicked.
        bool Entry(std::string_view label, f32 size = 42.0f);
        // An entry with a picture before it and lines under it. `caption` stands between the two,
        // in the display font; without a picture the text moves to its place.
        bool PictureEntry(std::string_view label, std::string_view caption, std::span<const std::string> lines,
                          const OloEngine::Ref<OloEngine::Texture2D>& picture, glm::vec2 pictureSize);

        // A full-width button (or the next cell of a row). True on the frame it is clicked.
        // `primary` uses the active fill: the screen's main action.
        bool Button(std::string_view label, bool enabled = true, bool primary = false);
        // The widgets until EndRow share one line in `columns` equal cells.
        // With two columns, `firstShare` (0 to 1) gives the first one that share of the width.
        void BeginRow(u32 columns, f32 firstShare = 0.0f);
        void EndRow();

        // A tab strip; returns the tab clicked this frame, else `selected`.
        [[nodiscard]] u32 Tabs(std::span<const std::string_view> labels, u32 selected);
        // "Label ........ < value >": returns -1 or +1 when an arrow is clicked, else 0.
        [[nodiscard]] i32 Stepper(std::string_view label, std::string_view value, bool canDecrease, bool canIncrease, bool enabled = true);
        // A switch; flips `value` and returns true when clicked.
        bool Toggle(std::string_view label, bool& value, bool enabled = true);
        // A segmented track from `min` to `max`; click or drag to set. True when it changed.
        bool Slider(std::string_view label, i32& value, i32 min, i32 max, std::string_view suffix);
        // The same for a value that is no whole number: `shown` is its text (a time, a distance),
        // and `widest` the longest text it can have, which the track leaves room for.
        bool Slider(std::string_view label, i32& value, i32 min, i32 max, std::string_view shown, std::string_view widest);
        // A line of text the player edits, at most `maxCharacters` long. It takes the focus when
        // its screen opens. While `selected`, the text is replaced by the first character typed
        // (Backspace clears it), as a selected default is in any other form. Only characters the
        // menu fonts carry are taken. True when Enter was pressed in it.
        bool TextField(std::string_view label, std::string& text, bool& selected, u32 maxCharacters);
        // Two wrapped columns, the left `leftShare` of the width (the Controls table).
        void TableRow(std::string_view left, std::string_view right, f32 leftShare = 0.42f);

        // A region `height` units tall (0: the rest of the window, less `reserveBelow` units)
        // that clips and scrolls its content with the mouse wheel and Page Up / Page Down.
        void BeginScroll(std::string_view id, f32 height = 0.0f, f32 reserveBelow = 0.0f);
        void EndScroll();
        // Whether the last ended scroll region had more content than it shows.
        [[nodiscard]] bool LastScrollOverflowed() const
        {
            return m_LastScrollOverflowed;
        }

      private:
        struct Rect
        {
            glm::vec2 Min{ 0.0f };
            glm::vec2 Max{ 0.0f };

            [[nodiscard]] bool Contains(glm::vec2 point) const
            {
                return point.x >= Min.x && point.y >= Min.y && point.x < Max.x && point.y < Max.y;
            }
            [[nodiscard]] glm::vec2 Size() const
            {
                return Max - Min;
            }
        };

        struct Command
        {
            enum class Kind : u8
            {
                Panel,
                Text,
                Picture,
                PushClip,
                PopClip,
            };
            Kind Type = Kind::Panel;
            Rect Area;
            OloEngine::UIPanelComponent Panel;
            OloEngine::UITextComponent Label;
            OloEngine::Ref<OloEngine::Texture2D> Image;
            // A control's one-line label shrinks to its cell (with an ellipsis) rather than spill.
            bool Fit = false;
            // The window's scale when it was recorded (a window can be drawn smaller to fit).
            f32 Scale = 1.0f;
        };

        enum class Nav : u8
        {
            None,
            Next,
            Previous,
            Activate,
            Decrease,
            Increase,
            // Page Up / Page Down: scroll the screen's scroll region by most of its height.
            PageUp,
            PageDown,
        };

        // One mouse transition or navigation key, in the order it came.
        struct InputEvent
        {
            enum class Kind : u8
            {
                Press,
                Release,
                Key,
                Wheel,
            };
            Kind Type = Kind::Key;
            glm::vec2 At{ 0.0f };
            Nav Key = Nav::None;
            f32 Notches = 0.0f;
        };

        struct Scroll
        {
            f32 Offset = 0.0f;
            f32 Content = 0.0f;
        };

        struct Window
        {
            std::string Id;
            Rect Area;
            Rect Content;
            f32 CursorY = 0.0f;
            u32 Panel = 0;
            // BeginColumn: no card around it.
            bool Bare = false;
        };

        struct ScrollFrame
        {
            std::string Id;
            Rect Area;
            f32 Start = 0.0f;
        };

        enum class Font : u8
        {
            Display,
            Body,
        };

        // Interaction state of a widget rectangle; `id` is stable across frames. An enabled widget
        // also takes the next place in the keyboard focus order.
        struct Interaction
        {
            bool Hovered = false;
            bool Held = false;
            bool Clicked = false;
            bool Focused = false;
            // Enter or Space while focused (also counted in Clicked).
            bool Activated = false;
            // Left (-1) or Right (+1) while focused.
            i32 Step = 0;
        };
        [[nodiscard]] Interaction Interact(u64 id, const Rect& area, bool enabled, bool focusable = true);
        [[nodiscard]] u64 NextId(std::string_view label);

        // Both Sliders; `text` is the readout of a value.
        bool DrawSlider(std::string_view label, i32& value, i32 min, i32 max, std::string_view widest, const std::function<std::string(i32)>& text);

        // The next cell of the current line: the whole content width, or a row's column.
        [[nodiscard]] Rect Allocate(f32 heightUnits);
        void Advance(f32 heightPixels);

        void AddPanel(const Rect& area, const OloEngine::UIPanelComponent& panel);
        // The small light in front of the entry the player is on; `before` is where the entry starts.
        void Lamp(glm::vec2 before);
        void AddText(const Rect& area, std::string_view text, Font font, f32 sizeUnits, const glm::vec4& color,
                     OloEngine::UITextAlignment alignment, f32 tracking = 0.0f, bool fit = false);
        // The focus ring on a focused control's panel.
        void Focus(OloEngine::UIPanelComponent& panel) const;
        [[nodiscard]] bool Visible(glm::vec2 point) const;
        // Wraps `text` into lines no wider than `width` pixels, at the font's measured widths.
        [[nodiscard]] OloEngine::TArray<OloEngine::FString> Wrap(std::string_view text, Font font, f32 sizeUnits, f32 width) const;
        [[nodiscard]] f32 LineHeight(Font font, f32 sizeUnits) const;
        [[nodiscard]] f32 TextWidth(std::string_view text, Font font, f32 sizeUnits) const;
        // A text block: wrapped lines from the cursor.
        void Paragraph(std::string_view text, Font font, f32 sizeUnits, const glm::vec4& color);

        [[nodiscard]] OloEngine::UIPanelComponent Card() const;
        [[nodiscard]] OloEngine::UIPanelComponent Control(const glm::vec4& fill, const glm::vec4& border, bool dashed = false) const;
        [[nodiscard]] const OloEngine::Ref<OloEngine::Font>& FontFor(Font font) const;
        [[nodiscard]] f32 Px(f32 units) const
        {
            return units * m_Scale;
        }
        [[nodiscard]] f32 BodySize() const;
        [[nodiscard]] f32 ControlHeight() const;

        // Fonts by path, loaded once.
        std::unordered_map<std::string, OloEngine::Ref<OloEngine::Font>> m_Fonts;
        OloEngine::Ref<OloEngine::Font> m_DisplayFont;
        OloEngine::Ref<OloEngine::Font> m_BodyFont;

        const Theme* m_Theme = &Themes()[0];
        f32 m_Scale = 1.0f;
        glm::vec2 m_Screen{ 0.0f };

        // Input waiting for the next frames, in arrival order. A frame takes one event (a press
        // with its release counts as one), so each acts on the screen as the one before it left
        // it; a screen change drops what is left, so no event meant for one screen acts on another.
        OloEngine::TArray<InputEvent> m_Events;
        // Input this frame.
        glm::vec2 m_Mouse{ 0.0f };
        bool m_Input = false;
        bool m_MouseDown = false;
        bool m_MousePressed = false;
        glm::vec2 m_PressAt{ 0.0f };
        bool m_MouseReleased = false;
        glm::vec2 m_ReleaseAt{ 0.0f };
        f32 m_Wheel = 0.0f;
        glm::vec2 m_WheelAt{ 0.0f };
        Nav m_Nav = Nav::None;
        // The keys moved the focus this frame: the focused control scrolls into view.
        bool m_FocusMoved = false;
        // The widget the mouse went down on, until it comes up.
        u64 m_Active = 0;
        // Keyboard focus: the focused control's id (0 for none), and the focus order of the
        // enabled controls the last frame drew and this one draws. By id, so a control that
        // becomes disabled loses the focus instead of passing it to its neighbour.
        u64 m_FocusId = 0;
        OloEngine::TArray<u64> m_FocusOrder;
        OloEngine::TArray<u64> m_LastFocusOrder;
        // What was typed since the last frame, for the text field that had the focus then: its
        // characters with Backspace, Delete and Enter as control characters, in one order, so a
        // quick correction or an Enter acts on the text as it was at that moment.
        OloEngine::TArray<u32> m_Typed;
        u64 m_TextField = 0;
        u64 m_LastTextField = 0;
        [[nodiscard]] bool TakesText() const;
        std::string m_FocusScreen;
        std::string m_FirstWindow;
        bool m_Interactive = false;
        bool m_WasInteractive = false;
        // This window's scale: Scale() unless its content is taller than the screen.
        f32 m_BaseScale = 1.0f;

        // Recording.
        // std::vector, not TArray: a command holds UI components, whose std::string text field is
        // binding surface and not trivially relocatable (engine-owned-containers.md).
        std::vector<Command> m_Recording;
        std::vector<Command> m_Ready;
        OloEngine::TArray<Rect> m_ClipStack;
        bool m_InWindow = false;
        Window m_Window;
        // The windows this frame drew, and the last ended one.
        OloEngine::TArray<Rect> m_Windows;
        OloEngine::TArray<Rect> m_LastWindows;
        bool m_InScroll = false;
        ScrollFrame m_Scroll;
        u32 m_RowColumns = 0;
        u32 m_RowColumn = 0;
        f32 m_RowFirstShare = 0.0f;
        f32 m_RowHeight = 0.0f;
        std::unordered_map<u64, u32> m_IdUses;
        // Each window's content height in units, measured the frame before.
        std::unordered_map<std::string, f32> m_WindowHeights;
        std::unordered_map<std::string, Scroll> m_Scrolls;
        bool m_LastScrollOverflowed = false;
    };
} // namespace Kestrel::Menu
