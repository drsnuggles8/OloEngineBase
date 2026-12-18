#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Window.h"
#include "OloEngine/Renderer/QualityTiering.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// Per-user game settings (issue #1759): how a shipped game's window, graphics, audio and
// interface are set up for the person playing it. One YAML file per game and user, outside the
// install directory (%LOCALAPPDATA%\<game>\Settings.yaml on Windows, $XDG_CONFIG_HOME/<game> or
// ~/.config/<game> elsewhere), so it survives reinstalls and never needs write access to the game.
//
// Who does what:
//   - OloRuntime loads the file once the project is known, installs it here, and applies it:
//     at startup, and again at the top of the frame after anything calls Set().
//   - A game's front end (its app shell) edits a copy, calls Set() to apply it and Save() to
//     keep it.
//   - The editor and the server never read it; it is a player's file, not a project's.
//
// A missing file is the first launch and gives the defaults. A file that cannot be read gives
// the defaults LOUDLY: the reason is logged as an error, kept in the load result for the front
// end to show, and the unreadable file is copied aside (Settings.yaml.unreadable) so the next
// Save cannot destroy the only copy. A readable file with one bad value keeps every good value
// and reports the bad one.
namespace OloEngine
{
    struct UserDisplaySettings
    {
        // Borderless fullscreen is the default: the owner's CP1 decision on #1759.
        WindowMode Mode = WindowMode::BorderlessFullscreen;
        // The windowed size, and the video mode exclusive fullscreen asks for. 0 means the
        // default: 1280x720 windowed, the monitor's desktop mode for exclusive fullscreen.
        // Borderless fullscreen always covers the monitor at its desktop mode.
        u32 Width = 0;
        u32 Height = 0;
        // Exclusive fullscreen only; 0 means the desktop's rate for the desktop mode (Width 0)
        // and the monitor's choice for a chosen size.
        u32 RefreshRate = 0;
        // Off, as the runtime always ran: frame-time reports and benchmarks measure the frame,
        // not the monitor's refresh.
        bool VSync = false;

        [[nodiscard]] bool operator==(const UserDisplaySettings&) const = default;
    };

    struct UserGraphicsSettings
    {
        QualityPreset Preset = QualityPreset::High;
        // The options a player can turn individually. They always hold what the frame uses:
        // SelectPreset copies a preset's values in, and changing one makes the preset Custom.
        bool Shadows = true;
        bool SoftShadows = false;
        bool AmbientOcclusion = true;
        bool Bloom = true;
        bool Antialiasing = true;
        bool GlobalIllumination = true;

        // Set the preset and copy its values into the options (Custom keeps the options).
        void SelectPreset(QualityPreset preset);
        // The tier the renderer applies: the preset's own values, or for Custom the High tier
        // with these options laid over it.
        [[nodiscard]] QualityTieringSettings Resolve() const;
        // A tier as the player's setting: its preset and the options it sets. How a first launch
        // shows the project's own tier.
        [[nodiscard]] static UserGraphicsSettings FromTier(const QualityTieringSettings& tier);

        [[nodiscard]] bool operator==(const UserGraphicsSettings&) const = default;
    };

    struct UserAudioSettings
    {
        // 0 silent .. 1 full; the engine's master volume.
        f32 MasterVolume = 1.0f;
    };

    struct UserInterfaceSettings
    {
        // The game's UI theme by its key; empty means the game's default theme. The engine
        // stores it and does not interpret it.
        std::string Theme;

        [[nodiscard]] bool operator==(const UserInterfaceSettings&) const = default;
    };

    struct UserSettingsData
    {
        UserDisplaySettings Display;
        UserGraphicsSettings Graphics;
        UserAudioSettings Audio;
        UserInterfaceSettings Interface;
    };

    // Whether two settings would set the game up the same way. Volumes compare within 1e-4 (the
    // file keeps four decimals), never with == on a float.
    [[nodiscard]] bool Equivalent(const UserSettingsData& a, const UserSettingsData& b);

    enum class UserSettingsSource : u8
    {
        // No file yet: the first launch.
        Defaults,
        // Read from the file (Problems lists any value that was replaced by its default).
        File,
        // The file exists but could not be read: every value is the default.
        DefaultsAfterError,
    };

    struct UserSettingsLoadResult
    {
        UserSettingsData Settings;
        UserSettingsSource Source = UserSettingsSource::Defaults;
        // What was wrong, one line each, in words a player can read.
        TArray<FString> Problems;
        // Where an unreadable file was copied before the defaults replaced it; empty otherwise.
        std::filesystem::path PreservedCopy;
    };

    class UserSettings
    {
      public:
        static constexpr u32 SchemaVersion = 1;

        // %LOCALAPPDATA%\<game>\Settings.yaml, or $XDG_CONFIG_HOME/<game>/Settings.yaml, or
        // ~/.config/<game>/Settings.yaml. Empty when the platform names no per-user directory or
        // the game name is not a usable directory name.
        [[nodiscard]] static std::filesystem::path DefaultPath(std::string_view gameName);

        // --- Pure parsing and writing (no live state) ---
        [[nodiscard]] static std::string Serialize(const UserSettingsData& settings);
        // Source is File or DefaultsAfterError; never throws.
        [[nodiscard]] static UserSettingsLoadResult Parse(std::string_view yaml);
        // Parse the file. Missing gives Defaults; unreadable gives DefaultsAfterError, logs the
        // reason as an error and copies the file to <path>.unreadable.
        [[nodiscard]] static UserSettingsLoadResult LoadFromFile(const std::filesystem::path& path);
        // Atomic: a failed write leaves the previous file intact. Logs and returns false on failure.
        [[nodiscard]] static bool SaveToFile(const std::filesystem::path& path, const UserSettingsData& settings);

        // --- The running game's settings (game thread) ---
        static void Install(std::filesystem::path path, UserSettingsLoadResult loaded);
        static void Uninstall();
        [[nodiscard]] static bool IsInstalled();
        [[nodiscard]] static const UserSettingsData& Get();
        [[nodiscard]] static const UserSettingsLoadResult& GetLoadResult();
        [[nodiscard]] static const std::filesystem::path& GetPath();
        // Make `settings` the live settings; the runtime applies them at the top of the next frame.
        static void Set(const UserSettingsData& settings);
        // Write the live settings to GetPath(). False (logged) without a path or on a failed write.
        [[nodiscard]] static bool Save();
        // The runtime's half of Set(): the settings to apply, once.
        [[nodiscard]] static std::optional<UserSettingsData> ConsumePendingApply();
    };

    // The window as ApplyUserDisplaySettings finds it.
    struct DisplayModeState
    {
        WindowMode Mode = WindowMode::Windowed;
        u32 Width = 0;
        u32 Height = 0;
        // The monitor's mode right now and its desktop mode (Window::GetCurrentVideoMode and
        // GetDesktopMode); they differ only while the window holds an exclusive mode.
        VideoMode MonitorMode;
        VideoMode DesktopMode;
    };

    // Whether `display` asks for another mode, size or refresh rate than the window has. The pure
    // half of ApplyUserDisplaySettings.
    [[nodiscard]] bool DisplaySettingsNeedModeSwitch(const UserDisplaySettings& display, const DisplayModeState& window);

    // The engine-side effects of each section. The runtime calls them; tests call the pure parts.
    // Display: switches the window's mode (between frames only, see Window::SetDisplayMode) and
    // its vsync.
    void ApplyUserDisplaySettings(Window& window, const UserDisplaySettings& display);
    // Audio: the engine's master volume.
    void ApplyUserAudioSettings(const UserAudioSettings& audio);
} // namespace OloEngine
