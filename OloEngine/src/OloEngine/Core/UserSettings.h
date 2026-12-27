#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Window.h"
#include "OloEngine/Renderer/QualityTiering.h"

#include <array>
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
// end to show, and the unreadable file is copied aside (Settings.yaml.unreadable, or
// .unreadable.2 and on when an earlier copy is there) so the next Save cannot destroy the only
// copy. While no copy could be made, Save tries again and refuses to write. A file that cannot
// even be looked up is unreadable, not missing. A readable file with one bad value keeps every
// good value and reports the bad one.
namespace OloEngine
{
    struct UserDisplaySettings
    {
        // Borderless fullscreen is the default: the owner's CP1 decision on #1759.
        WindowMode Mode = WindowMode::BorderlessFullscreen;
        // The windowed size, and the video mode exclusive fullscreen asks for. 0 means the
        // default: windowed, the window keeps its size (1280x720 at startup), so an Apply never
        // undoes a resize by hand; exclusive fullscreen, the monitor's desktop mode.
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
        // The tier the renderer applies, for a project whose own tier is `project`: that tier as
        // authored while this is still the choice FromTier(project) made of it (so saving another
        // setting never changes the graphics), else the preset's own values, or for Custom the
        // project's tier when FromTier shows it as Custom, else the High tier, with these options
        // laid over.
        [[nodiscard]] QualityTieringSettings Resolve(const QualityTieringSettings& project) const;
        // Resolve for a project whose tier is the High preset.
        [[nodiscard]] QualityTieringSettings Resolve() const;
        // A tier as the player's setting: its preset and the options it sets, or Custom for a named
        // tier that is not exactly that preset (any value differs, shown as an option or not), so a
        // pick of the named preset is the canonical preset. How a first launch shows the project's
        // own tier.
        [[nodiscard]] static UserGraphicsSettings FromTier(const QualityTieringSettings& tier);

        [[nodiscard]] bool operator==(const UserGraphicsSettings&) const = default;
    };

    struct UserAudioSettings
    {
        // 0 silent .. 1 full; the engine's master volume.
        f32 MasterVolume = 1.0f;
    };

    // The frame rate a player wants to see while they play. The game draws it.
    enum class FrameRateDisplay : u8
    {
        // The player has not chosen: the game decides (a playtest build may show it).
        GameDefault,
        Off,
        Fps,
        FpsAndTime,
    };
    // The token the settings file holds ("Default", "Off", "Fps", "FpsAndTime").
    [[nodiscard]] std::string_view ToString(FrameRateDisplay display);
    [[nodiscard]] bool TryParseFrameRateDisplay(std::string_view token, FrameRateDisplay& out);

    // What a camera driven by the mouse reads (StrategyCameraDriver).
    struct UserControlSettings
    {
        static constexpr f32 LeastTurnSpeed = 0.25f;
        static constexpr f32 LargestTurnSpeed = 3.0f;
        // A share of the game's own turning speed.
        f32 CameraTurnSpeed = 1.0f;
        // Turn the sideways, or the up and down, direction of a turning drag round.
        bool InvertCameraTurn = false;
        bool InvertCameraTilt = false;
    };

    struct UserInterfaceSettings
    {
        // The game's UI theme by its key; empty means the game's default theme. The engine
        // stores it and does not interpret it.
        std::string Theme;
        FrameRateDisplay FrameRate = FrameRateDisplay::GameDefault;
        // Minutes of play between two autosaves; 0 turns them off. The game offers
        // kAutosaveChoices; the engine stores the number and does not interpret it.
        u32 AutosaveMinutes = 10;
        static constexpr std::array<u32, 4> kAutosaveChoices{ 0, 5, 10, 20 };

        [[nodiscard]] bool operator==(const UserInterfaceSettings&) const = default;
    };

    struct UserSettingsData
    {
        UserDisplaySettings Display;
        UserGraphicsSettings Graphics;
        UserAudioSettings Audio;
        UserControlSettings Controls;
        UserInterfaceSettings Interface;
    };

