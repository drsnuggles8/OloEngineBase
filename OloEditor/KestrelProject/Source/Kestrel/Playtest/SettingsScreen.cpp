#include "OloEnginePCH.h"

#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/FrameRateCounter.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <vector>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Common window sizes offered for windowed mode, besides the monitor's own modes. The
        // sizes below 1280 x 720 keep a choice on a 1280 x 720 or 1280 x 800 desktop, where the
        // larger ones would cover the screen.
        constexpr std::array<VideoMode, 9> kWindowSizes{ { { 960, 540, 0 }, { 1024, 576, 0 }, { 1152, 648, 0 }, { 1280, 720, 0 }, { 1366, 768, 0 }, { 1600, 900, 0 }, { 1920, 1080, 0 }, { 2560, 1440, 0 }, { 3840, 2160, 0 } } };

        // Rebinding them waits for input actions (#2083).
        constexpr std::array<SettingsScreen::KeyRow, 32> kKeys{ {
            { "Right mouse drag", "Turn and tilt the view round the place under the pointer" },
            { "Mouse wheel", "Zoom to the place under the pointer" },
            { "Middle mouse drag", "Move the ground with the pointer" },
            { "W A S D / arrow keys, screen edge", "Move over the mountain" },
            { "Q / E, Page Up / Page Down", "Turn and zoom round the middle of the view" },
            { "Space", "Pause or resume the clock" },
            { "- / =", "Slower / faster" },
            { "1 - 9", "Choose a building in the build menu" },
            { "T", "Draw a piste" },
            { "F", "Lead the piste to the bottom station" },
            { "X", "Select the next piste point" },
            { "Shift+click", "Move the selected piste point; fix a lift's top station, then pin towers" },
            { "Delete", "Remove the selected piste point" },
            { "R", "Turn a building (Shift+R the other way); sign the piste with its own difficulty, or with one you choose" },
            { "Enter", "Build the piste" },
            { "F2", "Name the piste" },
            { "L", "Lift tool: the next lift type, put away after the last" },
            { "Backspace", "Take back the last step: a piste point; a lift's pinned tower, its top, its bottom station" },
            { "[ / ]", "Piste width, lift clearance" },
            { "Ctrl+Z / Ctrl+Y", "Undo / redo construction" },
            { "Ctrl+T", "Test run the selected construction" },
            { "Ctrl+G / Ctrl+L", "Open / close the selected construction" },
            { "Ctrl+M / Ctrl+Delete", "Modify / demolish the selected construction" },
            { "Home", "Lift details: hire operators automatically; Page Up / Page Down change their limit" },
            { "N", "Go to the newest notification" },
            { "C", "Follow whoever is chosen or under the pointer with the camera; again: through their eyes, or from behind" },
            { "F3", "Frame rate: off, on, with frame time" },
            { "F5", "Quick save" },
            { "F8", "Send feedback" },
            { "F9", "Picture mode: take pictures and films of the mountain" },
            { "F10", "Hide everything over the mountain, for a recording; F10 or Esc brings it back" },
            { "Esc", "Cancel the tool, close the panel or stop following, then the pause menu" },
        } };

        [[nodiscard]] std::string SizeLabel(const VideoMode& mode, const bool withRate)
        {
            return withRate && mode.RefreshRate > 0 ? std::format("{} x {}  @ {} Hz", mode.Width, mode.Height, mode.RefreshRate)
                                                    : std::format("{} x {}", mode.Width, mode.Height);
        }
    } // namespace

    std::span<const SettingsScreen::KeyRow> SettingsScreen::Keys()
    {
        return kKeys;
    }

    void SettingsScreen::DrawKeys(Menu::Ui& ui)
    {
        // Wrapped at each column's edge: a long row is never cut off in a small window.
        for (const auto& row : kKeys)
            ui.TableRow(row.Keys, row.Action);
    }

    const char* SettingsScreen::ModeLabel(const WindowMode mode)
    {
        switch (mode)
        {
            case WindowMode::BorderlessFullscreen:
                return "Borderless fullscreen";
            case WindowMode::Windowed:
                return "Windowed";
            case WindowMode::ExclusiveFullscreen:
                return "Exclusive fullscreen";
        }
        return "Windowed";
    }

    std::optional<SettingsScreen::Tab> SettingsScreen::TabNamed(const std::string_view name)
    {
        constexpr std::array<std::pair<std::string_view, Tab>, 5> names{ { { "graphics", Tab::Graphics },
                                                                           { "display", Tab::Display },
                                                                           { "audio", Tab::Audio },
                                                                           { "controls", Tab::Controls },
                                                                           { "interface", Tab::Interface } } };
        for (const auto& [key, tab] : names)
        {
            if (key == name)
                return tab;
        }
        return std::nullopt;
    }

    void SettingsScreen::Open(const std::optional<Tab> tab)
    {
        const auto& window = Application::Get().GetWindow();
        Open(tab, window.GetVideoModes(), window.GetDesktopMode());
    }

    void SettingsScreen::Open(const std::optional<Tab> tab, TArray<VideoMode> modes, const VideoMode desktop)
    {
        m_SelectTab = tab;
        m_Edit = UserSettings::Get();
        m_Modes = std::move(modes);
        m_Desktop = desktop;
        m_SizeChoicesMode.reset();
        m_Status.clear();
        m_StatusIsError = false;
        m_Open = true;
        OLO_INFO("[Menu] Settings opened ({} video modes, desktop {}x{})", m_Modes.Num(), m_Desktop.Width, m_Desktop.Height);
    }

    void SettingsScreen::Close()
    {
        m_Open = false;
    }

    void SettingsScreen::OnEscape()
    {
        Close();
    }

    bool SettingsScreen::Apply()
    {
        UserSettings::Set(m_Edit);
        const bool saved = UserSettings::Save();
        // Set() made these the live settings, so the edit no longer differs from them; a failed
        // save keeps Apply available to try the write again.
        m_Unsaved = !saved;
        if (saved)
        {
            m_Status = "Applied and saved.";
            m_StatusIsError = false;
        }
        else
        {
            m_Status = UserSettings::GetPath().empty()
                           ? "Applied for this session. This computer names no folder to keep settings in."
                           : std::format("Applied for this session, but {} could not be written. See OloEngine.log.",
                                         UserSettings::GetPath().string());
            m_StatusIsError = true;
        }
        OLO_INFO("[Menu] Settings applied: {} {}x{}, vsync {}, graphics {}, master volume {:.2f}, theme {}, saved {}", ToString(m_Edit.Display.Mode),
                 m_Edit.Display.Width, m_Edit.Display.Height, m_Edit.Display.VSync, QualityPresetToString(m_Edit.Graphics.Preset),
                 m_Edit.Audio.MasterVolume, Menu::ThemeFor(m_Edit.Interface.Theme).Key, saved);
        OLO_INFO("[Menu] Camera controls: turning speed {:.2f}, sideways {}, up and down {}", m_Edit.Controls.CameraTurnSpeed,
                 m_Edit.Controls.InvertCameraTurn ? "inverted" : "normal", m_Edit.Controls.InvertCameraTilt ? "inverted" : "normal");
        return saved;
    }

    void SettingsScreen::Draw(Menu::Ui& ui, const bool overGame)
    {
        if (!m_Open)
            return;
        ui.BeginWindow("Settings", 1000.0f, /*fillHeight=*/false, /*dim=*/overGame);
        ui.Title("Settings");
        DrawLoadReport(ui);
        if (UserSettings::DisplaySwitchFailed())
            ui.Warning("The window could not switch to the chosen display mode and keeps its current one (see OloEngine.log).");

        constexpr std::array<std::string_view, 5> tabs{ "Graphics", "Display", "Audio", "Controls", "Interface" };
        if (m_SelectTab)
            m_Tab = *m_SelectTab;
        m_SelectTab.reset();
        m_Tab = static_cast<Tab>(ui.Tabs(tabs, static_cast<u32>(m_Tab)));

        // The page scrolls inside a fixed height, so switching tabs never moves the buttons.
        ui.BeginScroll(tabs[static_cast<sizet>(m_Tab)], 520.0f);
        switch (m_Tab)
        {
            case Tab::Graphics:
                DrawGraphics(ui);
                break;
            case Tab::Display:
                DrawDisplay(ui);
                break;
            case Tab::Audio:
                DrawAudio(ui);
                break;
            case Tab::Controls:
                DrawControls(ui);
                break;
            case Tab::Interface:
                DrawInterface(ui);
                break;
        }
        ui.EndScroll();

        ui.Separator();
        const bool changed = !Equivalent(m_Edit, UserSettings::Get());
        ui.BeginRow(3);
        // Apply stays available to retry a failed save, or a display switch the window
        // refused (the monitor may offer the mode again).
        if (ui.Button("Apply", changed || m_Unsaved || UserSettings::DisplaySwitchFailed(), /*primary=*/true))
            (void)Apply();
        if (ui.Button("Defaults"))
        {
            // The defaults wait for Apply like any other change. Graphics returns to the High
            // preset, KESTREL's default tier.
            m_Edit = UserSettingsData{};
            m_Edit.Graphics.SelectPreset(QualityPreset::High);
            m_Status = "Defaults selected. Apply to use them.";
            m_StatusIsError = false;
        }
        if (ui.Button(changed ? "Back without applying" : "Back"))
            Close();
        ui.EndRow();
        if (!m_Status.empty())
        {
            if (m_StatusIsError)
                ui.Warning(m_Status);
            else
                ui.Note(m_Status);
        }
        ui.EndWindow();
    }

    void SettingsScreen::DrawLoadReport(Menu::Ui& ui) const
    {
        const auto& loaded = UserSettings::GetLoadResult();
        if (loaded.Source == UserSettingsSource::DefaultsAfterError)
        {
            const std::string kept = loaded.PreservedCopy.empty() ? std::string("could not be copied aside")
                                                                  : "was kept as " + loaded.PreservedCopy.filename().string();
            ui.Warning(std::format("Your saved settings could not be read ({}), so the defaults are in use. The old file {}.",
                                   loaded.Problems.IsEmpty() ? std::string_view("unknown reason") : loaded.Problems[0].ToView(), kept));
        }
        else if (!loaded.Problems.IsEmpty())
        {
            ui.Warning(std::format("{} saved setting(s) could not be read and use their defaults: {}", loaded.Problems.Num(),
                                   loaded.Problems[0].ToView()));
        }
    }

    void SettingsScreen::DrawGraphics(Menu::Ui& ui)
    {
        auto& graphics = m_Edit.Graphics;
        constexpr std::array<QualityPreset, 5> presets{ QualityPreset::Low, QualityPreset::Medium, QualityPreset::High, QualityPreset::Ultra,
                                                        QualityPreset::Custom };
        const auto at = std::ranges::find(presets, graphics.Preset);
        const sizet index = at == presets.end() ? 4 : static_cast<sizet>(at - presets.begin());
        const std::string current(QualityPresetToString(graphics.Preset));
        if (const i32 step = ui.Stepper("Quality preset", current, index > 0, index + 1 < presets.size()); step != 0)
            graphics.SelectPreset(presets[static_cast<sizet>(static_cast<i32>(index) + step)]);
        ui.Note("High is the default. Changing an option below makes the preset Custom.");
        ui.Spacing();

        bool changed = false;
        changed |= ui.Toggle("Shadows", graphics.Shadows);
        changed |= ui.Toggle("Soft shadows", graphics.SoftShadows, graphics.Shadows);
        changed |= ui.Toggle("Ambient occlusion", graphics.AmbientOcclusion);
        changed |= ui.Toggle("Global illumination", graphics.GlobalIllumination);
        changed |= ui.Toggle("Bloom", graphics.Bloom);
        changed |= ui.Toggle("Anti-aliasing (FXAA)", graphics.Antialiasing);
        if (changed)
            graphics.Preset = QualityPreset::Custom;

        ui.Spacing();
        ui.Note("Graphics settings change how the mountain looks, never what happens on it.");
    }

    void SettingsScreen::DrawDisplay(Menu::Ui& ui)
    {
        auto& display = m_Edit.Display;
        constexpr std::array<WindowMode, 3> modes{ WindowMode::BorderlessFullscreen, WindowMode::Windowed, WindowMode::ExclusiveFullscreen };
        const auto at = std::ranges::find(modes, display.Mode);
        const sizet modeIndex = at == modes.end() ? 0 : static_cast<sizet>(at - modes.begin());
        if (const i32 step = ui.Stepper("Display mode", ModeLabel(display.Mode), modeIndex > 0, modeIndex + 1 < modes.size()); step != 0)
        {
            display.Mode = modes[static_cast<sizet>(static_cast<i32>(modeIndex) + step)];
            // A size chosen for one mode means nothing in another.
            display.Width = 0;
            display.Height = 0;
            display.RefreshRate = 0;
        }

        if (display.Mode == WindowMode::BorderlessFullscreen)
        {
            (void)ui.Stepper("Resolution", SizeLabel(m_Desktop, false), false, false, /*enabled=*/false);
            ui.Note("Borderless fullscreen covers the screen at the desktop's resolution. Other windows and Alt+Tab keep working.");
        }
        const auto& choices = SizeChoices(display.Mode);
        if (!choices.empty())
        {
            const bool exclusive = display.Mode == WindowMode::ExclusiveFullscreen;
            const auto selected = std::ranges::find_if(choices, [&](const SizeChoice& choice)
                                                       { return choice.Mode.Width == display.Width && choice.Mode.Height == display.Height &&
                                                                (!exclusive || choice.Mode.RefreshRate == display.RefreshRate); });
            // A saved size the list does not offer is shown as it is; the arrows move into the list.
            const bool listed = selected != choices.end();
            const sizet index = listed ? static_cast<sizet>(selected - choices.begin()) : 0;
            const std::string current = listed ? selected->Label : SizeLabel({ display.Width, display.Height, display.RefreshRate }, exclusive);
            const i32 step = ui.Stepper(exclusive ? "Resolution" : "Window size", current, listed && index > 0, !listed || index + 1 < choices.size());
            if (step != 0)
            {
                const auto& next = choices[listed ? static_cast<sizet>(static_cast<i32>(index) + step) : 0];
                display.Width = next.Mode.Width;
                display.Height = next.Mode.Height;
                display.RefreshRate = exclusive ? next.Mode.RefreshRate : 0;
            }
            if (exclusive)
                ui.Note("Exclusive fullscreen switches the monitor to this mode while KESTREL has focus.");
        }
        ui.Spacing();
        ui.Toggle("Vertical sync", display.VSync);
        ui.Note("Vertical sync waits for the monitor's refresh, which avoids tearing but caps the frame rate. Off by default.");
    }

    const std::vector<SettingsScreen::SizeChoice>& SettingsScreen::SizeChoices(const WindowMode mode)
    {
        if (m_SizeChoicesMode == mode)
            return m_SizeChoices;
        m_SizeChoicesMode = mode;
        m_SizeChoices.clear();
        switch (mode)
        {
            case WindowMode::BorderlessFullscreen:
                break;
            case WindowMode::Windowed:
                // A size of 0 keeps the window's own size (1280 x 720 at a first start), so a
                // window the player resized is not snapped back by an unrelated Apply.
                m_SizeChoices.push_back({ "Keep the window's size", { 0, 0, 0 } });
                for (const auto& size : kWindowSizes)
                {
                    // A window as large as the desktop would hide its own title bar.
                    if (size.Width >= m_Desktop.Width || size.Height >= m_Desktop.Height)
                        continue;
                    m_SizeChoices.push_back({ SizeLabel(size, false) + (size.Width == 1280 && size.Height == 720 ? " (default)" : ""), size });
                }
                break;
            case WindowMode::ExclusiveFullscreen:
                m_SizeChoices.push_back({ "Desktop (" + SizeLabel(m_Desktop, true) + ")", { 0, 0, 0 } });
                for (const auto& videoMode : m_Modes)
                    m_SizeChoices.push_back({ SizeLabel(videoMode, true), videoMode });
                break;
        }
        return m_SizeChoices;
    }

    void SettingsScreen::DrawAudio(Menu::Ui& ui)
    {
        i32 percent = static_cast<i32>(std::lround(m_Edit.Audio.MasterVolume * 100.0f));
        if (ui.Slider("Master volume", percent, 0, 100, " %"))
            m_Edit.Audio.MasterVolume = static_cast<f32>(std::clamp(percent, 0, 100)) / 100.0f;
        ui.Spacing();
        ui.Note("KESTREL has no music or sound effects yet, so there are no separate volumes for them. "
                "Their sliders arrive with the first sounds.");
    }

    void SettingsScreen::DrawControls(Menu::Ui& ui)
    {
        auto& controls = m_Edit.Controls;
        constexpr auto percentOf = [](const f32 speed)
        { return static_cast<i32>(std::lround(speed * 100.0f)); };
        constexpr i32 least = static_cast<i32>(UserControlSettings::LeastTurnSpeed * 100.0f);
        constexpr i32 largest = static_cast<i32>(UserControlSettings::LargestTurnSpeed * 100.0f);
        if (i32 percent = percentOf(controls.CameraTurnSpeed); ui.Slider("Camera turning speed", percent, least, largest, " %"))
            controls.CameraTurnSpeed = static_cast<f32>(std::clamp(percent, least, largest)) / 100.0f;
        ui.Toggle("Turn the other way when dragging sideways", controls.InvertCameraTurn);
        ui.Toggle("Tilt the other way when dragging up and down", controls.InvertCameraTilt);
        ui.Spacing();
        ui.Note("The keys cannot be changed yet. These are KESTREL's keys (Page Up / Page Down scroll the list):");
        ui.Spacing();
        DrawKeys(ui);
    }

    void SettingsScreen::DrawInterface(Menu::Ui& ui)
    {
        const auto themes = Menu::Themes();
        const auto& current = Menu::ThemeFor(m_Edit.Interface.Theme);
        const sizet index = static_cast<sizet>(&current - themes.data());
        if (const i32 step = ui.Stepper("UI theme", current.DisplayName, index > 0, index + 1 < themes.size()); step != 0)
            m_Edit.Interface.Theme = std::string(themes[static_cast<sizet>(static_cast<i32>(index) + step)].Key);
        ui.Note(current.Summary);
        if (!m_Edit.Interface.Theme.empty() && !Menu::IsThemeKey(m_Edit.Interface.Theme))
            ui.Warning(std::format("The saved theme \"{}\" is not one of KESTREL's themes, so {} is shown.", m_Edit.Interface.Theme,
                                   current.DisplayName));
        ui.Spacing();
        ui.Note("The theme styles these menus and the game's panels.");
        ui.Spacing();
        constexpr std::array<FrameRateDisplay, 3> displays{ FrameRateDisplay::Off, FrameRateDisplay::Fps, FrameRateDisplay::FpsAndTime };
        const FrameRateDisplay shown = FrameRateCounter::Shown(m_Edit.Interface.FrameRate);
        const auto at = static_cast<sizet>(std::ranges::find(displays, shown) - displays.begin());
        if (const i32 step = ui.Stepper("Frame rate", FrameRateCounter::Label(shown), at > 0, at + 1 < displays.size()); step != 0)
            m_Edit.Interface.FrameRate = displays[static_cast<sizet>(static_cast<i32>(at) + step)];
        ui.Note("Shown in the lower left corner. F3 switches it while you play.");

        // #2164: the minutes of play between two autosaves, and Off.
        constexpr auto& choices = UserInterfaceSettings::kAutosaveChoices;
        const auto chosen = std::ranges::find(choices, m_Edit.Interface.AutosaveMinutes);
        const auto autosaveAt = static_cast<sizet>(chosen == choices.end() ? std::ranges::find(choices, UserInterfaceSettings{}.AutosaveMinutes) - choices.begin()
                                                                           : chosen - choices.begin());
        const std::string label = choices[autosaveAt] == 0 ? std::string("Off") : std::format("Every {} minutes", choices[autosaveAt]);
        if (const i32 step = ui.Stepper("Autosave", label, autosaveAt > 0, autosaveAt + 1 < choices.size()); step != 0)
            m_Edit.Interface.AutosaveMinutes = choices[static_cast<sizet>(static_cast<i32>(autosaveAt) + step)];
        ui.Note("Three autosaves per resort, the oldest replaced. Also when you leave the game.");
    }
} // namespace Kestrel
