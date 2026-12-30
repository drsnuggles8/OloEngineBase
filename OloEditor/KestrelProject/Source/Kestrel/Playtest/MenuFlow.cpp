#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/StyledMenu.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Playtest/SettingsScreen.h"

#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/GamepadManager.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/InputActionManager.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Frames the scripted checks let a scene run before acting, so its scripts have ticked.
        constexpr u32 kSettleFrames = 30;
        // Wall time, not frames: a Vulkan frame here is several times shorter than an OpenGL one,
        // and the simulation steps at a fixed rate whatever the frame rate.
        // The least time the running state is watched before Esc: many simulation steps.
        constexpr auto kRunningSpan = std::chrono::seconds(1);
        // The least time the round trip keeps the pause menu open while the state must hold.
        constexpr auto kPausedSpan = std::chrono::seconds(2);
        constexpr u32 kPausedFrames = 30;
        constexpr auto kEscTimeout = std::chrono::seconds(10);
        constexpr u32 kRoundTripEntries = 4;
        // What --playtest-settings chooses and --playtest-settings-check expects.
        constexpr u32 kCheckWidth = 1600;
        constexpr u32 kCheckHeight = 900;
        constexpr f32 kCheckVolume = 0.35f;
        constexpr f32 kCheckTurnSpeed = 1.5f;
        constexpr auto kStillSaving = "The last save is still being written. Try again in a moment.";
        // Half a second at 60 frames a second, less at a higher rate: long enough that a close asked
        // for together with the save does not go through before the question is on screen.
        constexpr u32 kAnswerFrames = 30;

        [[nodiscard]] u64 EntityCount(const Scene& scene)
        {
            return static_cast<u64>(scene.GetAllEntitiesWith<IDComponent>().size());
        }

        [[nodiscard]] std::optional<u64> SimulatedSecond(const Scene& scene)
        {
            if (const auto* clock = Clock::Find(scene); clock && clock->Pacing.Initialized)
                return Clock::Now(scene);
            return std::nullopt;
        }

        // How long one tick of the clock takes at the speed the game last ran at: six real seconds at speed 1. An empty
        // resort's state changes only with a tick, so nothing shorter shows whether the game runs or is paused.
        [[nodiscard]] std::chrono::milliseconds TickSpan(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            const u64 rate = clock ? Clock::RateOf(*clock, clock->Pacing.LastRunningSpeed) : 0;
            return std::chrono::milliseconds(rate == 0 ? 0 : static_cast<u64>(clock->TickSeconds) * 1'000 / rate);
        }

        // The size a windowed 1600x900 request gets: the window code clamps it to the work area.
        [[nodiscard]] bool WindowedAtCheckSize(const Window& window)
        {
            const VideoMode desktop = window.GetDesktopMode();
            const u32 width = std::min(kCheckWidth, desktop.Width);
            const u32 height = std::min(kCheckHeight, desktop.Height);
            return window.GetWindowMode() == WindowMode::Windowed && window.GetWidth() <= width && window.GetHeight() <= height &&
                   window.GetWidth() + 64 >= width && window.GetHeight() + 64 >= height;
        }
    } // namespace

    void MenuFlow::Start(const GameAppShellLaunch& launch)
    {
        m_RoundTrip = launch.HasArgument("--playtest-menu-roundtrip");
        m_SettingsChange = launch.HasArgument("--playtest-settings");
        m_SettingsCheck = launch.HasArgument("--playtest-settings-check");
        m_HoldPause = launch.HasArgument("--playtest-page=pause");
        m_SaveLoad = launch.HasArgument("--playtest-save-load");
        m_SaveLoadCheck = launch.HasArgument("--playtest-save-load-check");
    }

    void MenuFlow::SceneStarted(Scene& started, const bool onShell, const bool onGame)
    {
        // A scene starts unpaused, and keys pressed in the scene before it are not its own.
        m_Paused = false;
        m_PausedScene = nullptr;
        m_GameScene = onGame ? &started : nullptr;
        m_LeaveAutosaveTried = false;
        m_AutosavedToClose = false;
        m_Page = Page::Menu;
        m_Requested = PauseAction::None;
        m_PausedFrames = 0;
        m_Returning = false;
        m_ReturnError.clear();
        Input::DiscardPendingKeyPresses();
        if (m_HoldPause || m_SaveLoad || m_SaveLoadCheck)
            m_Frames = 0;
        if (m_SaveLoadCheck && onGame)
        {
            // Restored before OnRuntimeStart and before any step: the saved state itself.
            OLO_CORE_INFO("[Menu] Continued at second {}: state {}", SimulatedSecond(started).value_or(0), StateDigest::Compute(started).ToString());
        }
        if (!m_RoundTrip)
            return;
        m_Frames = 0;
        m_EscAt = {};
        m_EscReleased = false;
        if (onGame)
        {
            // Before the first update: the state the scene file and the module give it, so two new
            // games compare equal unless something leaked between them.
            const auto digest = StateDigest::Compute(started).ToString();
            m_StartDigests.push_back(digest);
            m_StartEntities.push_back(EntityCount(started));
            m_ResortsOpened += World::IsOpenResort(started) ? 1u : 0u;
            OLO_CORE_INFO("[Menu] Round trip {}: the game started with {} entities, state {}", m_Entry + 1, m_StartEntities.back(), digest);
        }
        else if (onShell)
        {
            m_ShellEntities.push_back(EntityCount(started));
        }
    }

    MenuFlow::Step MenuFlow::Frame(Scene& running, const bool onShell, const bool onGame, SettingsScreen& settings)
    {
        // Taken every frame, so an Esc from the main menu never pauses the next game.
        const bool escape = Input::TakeUnconsumedTickPress(Key::Escape);

        Step step;
        if (m_RoundTrip)
            step = RoundTripFrame(running, onShell, onGame);
        else if (m_SettingsChange || m_SettingsCheck)
            step = SettingsFrame(onShell, settings);
        else if (m_SaveLoad || m_SaveLoadCheck)
            step = SaveLoadFrame(running, onShell, onGame);
        else if (m_HoldPause)
        {
            // A player's path to the pause menu: New game from the menu, then Esc.
            ++m_Frames;
            if (onShell && m_Frames == kSettleFrames)
                step.Choose = Choice::NewGame;
            else if (onGame && !m_Paused && m_Frames == kSettleFrames * 4)
                Input::OnKeyAction(Key::Escape, true);
            else if (onGame && !m_Paused && m_Frames == kSettleFrames * 4 + 1)
                Input::OnKeyAction(Key::Escape, false);
        }
        if (step.Request)
            return step;

        if (!onGame)
            return step;
        if (!m_Paused)
        {
            if (escape)
                Pause(running);
            return step;
        }

        ++m_PausedFrames;
        switch (std::exchange(m_Requested, PauseAction::None))
        {
            case PauseAction::None:
                break;
            case PauseAction::Resume:
                Resume(running);
                break;
            case PauseAction::OpenSave:
                m_Page = Page::Save;
                m_Name = m_Resort->OfferedSaveName(running);
                m_NameSelected = true;
                m_NameError.clear();
                break;
            case PauseAction::Save:
                SaveNamed(running);
                break;
            case PauseAction::Settings:
                settings.Open();
                break;
            case PauseAction::Picture:
                step.OpenPictureMode = true;
                break;
            case PauseAction::HideInterface:
                Resume(running);
                step.HideInterface = true;
                break;
            case PauseAction::MainMenu:
                // A save still being written ends first, so that what changed after it is
                // autosaved too: the choice stands, and is taken again on the next frame.
                if (m_AutosaveOnLeave && !IsScripted() && m_Notice && m_Notice->Saving())
                {
                    m_Requested = PauseAction::MainMenu;
                    break;
                }
                settings.Close();
                // The world is captured now, on this frame; the file is written after the game is gone.
                (void)AutosaveBeforeLeaving(running);
                OLO_CORE_INFO("[Menu] Returning to the main menu");
                m_Returning = true;
                m_ReturnError.clear();
                step.Request = GameAppShellRequest::Open(PlaytestShell::ShellScene);
                break;
            case PauseAction::Quit:
                OLO_CORE_INFO("[Menu] Quit from the pause menu");
                step.Request = GameAppShellRequest::Quit();
                break;
        }
        return step;
    }

    void MenuFlow::Pause(Scene& running)
    {
        running.SetPaused(true);
        m_Paused = true;
        m_PausedScene = &running;
        m_Page = Page::Menu;
        m_PausedFrames = 0;
        m_PausedAt = SimulatedSecond(running).value_or(0);
        OLO_CORE_INFO("[Menu] Paused at simulated second {}", m_PausedAt);
    }

    bool MenuFlow::ReturnRefused()
    {
        if (!std::exchange(m_Returning, false) || IsScripted())
            return false;
        // The runtime refuses before it stops the running scene, so the game is still there,
        // paused behind this menu: the player can resume it or quick-save.
        m_ReturnError = "The main menu could not be opened (see OloEngine.log). Your game is still running.";
        OLO_CORE_ERROR("[Menu] The main menu could not be opened; the paused game stays");
        return true;
    }

    void MenuFlow::Resume(Scene& running)
    {
        running.SetPaused(false);
        m_Paused = false;
        m_PausedScene = nullptr;
        m_ReturnError.clear();
        // Back in the game: the next leave autosaves what is played from here.
        m_LeaveAutosaveTried = false;
        // A choice clicked on the menu but not yet acted on (Quit, then Esc before the next
        // frame) belongs to this pause only: it never acts on the next one.
        m_Requested = PauseAction::None;
        // The keys used in the menu were latched for the next simulation tick; drop them, so
        // the Esc that closed the menu does not also reach the HUD.
        Input::EndScriptTick();
        InputActionManager::EndScriptTick();
        GamepadManager::EndScriptTick();
        Input::DiscardPendingKeyPresses();
        OLO_CORE_INFO("[Menu] Resumed");
    }

    bool MenuFlow::Draw(Menu::Ui& ui, const bool onGame, SettingsScreen& settings)
    {
        if (m_AnswerFramesOwed > 0)
            --m_AnswerFramesOwed;
        if (!onGame || !m_Paused)
            return false;
        if (settings.IsOpen())
        {
            settings.Draw(ui, /*overGame=*/true);
            return true;
        }

        if (m_Page == Page::Save)
        {
            DrawSavePage(ui);
            return true;
        }
        if (m_Page == Page::Replace)
        {
            DrawReplacePage(ui);
            return true;
        }
        if (m_Page == Page::Keys)
        {
            DrawKeysPage(ui);
            return true;
        }

        // The mountain is dimmed behind the menu, so the menu reads as the focus.
        ui.BeginWindow("Pause", 520.0f, /*fillHeight=*/false, /*dim=*/true);
        ui.Title("Paused");
        ui.Note("The mountain waits while this menu is open.");
        // To play this winter again, or to share it. Only a paused scene is drawn over.
        if (const auto* simulation = m_PausedScene ? Simulation::Find(*m_PausedScene) : nullptr)
            ui.Note(std::format("Winter number {}", simulation->WorldSeed));
        if (!m_ReturnError.empty())
            ui.Warning(m_ReturnError);
        ui.Spacing();
        if (ui.Button("Resume", true, /*primary=*/true))
            m_Requested = PauseAction::Resume;
        if (ui.Button("Save", m_Resort && m_Notice))
            m_Requested = PauseAction::OpenSave;
        if (ui.Button("Settings"))
            m_Requested = PauseAction::Settings;
        if (ui.Button("Picture mode (F9)"))
            m_Requested = PauseAction::Picture;
        if (ui.Button("Hide the interface (F10)"))
            m_Requested = PauseAction::HideInterface;
        if (ui.Button("Keys and mouse"))
            m_Page = Page::Keys;
        if (ui.Button("Return to main menu"))
            m_Requested = PauseAction::MainMenu;
        if (ui.Button("Quit to desktop"))
            m_Requested = PauseAction::Quit;
        ui.Spacing();
        ui.Note("Progress since your last save is lost when you leave. F5 makes a quick save.");
        ui.EndWindow();
        return true;
    }

    void MenuFlow::DrawKeysPage(Menu::Ui& ui)
    {
        ui.BeginWindow("PauseKeys", 900.0f, /*fillHeight=*/false, /*dim=*/true);
        ui.Title("Keys and mouse");
        ui.BeginRow(4);
        if (ui.Button("Back"))
            m_Page = Page::Menu;
        ui.EndRow();
        ui.BeginScroll("Keys", 700.0f);
        SettingsScreen::DrawKeys(ui);
        ui.EndScroll();
        ui.EndWindow();
    }

    void MenuFlow::DrawSavePage(Menu::Ui& ui)
    {
        ui.BeginWindow("PauseSave", 760.0f, /*fillHeight=*/false, /*dim=*/true);
        ui.Title("Save");
        bool submit = ui.TextField("Name", m_Name, m_NameSelected, ResortSaves::kMaxNameCharacters);
        if (!m_NameError.empty())
            ui.Warning(m_NameError);
        ui.Note("A named save stays until you replace or delete it. You find it under Load in the main menu.");
        ui.Spacing();
        ui.BeginRow(2);
        submit |= ui.Button("Save", true, /*primary=*/true);
        if (ui.Button("Back"))
            m_Page = Page::Menu;
        else if (submit)
            SubmitName();
        ui.EndRow();
        ui.EndWindow();
    }

    void MenuFlow::DrawReplacePage(Menu::Ui& ui)
    {
        ui.BeginWindow("PauseReplace", 760.0f, /*fillHeight=*/false, /*dim=*/true);
        ui.Title("Replace this save?");
        const auto row = ResortSaves::Describe(*m_Replacing);
        ui.Text(row.Label);
        ui.Note(row.Detail);
        ui.Text("This resort already has a save with this name. Replacing it cannot be undone.");
        ui.Spacing();
        ui.BeginRow(2);
        // The safe answer comes first, so Enter pressed once too often replaces nothing.
        if (ui.Button("Choose another name"))
            m_Page = Page::Save;
        if (ui.Button("Replace"))
            m_Requested = PauseAction::Save;
        ui.EndRow();
        ui.EndWindow();
    }

    void MenuFlow::SubmitName()
    {
        m_Name = ResortSaves::CleanName(m_Name);
        m_NameSelected = false;
        m_NameError.clear();
        m_Replacing.reset();
        if (m_Name.empty())
            m_NameError = "Type a name for this save.";
        else if (m_Notice->Saving())
            m_NameError = kStillSaving;
        else if (m_Replacing = m_Resort->FindNamed(m_Name); m_Replacing)
            m_Page = Page::Replace;
        else
            m_Requested = PauseAction::Save;
        m_AnswerFramesOwed = m_Requested == PauseAction::Save ? 0 : kAnswerFrames;
    }

    void MenuFlow::SaveNamed(Scene& running)
    {
        m_AnswerFramesOwed = kAnswerFrames;
        // F5 can start a save between the question and its answer. One save at a time, or the first
        // to end would read as the end of both.
        if (m_Notice->Saving())
        {
            m_Page = Page::Save;
            m_NameError = kStillSaving;
            m_Replacing.reset();
            return;
        }
        // The player's yes covers the save they were shown, so only its slot is written over, and
        // only while it still holds that save: a second game can have replaced it since.
        if (m_Replacing && !m_Replacing->IsUnchanged())
        {
            m_Page = Page::Save;
            m_NameError = "That save has changed since the question was asked. Nothing was replaced. Save again to see it.";
            m_Replacing.reset();
            return;
        }
        m_AnswerFramesOwed = 0;
        const std::string slot = m_Replacing ? m_Replacing->FilePath.stem().string() : m_Resort->NewNamedSlot();
        m_Replacing.reset();
        m_Page = Page::Menu;
        auto ended = m_Resort->WhenEnded(running, m_Notice->Begin(m_Name));
        if (slot.empty())
        {
            ResortSaves::Refuse(std::move(ended));
            return;
        }
        const auto queued = SaveGameManager::Save(running, slot, m_Resort->NamedSaveText(running, m_Name), {}, std::move(ended), m_Resort->PlayedSeconds());
        if (queued != SaveLoadResult::Pending)
            OLO_CORE_WARN("[Menu] Could not queue the save to {} ({})", slot, ToString(queued));
    }

    MenuFlow::CloseAnswer MenuFlow::AskToClose(Menu::Ui& ui, const bool onGame, SettingsScreen& settings,
                                               const std::chrono::steady_clock::time_point now)
    {
        m_ClosesAfterSave = false;
        if (!m_Notice)
            return CloseAnswer::Close;
        // Not while the main menu opens: the paused scene is about to go.
        if (onGame && m_Paused && !m_Returning)
        {
            // These frames only take the input that waits; the player does not see them.
            u32 owed = m_AnswerFramesOwed;
            while (m_Requested == PauseAction::None && !settings.IsOpen() && ui.BeginWaiting())
            {
                (void)Draw(ui, onGame, settings);
                ui.End();
                owed = std::max(owed, m_AnswerFramesOwed);
            }
            if (m_Requested == PauseAction::Save)
            {
                m_Requested = PauseAction::None;
                SaveNamed(*m_PausedScene);
                owed = m_AnswerFramesOwed;
            }
            m_AnswerFramesOwed = owed;
            // Closing now would lose what the player just asked to keep. Back on the pause menu they
            // have answered.
            if (m_AnswerFramesOwed > 0 && m_Page != Page::Menu && !m_Notice->Saving())
                return CloseAnswer::Stay;
        }
        // The game runs on while its autosave is written, so it has always changed again by the end:
        // one autosave is enough to close, or a fast clock would never let the game go.
        if (onGame && !m_Returning && m_GameScene && (!m_AutosavedToClose || m_Notice->Failed()))
            m_AutosavedToClose = AutosaveBeforeLeaving(*m_GameScene);
        m_ClosesAfterSave = m_Notice->Saving();
        if (m_ClosesAfterSave)
            return CloseAnswer::Wait;
        m_AutosavedToClose = false;
        return m_Notice->ShowUnseenFailure(now) ? CloseAnswer::Stay : CloseAnswer::Close;
    }

    bool MenuFlow::AutosaveBeforeLeaving(Scene& running)
    {
        if (!m_AutosaveOnLeave || IsScripted() || !m_Resort || !m_Notice || m_Notice->Saving())
            return false;
        // A leave whose autosave failed goes the next time, once the player has seen why. A save
        // that worked since, or going back to the game, makes the next leave try again.
        if (m_LeaveAutosaveTried && m_Notice->Failed())
            return false;
        if (!m_Resort->ChangedSinceSave(running))
            return false;
        m_LeaveAutosaveTried = true;
        OLO_CORE_INFO("[Menu] Autosaving before leaving the game");
        ResortSaves::AutoSave(running, *m_Resort, *m_Notice);
        return true;
    }

    bool MenuFlow::KeyPressed(const KeyCode key, Scene& running, const bool onGame, SettingsScreen& settings)
    {
        if (!onGame || !m_Paused)
            return false;
        if (key == Key::Escape)
        {
            if (settings.IsOpen())
                settings.OnEscape();
            else if (m_Page == Page::Replace)
                m_Page = Page::Save;
            else if (m_Page == Page::Save || m_Page == Page::Keys)
                m_Page = Page::Menu;
            else
                Resume(running);
            return true;
        }
        // The menu's own entry; a page of it, and Settings, may hold what is not saved yet.
        if (key == Key::F10 && m_Page == Page::Menu && !settings.IsOpen())
            m_Requested = PauseAction::HideInterface;
        // Quick save still works while paused; every other key belongs to the menu.
        return key != Key::F5 && key != Key::F8;
    }

    MenuFlow::Step MenuFlow::RoundTripFrame(Scene& running, const bool onShell, const bool onGame)
    {
        ++m_Frames;
        Step step;
        if (onShell)
        {
            if (m_Entry < kRoundTripEntries)
            {
                if (m_Frames == kSettleFrames)
                    step.Choose = Choice::NewGame;
                return step;
            }
            if (m_Frames != kSettleFrames)
                return step;

            const bool sameStart = m_StartDigests.size() == kRoundTripEntries && m_ResortsOpened == kRoundTripEntries &&
                                   std::ranges::all_of(m_StartDigests, [&](const std::string& d)
                                                       { return d == m_StartDigests.front(); }) &&
                                   std::ranges::all_of(m_StartEntities, [&](u64 n)
                                                       { return n == m_StartEntities.front(); });
            const bool sameShell = m_ShellEntities.size() == kRoundTripEntries + 1 &&
                                   std::ranges::all_of(m_ShellEntities, [&](u64 n)
                                                       { return n == m_ShellEntities.front(); });
            if (!sameStart || !sameShell)
            {
                step.Request = GameAppShellRequest::Fail(FString(std::string_view(
                    std::format("[Menu] Round trip leaked state, or a new game started without its rating and ski patrol: {} game starts ({} distinct states, {} with both), main menu entity counts {}",
                                m_StartDigests.size(), sameStart ? "no" : "some", m_ResortsOpened, sameShell ? "equal" : "differ"))));
                return step;
            }
            OLO_CORE_INFO("[Menu] Round trip passed: {} new games, each started at {} with {} entities; "
                          "the main menu had {} entities each time; the state held while paused and changed while running",
                          kRoundTripEntries, m_StartDigests.front(), m_StartEntities.front(), m_ShellEntities.front());
            step.Request = GameAppShellRequest::Quit();
            return step;
        }
        if (!onGame)
            return step;

        if (!m_Paused)
        {
            // A player's Esc, through the window's key callback: the HUD sees it in its tick,
            // no panel is open, so nobody consumes it and the pause menu opens.
            // The control: a running game's state must change, or a held state while paused
            // would prove nothing.
            const auto now = WallClock::now();
            if (m_Frames == kSettleFrames)
            {
                m_RunningDigest = StateDigest::Compute(running).ToString();
                m_Sampled = now;
            }
            else if (m_Frames > kSettleFrames && m_EscAt == WallClock::time_point{} && now - m_Sampled >= kRunningSpan)
            {
                if (StateDigest::Compute(running).ToString() == m_RunningDigest)
                {
                    // Several ticks: a slow machine's steps fall behind real time.
                    const auto limit = kRunningSpan + 5 * TickSpan(running);
                    if (now - m_Sampled >= limit)
                        step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format(
                            "[Menu] The running game's state did not change in {} s, so a paused state would prove nothing",
                            std::chrono::duration<f64>(limit).count()))));
                    return step;
                }
                Input::OnKeyAction(Key::Escape, true);
                m_EscAt = now;
            }
            else if (m_EscAt != WallClock::time_point{} && !m_EscReleased)
            {
                Input::OnKeyAction(Key::Escape, false);
                m_EscReleased = true;
            }
            else if (m_EscAt != WallClock::time_point{} && now - m_EscAt > kEscTimeout)
                step.Request = GameAppShellRequest::Fail("[Menu] Esc did not open the pause menu");
            return step;
        }
        if (m_PausedFrames == 1)
        {
            m_PausedDigest = StateDigest::Compute(running).ToString();
            m_Sampled = WallClock::now();
        }
        else if (m_PausedFrames >= kPausedFrames && m_PausedFrames > 1 &&
                 WallClock::now() - m_Sampled >= std::max<std::chrono::milliseconds>(kPausedSpan, TickSpan(running) * 3 / 2))
        {
            const auto now = SimulatedSecond(running).value_or(0);
            const auto digest = StateDigest::Compute(running).ToString();
            if (now != m_PausedAt || digest != m_PausedDigest)
            {
                step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format(
                    "[Menu] The game ran while paused: second {} became {}, state {} became {}", m_PausedAt, now, m_PausedDigest, digest))));
                return step;
            }
            OLO_CORE_INFO("[Menu] Round trip {}: the game kept second {} and state {} for {} paused frames over {} s; returning to the main menu",
                          m_Entry + 1, now, digest, m_PausedFrames, std::chrono::duration<f64>(WallClock::now() - m_Sampled).count());
            ++m_Entry;
            m_Requested = PauseAction::MainMenu;
        }
        return step;
    }

    MenuFlow::Step MenuFlow::SaveLoadFrame(Scene& running, const bool onShell, const bool onGame)
    {
        ++m_Frames;
        Step step;
        if (onShell)
        {
            if (m_Frames == kSettleFrames)
                step.Choose = m_SaveLoad ? Choice::NewGame : Choice::Continue;
            return step;
        }
        if (!onGame)
            return step;
        if (m_SaveLoadCheck)
        {
            if (m_Frames == kSettleFrames)
                step.Request = GameAppShellRequest::Quit();
            return step;
        }

        // Let the game run, then save it paused, so the saved state is the logged one.
        if (m_Frames == kSettleFrames)
            m_Sampled = WallClock::now();
        else if (m_Frames > kSettleFrames && !m_SaveQueued && WallClock::now() - m_Sampled >= kRunningSpan)
        {
            Pause(running);
            m_SaveOutcome = std::make_shared<SaveOutcome>();
            const auto options = m_Resort ? m_Resort->RotatingSave(running) : std::optional<RotatingSaveOptions>(std::in_place);
            if (!options)
            {
                step.Request = GameAppShellRequest::Fail("[Menu] No resort number could be reserved for the quick save");
                return step;
            }
            SaveLoadCompletionCallback done = [outcome = m_SaveOutcome](SaveLoadResult result, const std::string& slot)
            {
                outcome->Result = result;
                outcome->Slot = slot;
                outcome->Done = true;
            };
            if (m_Resort)
                done = m_Resort->WhenEnded(running, std::move(done));
            const auto queued = SaveGameManager::QuickSave(running, {}, std::move(done), *options);
            m_SaveQueued = true;
            if (queued != SaveLoadResult::Pending)
                step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format("[Menu] Quick save was not queued ({})", static_cast<int>(queued)))));
            else
                OLO_CORE_INFO("[Menu] Saving at second {}: state {}", SimulatedSecond(running).value_or(0), StateDigest::Compute(running).ToString());
        }
        else if (m_SaveOutcome && m_SaveOutcome->Done)
        {
            if (m_SaveOutcome->Result != SaveLoadResult::Success)
                step.Request = GameAppShellRequest::Fail(
                    FString(std::string_view(std::format("[Menu] Quick save failed ({})", static_cast<int>(m_SaveOutcome->Result)))));
            else
            {
                OLO_CORE_INFO("[Menu] Saved {} at second {}: state {}", m_SaveOutcome->Slot, SimulatedSecond(running).value_or(0),
                              StateDigest::Compute(running).ToString());
                step.Request = GameAppShellRequest::Quit();
            }
            m_SaveOutcome.reset();
        }
        return step;
    }

    MenuFlow::Step MenuFlow::SettingsFrame(const bool onShell, SettingsScreen& settings)
    {
        Step step;
        if (!onShell)
            return step;
        ++m_SettingsFrames;
        auto& window = Application::Get().GetWindow();
        if (m_SettingsChange)
        {
            if (m_SettingsFrames == kSettleFrames)
            {
                // What a player does: open Settings, change one thing on each tab, Apply.
                settings.Open();
                auto& edit = settings.Edited();
                edit.Display.Mode = WindowMode::Windowed;
                edit.Display.Width = kCheckWidth;
                edit.Display.Height = kCheckHeight;
                edit.Display.VSync = true;
                edit.Graphics.SelectPreset(QualityPreset::Medium);
                edit.Audio.MasterVolume = kCheckVolume;
                edit.Controls.CameraTurnSpeed = kCheckTurnSpeed;
                edit.Controls.InvertCameraTilt = true;
                if (!settings.Apply())
                    step.Request = GameAppShellRequest::Fail("[Menu] The changed settings could not be saved");
            }
            else if (m_SettingsFrames == kSettleFrames * 2)
            {
                settings.Close();
                if (!WindowedAtCheckSize(window))
                    step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format(
                        "[Menu] Settings did not apply: the window is {} {}x{}", ToString(window.GetWindowMode()), window.GetWidth(), window.GetHeight()))));
                else
                {
                    OLO_CORE_INFO("[Menu] Settings changed, applied and saved to {}: {} {}x{}", UserSettings::GetPath().string(),
                                  ToString(window.GetWindowMode()), window.GetWidth(), window.GetHeight());
                    step.Request = GameAppShellRequest::Quit();
                }
            }
            return step;
        }

        if (m_SettingsFrames != kSettleFrames)
            return step;
        const auto& loaded = UserSettings::GetLoadResult();
        const auto& s = UserSettings::Get();
        const bool readBack = loaded.Source == UserSettingsSource::File && loaded.Problems.IsEmpty() && s.Display.Mode == WindowMode::Windowed &&
                              s.Display.Width == kCheckWidth && s.Display.Height == kCheckHeight && s.Display.VSync &&
                              s.Graphics.Preset == QualityPreset::Medium && std::abs(s.Audio.MasterVolume - kCheckVolume) < 1e-4f &&
                              std::abs(s.Controls.CameraTurnSpeed - kCheckTurnSpeed) < 1e-4f && s.Controls.InvertCameraTilt;
        if (!readBack || !WindowedAtCheckSize(window) || !window.IsVSync())
        {
            step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format(
                "[Menu] Settings were not kept: read {} with {} problem(s), window {} {}x{} vsync {}",
                loaded.Source == UserSettingsSource::File ? "the file" : "no file", loaded.Problems.Num(), ToString(window.GetWindowMode()),
                window.GetWidth(), window.GetHeight(), window.IsVSync()))));
            return step;
        }
        OLO_CORE_INFO("[Menu] Settings read back from {}: Windowed {}x{}, vsync on, Medium, master volume {:.2f}, camera turning speed {:.2f}, tilt inverted",
                      UserSettings::GetPath().string(), window.GetWidth(), window.GetHeight(), s.Audio.MasterVolume, s.Controls.CameraTurnSpeed);
        step.Request = GameAppShellRequest::Quit();
        return step;
    }
} // namespace Kestrel
