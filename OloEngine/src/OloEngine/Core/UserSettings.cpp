#include "OloEnginePCH.h"
#include "OloEngine/Core/UserSettings.h"

#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <sstream>

namespace OloEngine
{
    namespace
    {
        constexpr auto kRootKey = "UserSettings";
        constexpr u32 kMinSize = 320;
        constexpr u32 kMaxSize = 16384;
        constexpr u32 kMaxRefreshRate = 1000;

        struct LiveState
        {
            bool Installed = false;
            std::filesystem::path Path;
            UserSettingsLoadResult Loaded;
            UserSettingsData Current;
            std::optional<UserSettingsData> PendingApply;
        };

        LiveState& Live()
        {
            static LiveState state;
            return state;
        }

        // Reads one optional value of a section. A missing key keeps the default (an older file
        // without a newer field is normal); a value of the wrong kind keeps it and is reported.
        class SectionReader
        {
          public:
            SectionReader(const YAML::Node& root, const char* section, TArray<FString>& problems)
                : m_Section(section), m_Problems(problems)
            {
                if (const auto node = root[section])
                {
                    if (node.IsMap())
                        m_Node = node;
                    else
                        m_Problems.Add(FString(std::format("{} is not a section; its defaults are used", section)));
                }
            }

            template<typename T, typename Valid>
            void Read(const char* key, T& value, Valid&& valid, const char* expected)
            {
                if (!m_Node)
                    return;
                const auto node = m_Node[key];
                if (!node)
                    return;
                try
                {
                    if (const T parsed = node.as<T>(); valid(parsed))
                    {
                        value = parsed;
                        return;
                    }
                }
                catch (const YAML::Exception&)
                {
                    // Falls through to the report below.
                }
                Report(key, expected);
            }

            void Report(const char* key, const char* expected)
            {
                m_Problems.Add(FString(std::format("{}.{} is not {}; the default is used", m_Section, key, expected)));
            }

            [[nodiscard]] YAML::Node Node(const char* key) const
            {
                return m_Node ? m_Node[key] : YAML::Node{};
            }

          private:
            const char* m_Section;
            TArray<FString>& m_Problems;
            YAML::Node m_Node;
        };

        [[nodiscard]] bool ValidSize(const u32 value)
        {
            return value == 0 || (value >= kMinSize && value <= kMaxSize);
        }

        [[nodiscard]] UserSettingsLoadResult Unreadable(std::string reason)
        {
            UserSettingsLoadResult result;
            result.Source = UserSettingsSource::DefaultsAfterError;
            result.Problems.Add(FString(reason));
            return result;
        }
    } // namespace

    void UserGraphicsSettings::SelectPreset(const QualityPreset preset)
    {
        if (preset != QualityPreset::Custom)
            *this = FromTier(GetPresetSettings(preset));
        Preset = preset;
    }

    UserGraphicsSettings UserGraphicsSettings::FromTier(const QualityTieringSettings& tier)
    {
        UserGraphicsSettings graphics;
        graphics.Preset = tier.Preset;
        graphics.Shadows = tier.ShadowEnabled;
        graphics.SoftShadows = tier.SoftShadows;
        graphics.AmbientOcclusion = tier.AO != AOTechnique::None;
        graphics.Bloom = tier.BloomEnabled;
        graphics.Antialiasing = tier.FXAAEnabled;
        graphics.GlobalIllumination = tier.DDGIEnabled;
        return graphics;
    }

    QualityTieringSettings UserGraphicsSettings::Resolve() const
    {
        if (Preset != QualityPreset::Custom)
            return GetPresetSettings(Preset);
        QualityTieringSettings tier = GetPresetSettings(QualityPreset::High);
        tier.Preset = QualityPreset::Custom;
        tier.ShadowEnabled = Shadows;
        tier.SoftShadows = Shadows && SoftShadows;
        tier.AO = AmbientOcclusion ? tier.AO : AOTechnique::None;
        tier.BloomEnabled = Bloom;
        tier.FXAAEnabled = Antialiasing;
        tier.DDGIEnabled = GlobalIllumination;
        return tier;
    }

    bool Equivalent(const UserSettingsData& a, const UserSettingsData& b)
    {
        return a.Display == b.Display && a.Graphics == b.Graphics && a.Interface == b.Interface &&
               std::abs(a.Audio.MasterVolume - b.Audio.MasterVolume) < 1e-4f;
    }

