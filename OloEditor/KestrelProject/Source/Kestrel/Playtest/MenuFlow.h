#pragma once

#include "OloEngine/Core/KeyCodes.h"
#include "OloEngine/Project/GameModule/GameAppShell.h"
#include "OloEngine/SaveGame/SaveGameManager.h"

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace OloEngine
{
    class Scene;
} // namespace OloEngine

// The in-game half of KESTREL's front end (issue #1759): the pause menu, and the scripted
// checks a packaged build runs with --playtest-menu-roundtrip and --playtest-settings[-check].
//
// Pause menu. Esc that no panel or tool consumed (Input::ConsumeKeyPress, the hook the HUD and
// the build mode call) opens it after the simulation tick that saw the press. It pauses the
// scene, so the simulation, its clock and every script stop, and offers Resume, Save (a save the
// player names; a name the resort already uses is replaced only after a question), Settings, Keys,
// Return to main menu and Quit. Return to main menu opens the launcher scene; the game scene is
// stopped and released like any scene switch, so the next game starts from its file.
namespace Kestrel
{
    namespace ResortSaves
    {
        class CurrentResort;
        class Notice;
    } // namespace ResortSaves
    class PlaytestShell;
    class SettingsScreen;
    namespace Menu
    {
        class Ui;
    } // namespace Menu

    class MenuFlow
    {
      public:
        enum class Choice : u8
        {
            None,
            // What the launcher should do for a scripted check, as if clicked.
            NewGame,
            Continue,
        };

        // What Frame asks the shell to do.
        struct Step
        {
            std::optional<OloEngine::GameAppShellRequest> Request;
            Choice Choose = Choice::None;
            // Picture mode, over the paused game (#2183).
            bool OpenPictureMode = false;
            // The game runs on and everything over it goes (#2347).
            bool HideInterface = false;
        };

        void Start(const OloEngine::GameAppShellLaunch& launch);
        // The running game's resort and the notice that shows what a save did. Both must outlive
        // this object. Without them the pause menu cannot save.
        void UseResort(ResortSaves::CurrentResort& resort, ResortSaves::Notice& notice)
        {
            m_Resort = &resort;
            m_Notice = &notice;
        }
        // Whether leaving the game (Return to main menu, Quit, the window's close button) autosaves
        // what changed since the last save (#2164). The shell turns it off with autosaves, for
        // benchmarks and for scripted checks.
        void SetAutosaveOnLeave(bool enabled)
        {
            m_AutosaveOnLeave = enabled;
        }
        // From the shell's SceneChanged: `started` is the new running scene.
        void SceneStarted(OloEngine::Scene& started, bool onShell, bool onGame);
        [[nodiscard]] Step Frame(OloEngine::Scene& running, bool onShell, bool onGame, SettingsScreen& settings);
        // Draws the pause menu (or the settings opened from it) in the styled UI. True when it drew.
        bool Draw(Menu::Ui& ui, bool onGame, SettingsScreen& settings);
        // The shell refused to open the main menu this flow asked for. A player's return keeps
        // the paused game, with the error on the pause menu, and answers true; a scripted check's
        // answers false, so the shell's failure policy ends it.
        [[nodiscard]] bool ReturnRefused();
        // Esc and the other keys while paused. True when the key was the menu's.
        bool KeyPressed(OloEngine::KeyCode key, OloEngine::Scene& running, bool onGame, SettingsScreen& settings);

