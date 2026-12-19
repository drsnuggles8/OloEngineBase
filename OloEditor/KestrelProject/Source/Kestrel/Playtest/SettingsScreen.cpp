#include "OloEnginePCH.h"

#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/MenuStyle.h"

#include "OloEngine/Core/Application.h"
#include "OloEngine/Core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <imgui.h>

namespace Kestrel
{
    using namespace OloEngine;

    namespace
    {
        // Common window sizes offered for windowed mode, besides the monitor's own modes. The
        // sizes below 1280 x 720 keep a choice on a 1280 x 720 or 1280 x 800 desktop, where the
        // larger ones would cover the screen.
        constexpr std::array<VideoMode, 9> kWindowSizes{ { { 960, 540, 0 }, { 1024, 576, 0 }, { 1152, 648, 0 }, { 1280, 720, 0 }, { 1366, 768, 0 }, { 1600, 900, 0 }, { 1920, 1080, 0 }, { 2560, 1440, 0 }, { 3840, 2160, 0 } } };

        // The keys KESTREL reads today. Rebinding them waits for input actions (#2083).
        struct KeyRow
        {
            const char* Keys;
            const char* Action;
        };
        constexpr std::array<KeyRow, 26> kKeys{ {
            { "W A S D / arrow keys", "Move the camera" },
            { "Mouse at the screen edge", "Move the camera" },
            { "Middle mouse drag", "Drag the view" },
            { "Right mouse drag, Q / E", "Turn the view" },
            { "Mouse wheel, Page Up / Page Down", "Zoom" },
            { "Space", "Pause or resume the clock" },
            { "- / =", "Slower / faster" },
            { "1 - 9", "Choose a building in the build menu" },
            { "T", "Draw a piste" },
            { "X", "Select the next piste point" },
            { "Shift+click", "Move the selected piste point; fix a lift's top station, then pin towers" },
            { "Delete", "Remove the selected piste point" },
            { "R", "Cycle the piste rating" },
            { "Enter", "Submit the piste" },
            { "F2", "Name the piste" },
            { "L", "Lift tool: the next lift type, put away after the last" },
            { "Backspace", "Lift tool: undo the last pinned tower, then the top, then the bottom station" },
            { "[ / ]", "Piste width, lift clearance" },
            { "Ctrl+Z / Ctrl+Y", "Undo / redo construction" },
            { "Ctrl+T", "Test run the selected construction" },
            { "Ctrl+G / Ctrl+L", "Open / close the selected construction" },
            { "Ctrl+M / Ctrl+Delete", "Modify / demolish the selected construction" },
            { "N", "Open the newest notification" },
            { "F5", "Quick save" },
            { "F8", "Send feedback" },
            { "Esc", "Cancel the tool or close the panel, then the pause menu" },
        } };

        [[nodiscard]] std::string SizeLabel(const VideoMode& mode, const bool withRate)
        {
            return withRate && mode.RefreshRate > 0 ? std::format("{} x {}  @ {} Hz", mode.Width, mode.Height, mode.RefreshRate)
                                                    : std::format("{} x {}", mode.Width, mode.Height);
        }