    std::filesystem::path UserSettings::DefaultPath(const std::string_view gameName)
    {
        // The name becomes one directory: refuse anything that would climb out of it.
        if (gameName.empty() || gameName == "." || gameName == ".." ||
            gameName.find_first_of("/\\:*?\"<>|") != std::string_view::npos)
            return {};
        const std::filesystem::path name(std::string{ gameName });
#if defined(OLO_PLATFORM_WINDOWS)
        if (const auto local = Env::Get("LOCALAPPDATA"); local && !local->empty())
            return std::filesystem::path(*local) / name / "Settings.yaml";
#else
        if (const auto config = Env::Get("XDG_CONFIG_HOME"); config && !config->empty())
            return std::filesystem::path(*config) / name / "Settings.yaml";
        if (const auto home = Env::Get("HOME"); home && !home->empty())
            return std::filesystem::path(*home) / ".config" / name / "Settings.yaml";
#endif
        return {};
    }

    std::string UserSettings::Serialize(const UserSettingsData& settings)
    {
        YAML::Emitter out;
        out << YAML::BeginMap << YAML::Key << kRootKey << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "SchemaVersion" << YAML::Value << SchemaVersion;

        const auto& display = settings.Display;
        out << YAML::Key << "Display" << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "Mode" << YAML::Value << std::string(ToString(display.Mode));
        out << YAML::Key << "Width" << YAML::Value << display.Width;
        out << YAML::Key << "Height" << YAML::Value << display.Height;
        out << YAML::Key << "RefreshRate" << YAML::Value << display.RefreshRate;
        out << YAML::Key << "VSync" << YAML::Value << display.VSync;
        out << YAML::EndMap;

        const auto& graphics = settings.Graphics;
        out << YAML::Key << "Graphics" << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "Preset" << YAML::Value << std::string(QualityPresetToString(graphics.Preset));
        out << YAML::Key << "Shadows" << YAML::Value << graphics.Shadows;
        out << YAML::Key << "SoftShadows" << YAML::Value << graphics.SoftShadows;
        out << YAML::Key << "AmbientOcclusion" << YAML::Value << graphics.AmbientOcclusion;
        out << YAML::Key << "Bloom" << YAML::Value << graphics.Bloom;
        out << YAML::Key << "Antialiasing" << YAML::Value << graphics.Antialiasing;
        out << YAML::Key << "GlobalIllumination" << YAML::Value << graphics.GlobalIllumination;
        out << YAML::EndMap;

        out << YAML::Key << "Audio" << YAML::Value << YAML::BeginMap;
        // Four decimals: what a slider can set, and what Equivalent() compares to.
        out << YAML::Key << "MasterVolume" << YAML::Value << std::round(settings.Audio.MasterVolume * 10000.0f) / 10000.0f;
        out << YAML::EndMap;

        out << YAML::Key << "Interface" << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "Theme" << YAML::Value << settings.Interface.Theme;
        out << YAML::EndMap;

        out << YAML::EndMap << YAML::EndMap;
        return std::string(out.c_str()) + "\n";
    }

