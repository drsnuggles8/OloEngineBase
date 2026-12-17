#include "OloEnginePCH.h"

#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/MenuStyle.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Playtest/SettingsScreen.h"

#include "Kestrel/Simulation/KestrelStateDigest.h"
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
#include <cmath>
#include <format>
#include <imgui.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Frames the scripted checks let a scene run before acting, so its scripts have ticked.
        constexpr u32 kSettleFrames = 30;
        // Frames the round trip keeps the pause menu open while checking that the clock holds.
        constexpr u32 kPausedFrames = 30;
        constexpr u32 kRoundTripEntries = 4;
        // What --playtest-settings chooses and --playtest-settings-check expects.
        constexpr u32 kCheckWidth = 1600;
        constexpr u32 kCheckHeight = 900;
        constexpr f32 kCheckVolume = 0.35f;

        [[nodiscard]] const char* EntryName(const u32 entry)
        {
            return entry % 2 == 0 ? "New sandbox" : "First Descent lab";
        }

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
    }

    void MenuFlow::SceneStarted(Scene& started, const bool onShell, const bool onGame)
    {
        // A scene starts unpaused, and keys pressed in the scene before it are not its own.
        m_Paused = false;
        m_Requested = PauseAction::None;
        m_PausedFrames = 0;
        Input::DiscardPendingKeyPresses();
        if (m_HoldPause)
            m_Frames = 0;
        if (!m_RoundTrip)
            return;
        m_Frames = 0;
        if (onGame)
        {
            // Before the first update: the state the scene file and the module give it, so two
            // entries into the same mode compare equal unless something leaked between them.
            const auto digest = StateDigest::Compute(started).ToString();
            m_StartDigests.push_back(digest);
            m_StartEntities.push_back(EntityCount(started));
            OLO_CORE_INFO("[Menu] Round trip {}: {} started with {} entities, state {}", m_Entry + 1, EntryName(m_Entry),
                          m_StartEntities.back(), digest);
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
        else if (m_HoldPause)
        {
            // A player's path to the pause menu: New sandbox from the menu, then Esc.
            ++m_Frames;
            if (onShell && m_Frames == kSettleFrames)
                step.Choose = Choice::NewSandbox;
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
            case PauseAction::Settings:
                settings.Open();
                break;
            case PauseAction::MainMenu:
                settings.Close();
                OLO_CORE_INFO("[Menu] Returning to the main menu");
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
        m_PausedFrames = 0;
        m_PausedAt = SimulatedSecond(running).value_or(0);
        OLO_CORE_INFO("[Menu] Paused at simulated second {}", m_PausedAt);
    }

    void MenuFlow::Resume(Scene& running)
    {
        running.SetPaused(false);
        m_Paused = false;
        // The keys used in the menu were latched for the next simulation tick; drop them, so
        // the Esc that closed the menu does not also reach the HUD.
        Input::EndScriptTick();
        InputActionManager::EndScriptTick();
        GamepadManager::EndScriptTick();
        Input::DiscardPendingKeyPresses();
        OLO_CORE_INFO("[Menu] Resumed");
    }

    bool MenuFlow::Draw(const bool onGame, SettingsScreen& settings)
    {
        if (!onGame || !m_Paused)
            return false;
        if (settings.IsOpen())
        {
            settings.Draw();
            return true;
        }

        const auto* viewport = ImGui::GetMainViewport();
        Menu::ScopedStyle style(viewport->WorkSize.y);
        const f32 scale = style.Scale();
        // Dim the mountain behind the menu so the menu reads as the focus.
        ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->Pos, { viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y },
                                                      IM_COL32(0, 0, 0, 90));
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, { 0.5f, 0.5f });
        ImGui::SetNextWindowSize({ 440.0f * scale, 0.0f });
        constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                               ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("##KestrelPause", nullptr, flags))
        {
            Menu::Heading("Paused");
            Menu::Note("The mountain waits while this menu is open.");
            ImGui::Spacing();
            const ImVec2 button{ -1.0f, 0.0f };
            if (ImGui::Button("Resume", button))
                m_Requested = PauseAction::Resume;
            if (ImGui::Button("Settings", button))
                m_Requested = PauseAction::Settings;
            if (ImGui::Button("Return to main menu", button))
                m_Requested = PauseAction::MainMenu;
            if (ImGui::Button("Quit to desktop", button))
                m_Requested = PauseAction::Quit;
            ImGui::Spacing();
            Menu::Note("Progress since your last quick save (F5) is lost when you leave.");
        }
        ImGui::End();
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
            else
                Resume(running);
            return true;
        }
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
                    step.Choose = m_Entry % 2 == 0 ? Choice::NewSandbox : Choice::FirstDescent;
                return step;
            }
            if (m_Frames != kSettleFrames)
                return step;

            const bool sameStart = m_StartDigests.size() == kRoundTripEntries &&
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
                    std::format("[Menu] Round trip leaked state: {} game starts ({} distinct states), main menu entity counts {}",
                                m_StartDigests.size(), sameStart ? "no" : "some", sameShell ? "equal" : "differ"))));
                return step;
            }
            OLO_CORE_INFO("[Menu] Round trip passed: {} entries (New sandbox, First Descent lab, twice), each started at {} with {} entities; "
                          "the main menu had {} entities each time; the clock held while paused",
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
            if (m_Frames == kSettleFrames)
                Input::OnKeyAction(Key::Escape, true);
            else if (m_Frames == kSettleFrames + 1)
                Input::OnKeyAction(Key::Escape, false);
            else if (m_Frames > kSettleFrames + 240)
                step.Request = GameAppShellRequest::Fail("[Menu] Esc did not open the pause menu");
            return step;
        }
        if (m_PausedFrames == kPausedFrames)
        {
            const auto now = SimulatedSecond(running).value_or(0);
            if (now != m_PausedAt)
            {
                step.Request = GameAppShellRequest::Fail(FString(std::string_view(
                    std::format("[Menu] The clock moved while paused: second {} became {}", m_PausedAt, now))));
                return step;
            }
            OLO_CORE_INFO("[Menu] Round trip {}: {} held second {} for {} paused frames; returning to the main menu", m_Entry + 1,
                          EntryName(m_Entry), now, kPausedFrames);
            ++m_Entry;
            m_Requested = PauseAction::MainMenu;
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
        const bool readBack = loaded.Source == UserSettingsSource::File && loaded.Problems.empty() && s.Display.Mode == WindowMode::Windowed &&
                              s.Display.Width == kCheckWidth && s.Display.Height == kCheckHeight && s.Display.VSync &&
                              s.Graphics.Preset == QualityPreset::Medium && std::abs(s.Audio.MasterVolume - kCheckVolume) < 1e-4f;
        if (!readBack || !WindowedAtCheckSize(window) || !window.IsVSync())
        {
            step.Request = GameAppShellRequest::Fail(FString(std::string_view(std::format(
                "[Menu] Settings were not kept: read {} with {} problem(s), window {} {}x{} vsync {}",
                loaded.Source == UserSettingsSource::File ? "the file" : "no file", loaded.Problems.size(), ToString(window.GetWindowMode()),
                window.GetWidth(), window.GetHeight(), window.IsVSync()))));
            return step;
        }
        OLO_CORE_INFO("[Menu] Settings read back from {}: Windowed {}x{}, vsync on, Medium, master volume {:.2f}", UserSettings::GetPath().string(),
                      window.GetWidth(), window.GetHeight(), s.Audio.MasterVolume);
        step.Request = GameAppShellRequest::Quit();
        return step;
    }
} // namespace Kestrel