    // Whether two settings would set the game up the same way. Volumes and speeds compare within
    // 1e-4 (the file keeps four decimals), never with == on a float.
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
        // The window mode Settings had before a session-only choice (a command-line flag)
        // replaced it: what an interface-only save writes when there is no file to keep it from.
        std::optional<WindowMode> SavedWindowMode;
    };

    class UserSettings
    {
      public:
        static constexpr u32 SchemaVersion = 1;
        // How many copies of unreadable files are kept side by side (<path>.unreadable, .2, ...).
        static constexpr u32 MaxPreservedCopies = 10;

        // %LOCALAPPDATA%\<game>\Settings.yaml, or $XDG_CONFIG_HOME/<game>/Settings.yaml, or
        // ~/.config/<game>/Settings.yaml. Empty when the platform names no per-user directory or
        // the game name is not a usable directory name.
        [[nodiscard]] static std::filesystem::path DefaultPath(std::string_view gameName);

        // --- Pure parsing and writing (no live state) ---
        [[nodiscard]] static std::string Serialize(const UserSettingsData& settings);
        // Source is File or DefaultsAfterError; never throws.
        [[nodiscard]] static UserSettingsLoadResult Parse(std::string_view yaml);
        // Parse the file. Missing gives Defaults; unreadable (or not even looked up) gives
        // DefaultsAfterError, logs the reason as an error and copies the file aside without
        // overwriting an earlier copy.
        [[nodiscard]] static UserSettingsLoadResult LoadFromFile(const std::filesystem::path& path);
        // Atomic: a failed write leaves the previous file intact. Logs and returns false on failure.
        [[nodiscard]] static bool SaveToFile(const std::filesystem::path& path, const UserSettingsData& settings);

        // --- The running game's settings (game thread) ---
        static void Install(std::filesystem::path path, UserSettingsLoadResult loaded);
        static void Uninstall();
        [[nodiscard]] static bool IsInstalled();
        // Changes each time the interface settings change (Set, SaveInterface, an install): a
        // reader polls this number each frame and reads the settings only when it moved.
        [[nodiscard]] static u32 InterfaceRevision();
        [[nodiscard]] static const UserSettingsData& Get();
        [[nodiscard]] static const UserSettingsLoadResult& GetLoadResult();
        [[nodiscard]] static const std::filesystem::path& GetPath();
        // Make `settings` the live settings; the runtime applies them at the top of the next frame.
        static void Set(const UserSettingsData& settings);
        // Write the live settings to GetPath(). A session-only window mode (a command-line flag)
        // is written as the mode it overrode until the live settings pick another mode. False
        // (logged) without a path, on a failed write, or while the file there is an unreadable
        // one (at startup or now) that cannot be copied aside.
        [[nodiscard]] static bool Save();
        // Make `ui` the live interface settings and write only them: every other value is kept as
        // the file has it (as written, keys this version does not know included), so a change of
        // the UI theme or the frame-rate display neither saves a session-only choice (a command-line window mode) nor
        // queues a display apply. Without a readable file it writes the live settings, as Save
        // does. Fails as Save does, and writes nothing (the change stays live for the session) when
        // the file's Interface value is not a section, so it is never replaced.
        [[nodiscard]] static bool SaveInterface(const UserInterfaceSettings& ui);
        // The runtime's half of Set(): the settings to apply, once.
        [[nodiscard]] static std::optional<UserSettingsData> ConsumePendingApply();
        // The runtime reports whether the window took the display settings it applied, so a
        // front end can say so: a saved choice the window refused is not a completed switch.
        // Set() clears the report until the runtime makes the next one.
        static void ReportDisplayApplied(bool applied);
        [[nodiscard]] static bool DisplaySwitchFailed();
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
    // half of ApplyUserDisplaySettings. `applied` is what was applied last, if anything: a
    // window the player has resized by hand since then keeps its size while the settings ask for
    // the same one, so applying another setting never snaps it back (#2163).
    [[nodiscard]] bool DisplaySettingsNeedModeSwitch(const UserDisplaySettings& display, const DisplayModeState& window,
                                                     const std::optional<UserDisplaySettings>& applied = std::nullopt);

    // The engine-side effects of each section. The runtime calls them; tests call the pure parts.
    // Display: switches the window's mode (between frames only, see Window::SetDisplayMode) and
    // its vsync.
    // False (logged by the window) when the window could not switch; it keeps its mode then.
    [[nodiscard]] bool ApplyUserDisplaySettings(Window& window, const UserDisplaySettings& display,
                                                const std::optional<UserDisplaySettings>& applied = std::nullopt);
    // Audio: the engine's master volume.
    void ApplyUserAudioSettings(const UserAudioSettings& audio);
} // namespace OloEngine