    UserSettingsLoadResult UserSettings::Parse(const std::string_view yaml)
    {
        YAML::Node document;
        try
        {
            document = YAML::Load(std::string(yaml));
        }
        catch (const YAML::Exception& error)
        {
            return Unreadable(std::format("The settings file is not valid YAML (line {}: {})", error.mark.line + 1, error.msg));
        }
        const auto root = document.IsMap() ? document[kRootKey] : YAML::Node{};
        if (!root || !root.IsMap())
            return Unreadable(std::format("The settings file has no {} section", kRootKey));

        u32 version = 0;
        try
        {
            version = root["SchemaVersion"].as<u32>(0);
        }
        catch (const YAML::Exception&)
        {
            version = 0;
        }
        if (version == 0)
            return Unreadable("The settings file has no readable SchemaVersion");
        if (version > SchemaVersion)
            return Unreadable(std::format("The settings file was written by a newer version (schema {}, this build reads {})", version,
                                          SchemaVersion));

        UserSettingsLoadResult result;
        result.Source = UserSettingsSource::File;
        auto& problems = result.Problems;
        auto& settings = result.Settings;

        SectionReader display(root, "Display", problems);
        if (const auto mode = display.Node("Mode"))
        {
            WindowMode parsed{};
            if (mode.IsScalar() && TryParseWindowMode(mode.Scalar(), parsed))
                settings.Display.Mode = parsed;
            else
                display.Report("Mode", "Windowed, Borderless or Exclusive");
        }
        display.Read("Width", settings.Display.Width, ValidSize, "0 or a width from 320 to 16384");
        display.Read("Height", settings.Display.Height, ValidSize, "0 or a height from 320 to 16384");
        display.Read("RefreshRate", settings.Display.RefreshRate, [](u32 v)
                     { return v <= kMaxRefreshRate; }, "0 or a rate up to 1000 Hz");
        display.Read("VSync", settings.Display.VSync, [](bool)
                     { return true; }, "true or false");
        if ((settings.Display.Width == 0) != (settings.Display.Height == 0))
        {
            problems.Add(FString("Display.Width and Display.Height must both be set or both be 0; the default size is used"));
            settings.Display.Width = 0;
            settings.Display.Height = 0;
        }

        SectionReader graphics(root, "Graphics", problems);
        if (const auto preset = graphics.Node("Preset"))
        {
            const std::string token = preset.IsScalar() ? preset.Scalar() : std::string{};
            const QualityPreset parsed = QualityPresetFromString(token);
            // QualityPresetFromString answers High for anything it does not know.
            if (QualityPresetToString(parsed) == token)
                settings.Graphics.SelectPreset(parsed);
            else
                graphics.Report("Preset", "Low, Medium, High, Ultra or Custom");
        }
        // Options are read only for Custom: a named preset's options are the preset's.
        if (settings.Graphics.Preset == QualityPreset::Custom)
        {
            constexpr auto any = [](bool)
            { return true; };
            graphics.Read("Shadows", settings.Graphics.Shadows, any, "true or false");
            graphics.Read("SoftShadows", settings.Graphics.SoftShadows, any, "true or false");
            graphics.Read("AmbientOcclusion", settings.Graphics.AmbientOcclusion, any, "true or false");
            graphics.Read("Bloom", settings.Graphics.Bloom, any, "true or false");
            graphics.Read("Antialiasing", settings.Graphics.Antialiasing, any, "true or false");
            graphics.Read("GlobalIllumination", settings.Graphics.GlobalIllumination, any, "true or false");
        }

        SectionReader audio(root, "Audio", problems);
        audio.Read("MasterVolume", settings.Audio.MasterVolume, [](f32 v)
                   { return std::isfinite(v) && v >= 0.0f && v <= 1.0f; }, "a number from 0 to 1");

        SectionReader ui(root, "Interface", problems);
        ui.Read("Theme", settings.Interface.Theme, [](const std::string& v)
                { return v.size() <= 64; }, "a theme name");
        return result;
    }

    UserSettingsLoadResult UserSettings::LoadFromFile(const std::filesystem::path& path)
    {
        std::error_code ec;
        if (path.empty() || !std::filesystem::exists(path, ec))
        {
            OLO_CORE_INFO("[Settings] No settings file at {}; using the defaults", path.empty() ? std::string("(no per-user directory)") : path.string());
            return {};
        }

        UserSettingsLoadResult result;
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            result = Unreadable(std::format("The settings file {} could not be opened", path.string()));
        }
        else
        {
            std::stringstream text;
            text << file.rdbuf();
            result = Parse(text.str());
        }