        bool Toggle(const char* label, bool& value)
        {
            return ImGui::Checkbox(label, &value);
        }
    } // namespace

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
        m_SelectTab = tab;
        m_Edit = UserSettings::Get();
        const auto& window = Application::Get().GetWindow();
        m_Modes = window.GetVideoModes();
        m_Desktop = window.GetDesktopMode();
        m_Status.clear();
        m_StatusIsError = false;
        m_Open = true;
        OLO_CORE_INFO("[Menu] Settings opened ({} video modes, desktop {}x{})", m_Modes.Num(), m_Desktop.Width, m_Desktop.Height);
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
        OLO_CORE_INFO("[Menu] Settings applied: {} {}x{}, vsync {}, graphics {}, master volume {:.2f}, saved {}", ToString(m_Edit.Display.Mode),
                      m_Edit.Display.Width, m_Edit.Display.Height, m_Edit.Display.VSync, QualityPresetToString(m_Edit.Graphics.Preset),
                      m_Edit.Audio.MasterVolume, saved);
        return saved;
    }

    void SettingsScreen::Draw()
    {
        if (!m_Open)
            return;
        const auto* viewport = ImGui::GetMainViewport();
        Menu::ScopedStyle style(viewport->WorkSize.y);
        const f32 scale = style.Scale();
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, { 0.5f, 0.5f });
        ImGui::SetNextWindowSize({ std::min(860.0f * scale, viewport->WorkSize.x * 0.95f), std::min(680.0f * scale, viewport->WorkSize.y * 0.92f) });
        constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::Begin("##KestrelSettings", nullptr, flags))
        {
            Menu::Heading("Settings");
            DrawLoadReport();
            if (UserSettings::DisplaySwitchFailed())
                Menu::Warning("The window could not switch to the chosen display mode and keeps its current one (see OloEngine.log).");

            constexpr std::array<std::pair<Tab, const char*>, 5> tabs{ { { Tab::Graphics, "Graphics" },
                                                                         { Tab::Display, "Display" },
                                                                         { Tab::Audio, "Audio" },
                                                                         { Tab::Controls, "Controls" },
                                                                         { Tab::Interface, "Interface" } } };
            if (ImGui::BeginTabBar("##SettingsTabs"))
            {
                for (const auto& [tab, label] : tabs)
                {
                    const ImGuiTabItemFlags select = m_SelectTab == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                    if (ImGui::BeginTabItem(label, nullptr, select))
                    {
                        m_Tab = tab;
                        ImGui::EndTabItem();
                    }
                }
                ImGui::EndTabBar();
                m_SelectTab.reset();
            }

            const f32 footer = ImGui::GetFrameHeightWithSpacing() * 2.2f;
            if (ImGui::BeginChild("##SettingsPage", { 0, -footer }))
            {
                switch (m_Tab)
                {
                    case Tab::Graphics:
                        DrawGraphics();
                        break;
                    case Tab::Display:
                        DrawDisplay();
                        break;
                    case Tab::Audio:
                        DrawAudio();
                        break;
                    case Tab::Controls:
                        DrawControls();
                        break;
                    case Tab::Interface:
                        DrawInterface();
                        break;
                }
            }
            ImGui::EndChild();

            ImGui::Separator();
            const bool changed = !Equivalent(m_Edit, UserSettings::Get());
            const ImVec2 button{ 150.0f * scale, 0.0f };
            // Apply stays available to retry a failed save, or a display switch the window
            // refused (the monitor may offer the mode again).
            ImGui::BeginDisabled(!changed && !m_Unsaved && !UserSettings::DisplaySwitchFailed());
            if (ImGui::Button("Apply", button))
                (void)Apply();
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Defaults", button))
            {
                // The defaults wait for Apply like any other change. Graphics returns to the High
                // preset, KESTREL's default tier.
                m_Edit = UserSettingsData{};
                m_Edit.Graphics.SelectPreset(QualityPreset::High);
                m_Status = "Defaults selected. Apply to use them.";
                m_StatusIsError = false;
            }
            ImGui::SameLine();
            if (ImGui::Button(changed ? "Back without applying" : "Back", { 0, 0 }))
                Close();
            if (!m_Status.empty())
            {
                ImGui::SameLine();
                if (m_StatusIsError)
                    Menu::Warning(m_Status.c_str());
                else
                    Menu::Note(m_Status.c_str());
            }
        }
        ImGui::End();
    }

    void SettingsScreen::DrawLoadReport() const
    {
        const auto& loaded = UserSettings::GetLoadResult();
        if (loaded.Source == UserSettingsSource::DefaultsAfterError)
        {
            const std::string kept = loaded.PreservedCopy.empty() ? std::string("could not be copied aside")
                                                                  : "was kept as " + loaded.PreservedCopy.filename().string();
            Menu::Warning(std::format("Your saved settings could not be read ({}), so the defaults are in use. The old file {}.",
                                      loaded.Problems.IsEmpty() ? std::string_view("unknown reason") : loaded.Problems[0].ToView(), kept)
                              .c_str());
        }
        else if (!loaded.Problems.IsEmpty())
        {
            Menu::Warning(std::format("{} saved setting(s) could not be read and use their defaults: {}", loaded.Problems.Num(),
                                      loaded.Problems[0].ToView())
                              .c_str());
        }
    }

    void SettingsScreen::DrawGraphics()
    {
        auto& graphics = m_Edit.Graphics;
        constexpr std::array<QualityPreset, 5> presets{ QualityPreset::Low, QualityPreset::Medium, QualityPreset::High, QualityPreset::Ultra,
                                                        QualityPreset::Custom };
        const std::string current(QualityPresetToString(graphics.Preset));
        ImGui::SetNextItemWidth(260.0f * ImGui::GetFontSize() / 18.0f);
        if (ImGui::BeginCombo("Quality preset", current.c_str()))
        {
            for (const auto preset : presets)
            {
                const std::string label(QualityPresetToString(preset));
                if (ImGui::Selectable(label.c_str(), preset == graphics.Preset))
                    graphics.SelectPreset(preset);
            }
            ImGui::EndCombo();
        }
        Menu::Note("High is the default. Changing an option below makes the preset Custom.");
        ImGui::Spacing();

        bool changed = false;
        changed |= Toggle("Shadows", graphics.Shadows);
        ImGui::BeginDisabled(!graphics.Shadows);
        changed |= Toggle("Soft shadows", graphics.SoftShadows);
        ImGui::EndDisabled();
        changed |= Toggle("Ambient occlusion", graphics.AmbientOcclusion);
        changed |= Toggle("Global illumination", graphics.GlobalIllumination);
        changed |= Toggle("Bloom", graphics.Bloom);
        changed |= Toggle("Anti-aliasing (FXAA)", graphics.Antialiasing);
        if (changed)
            graphics.Preset = QualityPreset::Custom;

        ImGui::Spacing();
        Menu::Note("Graphics settings change how the mountain looks, never what happens on it.");
    }

    void SettingsScreen::DrawDisplay()
    {
        auto& display = m_Edit.Display;
        ImGui::SetNextItemWidth(300.0f * ImGui::GetFontSize() / 18.0f);
        if (ImGui::BeginCombo("Display mode", ModeLabel(display.Mode)))
        {
            for (const auto mode : { WindowMode::BorderlessFullscreen, WindowMode::Windowed, WindowMode::ExclusiveFullscreen })
            {
                if (ImGui::Selectable(ModeLabel(mode), mode == display.Mode) && mode != display.Mode)
                {
                    display.Mode = mode;
                    // A size chosen for one mode means nothing in another.
                    display.Width = 0;
                    display.Height = 0;
                    display.RefreshRate = 0;
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SetNextItemWidth(300.0f * ImGui::GetFontSize() / 18.0f);
        switch (display.Mode)
        {
            case WindowMode::BorderlessFullscreen:
            {
                ImGui::BeginDisabled();
                const std::string label = SizeLabel(m_Desktop, false);
                if (ImGui::BeginCombo("Resolution", label.c_str()))
                    ImGui::EndCombo();
                ImGui::EndDisabled();
                Menu::Note("Borderless fullscreen covers the screen at the desktop's resolution. Other windows and Alt+Tab keep working.");
                break;
            }
            case WindowMode::Windowed:
            {
                // A size of 0 keeps the window's own size (1280 x 720 at a first start), so a
                // window the player resized is not snapped back by an unrelated Apply.
                constexpr const char* kKeepSize = "Keep the window's size";
                const auto sizeLabel = [](const VideoMode& size)
                { return SizeLabel(size, false) + (size.Width == 1280 && size.Height == 720 ? " (default)" : ""); };
                const std::string current = display.Width == 0 ? std::string(kKeepSize) : sizeLabel({ display.Width, display.Height, 0 });
                if (ImGui::BeginCombo("Window size", current.c_str()))
                {
                    if (ImGui::Selectable(kKeepSize, display.Width == 0))
                    {
                        display.Width = 0;
                        display.Height = 0;
                    }
                    for (const auto& size : kWindowSizes)
                    {
                        // A window as large as the desktop would hide its own title bar.
                        if (size.Width >= m_Desktop.Width || size.Height >= m_Desktop.Height)
                            continue;
                        const std::string label = sizeLabel(size);
                        if (ImGui::Selectable(label.c_str(), display.Width == size.Width && display.Height == size.Height))
                        {
                            display.Width = size.Width;
                            display.Height = size.Height;
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
            case WindowMode::ExclusiveFullscreen:
            {
                const std::string current = display.Width == 0 ? "Desktop (" + SizeLabel(m_Desktop, true) + ")"
                                                               : SizeLabel({ display.Width, display.Height, display.RefreshRate }, true);
                if (ImGui::BeginCombo("Resolution", current.c_str()))
                {
                    const std::string desktop = "Desktop (" + SizeLabel(m_Desktop, true) + ")";
                    if (ImGui::Selectable(desktop.c_str(), display.Width == 0))
                    {
                        display.Width = 0;
                        display.Height = 0;
                        display.RefreshRate = 0;
                    }
                    for (const auto& mode : m_Modes)
                    {
                        const std::string label = SizeLabel(mode, true);
                        const bool selected = display.Width == mode.Width && display.Height == mode.Height && display.RefreshRate == mode.RefreshRate;
                        if (ImGui::Selectable(label.c_str(), selected))
                        {
                            display.Width = mode.Width;
                            display.Height = mode.Height;
                            display.RefreshRate = mode.RefreshRate;
                        }
                    }
                    ImGui::EndCombo();
                }
                Menu::Note("Exclusive fullscreen switches the monitor to this mode while KESTREL has focus.");
                break;
            }
        }
        ImGui::Spacing();
        Toggle("Vertical sync", display.VSync);
        Menu::Note("Vertical sync waits for the monitor's refresh, which avoids tearing but caps the frame rate. Off by default.");
    }

    void SettingsScreen::DrawAudio()
    {
        int percent = static_cast<int>(std::lround(m_Edit.Audio.MasterVolume * 100.0f));
        ImGui::SetNextItemWidth(360.0f * ImGui::GetFontSize() / 18.0f);
        if (ImGui::SliderInt("Master volume", &percent, 0, 100, "%d %%"))
            m_Edit.Audio.MasterVolume = static_cast<f32>(std::clamp(percent, 0, 100)) / 100.0f;
        ImGui::Spacing();
        Menu::Note("KESTREL has no music or sound effects yet, so there are no separate volumes for them. "
                   "Their sliders arrive with the first sounds.");
    }

    void SettingsScreen::DrawControls()
    {
        Menu::Note("Rebinding keys is not available yet (#2083). These are KESTREL's keys:");
        ImGui::Spacing();
        if (ImGui::BeginTable("##Keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            for (const auto& row : kKeys)
            {
                ImGui::TableNextRow();
                // Wrapped at the column's edge: a long row is never cut off in a small window.
                ImGui::TableSetColumnIndex(0);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(row.Keys);
                ImGui::PopTextWrapPos();
                ImGui::TableSetColumnIndex(1);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(row.Action);
                ImGui::PopTextWrapPos();
            }
            ImGui::EndTable();
        }
    }

    void SettingsScreen::DrawInterface()
    {
        // Theme slot (#2075): the stored key is shown and kept; the picker arrives with the themes.
        const std::string theme = m_Edit.Interface.Theme.empty() ? std::string("Default") : m_Edit.Interface.Theme;
        ImGui::BeginDisabled();
        ImGui::SetNextItemWidth(300.0f * ImGui::GetFontSize() / 18.0f);
        if (ImGui::BeginCombo("UI theme", theme.c_str()))
            ImGui::EndCombo();
        ImGui::EndDisabled();
        Menu::Note("UI themes arrive with #2075; this is where you will choose one.");
    }
} // namespace Kestrel
