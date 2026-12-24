#pragma once

#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Core/Window.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// KESTREL's Settings screen (issue #1759), opened from the main menu and the pause menu.
//
// It edits a copy of the player's settings (OloEngine/Core/UserSettings.h). Apply makes the copy
// live and saves it: the runtime applies it at the top of the next frame (window mode, vsync,
// quality tier, master volume) and it is read back on the next launch. Back leaves without
// applying. The tabs follow the issue: Graphics, Display, Audio, Controls, Interface.
namespace Kestrel
{
    namespace Menu
    {
        class Ui;
    } // namespace Menu

    class SettingsScreen
    {
      public:
        enum class Tab : u8
        {
            Graphics,
            Display,
            Audio,
            Controls,
            Interface
        };

        // Opens on the live settings, on `tab` when given (else the tab shown last). The Display
        // tab offers the window's video modes.
        void Open(std::optional<Tab> tab = std::nullopt);
        // The same without a window: the Display tab offers `modes`, `desktop` is the desktop's.
        // The menu captures render offscreen and open the screen this way.
        void Open(std::optional<Tab> tab, OloEngine::TArray<OloEngine::VideoMode> modes, OloEngine::VideoMode desktop);
        // The tab a --playtest-page=settings-<name> argument names, if any.
        [[nodiscard]] static std::optional<Tab> TabNamed(std::string_view name);
        void Close();
        [[nodiscard]] bool IsOpen() const
        {
            return m_Open;
        }
        // Draws the screen in the styled UI as a centred window, the game dimmed behind it when
        // `overGame`. Back (or Esc, see OnEscape) closes it.
        void Draw(Menu::Ui& ui, bool overGame);
        // Esc on the screen: leave it, as Back does.
        void OnEscape();

        // The copy being edited, and Apply's effect without the screen: for scripted checks
        // (--playtest-settings) that must change what a player would change.
        [[nodiscard]] OloEngine::UserSettingsData& Edited()
        {
            return m_Edit;
        }
        // Make the edited copy live and save it. Returns whether it was saved.
        bool Apply();

        // The keys KESTREL reads today, and the table of them: the Controls tab and the pause menu's
        // Keys page. The HUD's tooltips name the keys of what they stand on (HudTooltips.cs);
        // KestrelKeysScript.EveryKeyIsOnTheKeysPageAndInTheTooltipOfItsControl compares the two.
        struct KeyRow
        {
            const char* Keys;
            const char* Action;
        };
        [[nodiscard]] static std::span<const KeyRow> Keys();
        static void DrawKeys(Menu::Ui& ui);

        // The window mode as the screen names it.
        [[nodiscard]] static const char* ModeLabel(OloEngine::WindowMode mode);

      private:
        void DrawGraphics(Menu::Ui& ui);
        void DrawDisplay(Menu::Ui& ui);
        void DrawAudio(Menu::Ui& ui);
        void DrawControls(Menu::Ui& ui);
        void DrawInterface(Menu::Ui& ui);
        void DrawLoadReport(Menu::Ui& ui) const;

        // The sizes the Display tab offers for one window mode, built when the tab or the mode
        // changes, not every frame.
        struct SizeChoice
        {
            std::string Label;
            OloEngine::VideoMode Mode;
        };
        const std::vector<SizeChoice>& SizeChoices(OloEngine::WindowMode mode);

        std::vector<SizeChoice> m_SizeChoices;
        std::optional<OloEngine::WindowMode> m_SizeChoicesMode;
        OloEngine::UserSettingsData m_Edit;
        OloEngine::TArray<OloEngine::VideoMode> m_Modes;
        OloEngine::VideoMode m_Desktop;
        std::string m_Status;
        Tab m_Tab = Tab::Graphics;
        std::optional<Tab> m_SelectTab;
        bool m_Open = false;
        bool m_StatusIsError = false;
        // The live settings were applied but not written; Apply stays available to retry.
        bool m_Unsaved = false;
    };
} // namespace Kestrel