        if (result.Source == UserSettingsSource::DefaultsAfterError)
        {
            auto preserved = path;
            preserved += ".unreadable";
            std::filesystem::copy_file(path, preserved, std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec)
                result.PreservedCopy = preserved;
            OLO_CORE_ERROR("[Settings] {} could not be read: {}. Using the defaults{}", path.string(), result.Problems[0].ToView(),
                           ec ? std::format(" (the file could not be copied aside: {})", ec.message())
                              : std::format("; the file was copied to {}", preserved.string()));
            return result;
        }
        for (const auto& problem : result.Problems)
            OLO_CORE_WARN("[Settings] {}: {}", path.string(), problem.ToView());
        OLO_CORE_INFO("[Settings] Loaded {}", path.string());
        return result;
    }

    bool UserSettings::SaveToFile(const std::filesystem::path& path, const UserSettingsData& settings)
    {
        if (path.empty())
        {
            OLO_CORE_ERROR("[Settings] Cannot save: this platform names no per-user directory");
            return false;
        }
        AtomicWriteOptions options;
        options.CreateParentDirectories = true;
        std::string error;
        if (!FileSystem::WriteFileAtomically(path, Serialize(settings), options, &error))
        {
            OLO_CORE_ERROR("[Settings] Could not save {}: {}", path.string(), error);
            return false;
        }
        OLO_CORE_INFO("[Settings] Saved {}", path.string());
        return true;
    }

    void UserSettings::Install(std::filesystem::path path, UserSettingsLoadResult loaded)
    {
        auto& live = Live();
        live.Installed = true;
        live.Path = std::move(path);
        live.Current = loaded.Settings;
        live.Loaded = std::move(loaded);
        live.PendingApply.reset();
    }

    void UserSettings::Uninstall()
    {
        Live() = LiveState{};
    }

    bool UserSettings::IsInstalled()
    {
        return Live().Installed;
    }

    const UserSettingsData& UserSettings::Get()
    {
        return Live().Current;
    }

    const UserSettingsLoadResult& UserSettings::GetLoadResult()
    {
        return Live().Loaded;
    }

    const std::filesystem::path& UserSettings::GetPath()
    {
        return Live().Path;
    }

    void UserSettings::Set(const UserSettingsData& settings)
    {
        auto& live = Live();
        if (!live.Installed)
        {
            OLO_CORE_WARN("[Settings] Set ignored: no settings are installed (only OloRuntime installs them)");
            return;
        }
        live.Current = settings;
        live.PendingApply = settings;
    }

    bool UserSettings::Save()
    {
        const auto& live = Live();
        if (!live.Installed)
        {
            OLO_CORE_ERROR("[Settings] Cannot save: no settings are installed");
            return false;
        }
        return SaveToFile(live.Path, live.Current);
    }

    std::optional<UserSettingsData> UserSettings::ConsumePendingApply()
    {
        return std::exchange(Live().PendingApply, std::nullopt);
    }

    bool DisplaySettingsNeedModeSwitch(const UserDisplaySettings& display, const DisplayModeState& window)
    {
        if (window.Mode != display.Mode)
            return true;
        switch (display.Mode)
        {
            case WindowMode::BorderlessFullscreen:
                // Borderless always covers the monitor at its desktop mode.
                return false;
            case WindowMode::Windowed:
                // A windowed size of 0 keeps the current one.
                return display.Width != 0 && (display.Width != window.Width || display.Height != window.Height);
            case WindowMode::ExclusiveFullscreen:
            {
                // A zero size is the desktop's mode, its rate included; a size with a zero rate
                // takes any rate (GLFWDisplay::Apply resolves both the same way). The monitor's
                // own mode is compared, not the window's size: the rate lives only there.
                const bool desktop = display.Width == 0 || display.Height == 0;
                const u32 width = desktop ? window.DesktopMode.Width : display.Width;
                const u32 height = desktop ? window.DesktopMode.Height : display.Height;
                const u32 rate = desktop && display.RefreshRate == 0 ? window.DesktopMode.RefreshRate : display.RefreshRate;
                return window.MonitorMode.Width != width || window.MonitorMode.Height != height ||
                       (rate != 0 && window.MonitorMode.RefreshRate != rate);
            }
        }
        return true;
    }

    void ApplyUserDisplaySettings(Window& window, const UserDisplaySettings& display)
    {
        const DisplayModeState state{ window.GetWindowMode(), window.GetWidth(), window.GetHeight(), window.GetCurrentVideoMode(),
                                      window.GetDesktopMode() };
        if (DisplaySettingsNeedModeSwitch(display, state))
            (void)window.SetDisplayMode({ display.Mode, display.Width, display.Height, display.RefreshRate });
        if (window.IsVSync() != display.VSync)
            window.SetVSync(display.VSync);
    }

    void ApplyUserAudioSettings(const UserAudioSettings& audio)
    {
        AudioEngine::SetMasterVolume(audio.MasterVolume);
    }
} // namespace OloEngine