        // The answer to a player who asks to close the game.
        enum class CloseAnswer : u8
        {
            Close,
            // A save is being written. The end of it asks again (Notice::OnEnded).
            Wait,
            // The last save failed and the player has not read why, or the save just asked for needs
            // another look: the reason is on screen.
            Stay,
        };
        // The one decision every way to close goes through: Quit, the window's close button, and
        // a save that ends while a close waits for it. A save the player asked for and no frame
        // has acted on yet starts first. It needs no later frame, because none runs while the
        // window is minimized.
        [[nodiscard]] CloseAnswer AskToClose(Menu::Ui& ui, bool onGame, SettingsScreen& settings,
                                             std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
        // Whether the last answer was Wait: the game closes when the save is written.
        [[nodiscard]] bool ClosesAfterSave() const
        {
            return m_ClosesAfterSave;
        }
        // Whether a save that ends should ask again: a close waits for it, or Quit was clicked and
        // no update has acted on it yet.
        [[nodiscard]] bool WantsToClose() const
        {
            return m_ClosesAfterSave || m_Requested == PauseAction::Quit;
        }

        [[nodiscard]] bool IsPaused() const
        {
            return m_Paused;
        }
        [[nodiscard]] bool IsScripted() const
        {
            return m_RoundTrip || m_SettingsChange || m_SettingsCheck || m_HoldPause || m_SaveLoad || m_SaveLoadCheck;
        }

      private:
        enum class PauseAction : u8
        {
            None,
            Resume,
            OpenSave,
            Save,
            Settings,
            Picture,
            HideInterface,
            MainMenu,
            Quit
        };

        // The pause menu's own pages.
        enum class Page : u8
        {
            Menu,
            Save,
            // "This name is already used": the save it would replace is m_Replacing.
            Replace,
            // The keys and what the mouse does.
            Keys
        };
        // Whether an autosave was started.
        bool AutosaveBeforeLeaving(OloEngine::Scene& running);
        void DrawSavePage(Menu::Ui& ui);
        void DrawReplacePage(Menu::Ui& ui);
        void DrawKeysPage(Menu::Ui& ui);
        void SubmitName();
        void SaveNamed(OloEngine::Scene& running);

        void Pause(OloEngine::Scene& running);
        void Resume(OloEngine::Scene& running);
        [[nodiscard]] Step RoundTripFrame(OloEngine::Scene& running, bool onShell, bool onGame);
        [[nodiscard]] Step SettingsFrame(bool onShell, SettingsScreen& settings);
        [[nodiscard]] Step SaveLoadFrame(OloEngine::Scene& running, bool onShell, bool onGame);

        PauseAction m_Requested = PauseAction::None;
        bool m_Paused = false;
        // The scene Pause paused; it lives at least until it resumes or the main menu opens.
        OloEngine::Scene* m_PausedScene = nullptr;
        // The running game; null on any other scene.
        OloEngine::Scene* m_GameScene = nullptr;
        bool m_AutosaveOnLeave = false;
        // A game autosaves on leaving once: a failed one is shown, and the next try to leave goes.
        bool m_LeaveAutosaveTried = false;
        bool m_ClosesAfterSave = false;
        // The close that waits has started its autosave.
        bool m_AutosavedToClose = false;
        Page m_Page = Page::Menu;
        std::string m_Name;
        bool m_NameSelected = false;
        std::string m_NameError;
        // A save the player asked for led to a question or an error: the frames it still has to be
        // on screen before the game closes without that save.
        u32 m_AnswerFramesOwed = 0;
        std::optional<OloEngine::SaveFileInfo> m_Replacing;
        u64 m_PausedAt = 0;
        u32 m_PausedFrames = 0;
        // A return to the main menu is waiting for the shell; the error if it was refused.
        bool m_Returning = false;
        std::string m_ReturnError;

        // --playtest-menu-roundtrip: a new game four times, each entered from the main menu and left
        // through the pause menu.
        bool m_RoundTrip = false;
        u32 m_Entry = 0;
        u32 m_Frames = 0;
        std::vector<std::string> m_StartDigests;
        std::vector<u64> m_StartEntities;
        u32 m_ResortsOpened = 0; // of these, how many had a rating and a ski patrol (World::OpenResort)
        std::vector<u64> m_ShellEntities;
        using WallClock = std::chrono::steady_clock;
        WallClock::time_point m_Sampled{};
        WallClock::time_point m_EscAt{};
        bool m_EscReleased = false;
        std::string m_RunningDigest;
        std::string m_PausedDigest;

        // --playtest-page=pause: New game, then Esc, and the pause menu stays open (captures).
        bool m_HoldPause = false;

        // --playtest-save-load: New game, run, pause, quick-save, quit. --playtest-save-load-check:
        // Continue from the main menu and log the loaded state for the harness to compare.
        struct SaveOutcome
        {
            bool Done = false;
            OloEngine::SaveLoadResult Result{};
            std::string Slot;
        };
        bool m_SaveLoad = false;
        bool m_SaveLoadCheck = false;
        bool m_SaveQueued = false;
        std::shared_ptr<SaveOutcome> m_SaveOutcome;
        ResortSaves::CurrentResort* m_Resort = nullptr;
        ResortSaves::Notice* m_Notice = nullptr;

        // --playtest-settings changes and saves; --playtest-settings-check reads them back.
        bool m_SettingsChange = false;
        bool m_SettingsCheck = false;
        u32 m_SettingsFrames = 0;
    };
} // namespace Kestrel
