#include "OloEnginePCH.h"
#include "OloEngine/Core/UserSettings.h"

#include "OloEngine/Audio/AudioEngine.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/FileSystem.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/ProjectSerializer.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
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
            // False while the file on disk is an unreadable one that was not copied aside: Save
            // must not replace the only copy of it.
            bool OriginalKept = true;
            bool DisplaySwitchFailed = false;
            // Counts the changes of the interface settings since the process started.
            u32 InterfaceRevision = 0;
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

        constexpr std::array<std::pair<std::string_view, FrameRateDisplay>, 4> kFrameRateTokens{ { { "Default", FrameRateDisplay::GameDefault },
                                                                                                   { "Off", FrameRateDisplay::Off },
                                                                                                   { "Fps", FrameRateDisplay::Fps },
                                                                                                   { "FpsAndTime", FrameRateDisplay::FpsAndTime } } };

        [[nodiscard]] bool ValidSize(const u32 value)
        {
            return value == 0 || (value >= kMinSize && value <= kMaxSize);
        }

        // Atomic: a failed write leaves the previous file intact.
        [[nodiscard]] bool WriteSettingsText(const std::filesystem::path& path, const std::string& text)
        {
            AtomicWriteOptions options;
            options.CreateParentDirectories = true;
            std::string error;
            if (!FileSystem::WriteFileAtomically(path, text, options, &error))
            {
                OLO_CORE_ERROR("[Settings] Could not save {}: {}", path.string(), error);
                return false;
            }
            OLO_CORE_INFO("[Settings] Saved {}", path.string());
            return true;
        }

        [[nodiscard]] UserSettingsLoadResult Unreadable(std::string reason)
        {
            UserSettingsLoadResult result;
            result.Source = UserSettingsSource::DefaultsAfterError;
            result.Problems.Add(FString(reason));
            return result;
        }

        // Copy an unreadable settings file aside, to the first of <path>.unreadable,
        // <path>.unreadable.2, ... that does not exist yet, so a later recovery never overwrites an
        // earlier one. Empty, with `error` set, when no copy was made.
        [[nodiscard]] std::filesystem::path PreserveUnreadable(const std::filesystem::path& path, std::error_code& error)
        {
            error.clear();
            for (u32 n = 1; n <= UserSettings::MaxPreservedCopies; ++n)
            {
                auto candidate = path;
                candidate += n == 1 ? std::string(".unreadable") : std::format(".unreadable.{}", n);
                std::error_code lookup;
                if (std::filesystem::exists(candidate, lookup) || lookup)
                    continue;
                if (std::filesystem::copy_file(path, candidate, std::filesystem::copy_options::none, error))
                    return candidate;
                return {};
            }
            error = std::make_error_code(std::errc::file_exists);
            return {};
        }
    } // namespace

    namespace
    {
        // A tier's preset and the six options, as they are.
        [[nodiscard]] UserGraphicsSettings OptionsOf(const QualityTieringSettings& tier)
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

        // Whether `tier` is its named preset exactly, every value (a shadow resolution the
        // player's options do not show included). Compared in the project file's own form of a
        // tier, so every field counts and no float is compared with ==.
        [[nodiscard]] bool IsPresetExactly(const QualityTieringSettings& tier)
        {
            const auto text = [](const QualityTieringSettings& t)
            {
                YAML::Emitter out;
                SerializeQualityTiering(out, t);
                return std::string(out.c_str());
            };
            return text(tier) == text(GetPresetSettings(tier.Preset));
        }
    } // namespace

    std::string_view ToString(const FrameRateDisplay display)
    {
        const auto at = std::ranges::find(kFrameRateTokens, display, &std::pair<std::string_view, FrameRateDisplay>::second);
        return at != kFrameRateTokens.end() ? at->first : kFrameRateTokens[0].first;
    }

    bool TryParseFrameRateDisplay(const std::string_view token, FrameRateDisplay& out)
    {
        const auto at = std::ranges::find(kFrameRateTokens, token, &std::pair<std::string_view, FrameRateDisplay>::first);
        if (at == kFrameRateTokens.end())
            return false;
        out = at->second;
        return true;
    }

    void UserGraphicsSettings::SelectPreset(const QualityPreset preset)
    {
        if (preset != QualityPreset::Custom)
            *this = OptionsOf(GetPresetSettings(preset));
        Preset = preset;
    }

    UserGraphicsSettings UserGraphicsSettings::FromTier(const QualityTieringSettings& tier)
    {
        UserGraphicsSettings graphics = OptionsOf(tier);
        // A named tier that is not exactly that preset (a project's "High without shadows", or
        // High with a lower shadow resolution) is shown and saved as Custom. Under its name it would
        // read back as the preset's own options, and a player's explicit pick of the preset could
        // not be told from the untouched setting, which keeps the project's tier.
        if (graphics.Preset != QualityPreset::Custom && !IsPresetExactly(tier))
            graphics.Preset = QualityPreset::Custom;
        return graphics;
    }

    QualityTieringSettings UserGraphicsSettings::Resolve() const
    {
        return Resolve(GetPresetSettings(QualityPreset::High));
    }

    QualityTieringSettings UserGraphicsSettings::Resolve(const QualityTieringSettings& project) const
    {
        // The project's own tier as the player was shown it: kept as authored (a Custom tier's
        // shadow resolution, say), so a save of another setting never changes the graphics.
        if (*this == FromTier(project))
            return project;
        if (Preset != QualityPreset::Custom)
            return GetPresetSettings(Preset);
        const QualityTieringSettings high = GetPresetSettings(QualityPreset::High);
        // A project tier the player is shown as Custom (authored Custom, or a named preset with
        // other options) is the base, so its other values (its shadow resolution) stay.
        QualityTieringSettings tier = FromTier(project).Preset == QualityPreset::Custom ? project : high;
        tier.Preset = QualityPreset::Custom;
        tier.ShadowEnabled = Shadows;
        tier.SoftShadows = Shadows && SoftShadows;
        if (!AmbientOcclusion)
            tier.AO = AOTechnique::None;
        else if (tier.AO == AOTechnique::None)
            tier.AO = high.AO;
        tier.BloomEnabled = Bloom;
        tier.FXAAEnabled = Antialiasing;
        tier.DDGIEnabled = GlobalIllumination;
        return tier;
    }

    bool Equivalent(const UserSettingsData& a, const UserSettingsData& b)
    {
        return a.Display == b.Display && a.Graphics == b.Graphics && a.Interface == b.Interface &&
               std::abs(a.Audio.MasterVolume - b.Audio.MasterVolume) < 1e-4f &&
               std::abs(a.Controls.CameraTurnSpeed - b.Controls.CameraTurnSpeed) < 1e-4f &&
               a.Controls.InvertCameraTurn == b.Controls.InvertCameraTurn && a.Controls.InvertCameraTilt == b.Controls.InvertCameraTilt;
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

        const auto& controls = settings.Controls;
        out << YAML::Key << "Controls" << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "CameraTurnSpeed" << YAML::Value << std::round(controls.CameraTurnSpeed * 10000.0f) / 10000.0f;
        out << YAML::Key << "InvertCameraTurn" << YAML::Value << controls.InvertCameraTurn;
        out << YAML::Key << "InvertCameraTilt" << YAML::Value << controls.InvertCameraTilt;
        out << YAML::EndMap;

        out << YAML::Key << "Interface" << YAML::Value << YAML::BeginMap;
        out << YAML::Key << "Theme" << YAML::Value << settings.Interface.Theme;
        out << YAML::Key << "FrameRate" << YAML::Value << std::string(ToString(settings.Interface.FrameRate));
        out << YAML::Key << "AutosaveMinutes" << YAML::Value << settings.Interface.AutosaveMinutes;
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

        SectionReader controls(root, "Controls", problems);
        controls.Read("CameraTurnSpeed", settings.Controls.CameraTurnSpeed, [](f32 v)
                      { return std::isfinite(v) && v >= UserControlSettings::LeastTurnSpeed && v <= UserControlSettings::LargestTurnSpeed; }, "a number from 0.25 to 3");
        controls.Read("InvertCameraTurn", settings.Controls.InvertCameraTurn, [](bool)
                      { return true; }, "true or false");
        controls.Read("InvertCameraTilt", settings.Controls.InvertCameraTilt, [](bool)
                      { return true; }, "true or false");

        SectionReader ui(root, "Interface", problems);
        ui.Read("Theme", settings.Interface.Theme, [](const std::string& v)
                { return v.size() <= 64; }, "a theme name");
        if (const auto frameRate = ui.Node("FrameRate"))
        {
            if (!frameRate.IsScalar() || !TryParseFrameRateDisplay(frameRate.Scalar(), settings.Interface.FrameRate))
                ui.Report("FrameRate", "Default, Off, Fps or FpsAndTime");
        }
        ui.Read("AutosaveMinutes", settings.Interface.AutosaveMinutes, [](u32 v)
                { return std::ranges::contains(UserInterfaceSettings::kAutosaveChoices, v); }, "0, 5, 10 or 20");
        return result;
    }

    UserSettingsLoadResult UserSettings::LoadFromFile(const std::filesystem::path& path)
    {
        std::error_code ec;
        const bool exists = !path.empty() && std::filesystem::exists(path, ec);
        if (ec)
        {
            // Not "missing": the file may be there, so it is reported and never saved over.
            auto result = Unreadable(std::format("The settings file {} could not be looked up ({})", path.string(), ec.message()));
            OLO_CORE_ERROR("[Settings] {}. Using the defaults", result.Problems[0].ToView());
            return result;
        }
        if (!exists)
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
            result.PreservedCopy = PreserveUnreadable(path, ec);
            OLO_CORE_ERROR("[Settings] {} could not be read: {}. Using the defaults{}", path.string(), result.Problems[0].ToView(),
                           ec ? std::format(" (the file could not be copied aside: {}; it will not be saved over)", ec.message())
                              : std::format("; the file was copied to {}", result.PreservedCopy.string()));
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
        return WriteSettingsText(path, Serialize(settings));
    }

    void UserSettings::Install(std::filesystem::path path, UserSettingsLoadResult loaded)
    {
        auto& live = Live();
        live.Installed = true;
        live.Path = std::move(path);
        live.Current = loaded.Settings;
        live.Loaded = std::move(loaded);
        ++live.InterfaceRevision;
        live.PendingApply.reset();
        live.OriginalKept = live.Loaded.Source != UserSettingsSource::DefaultsAfterError || !live.Loaded.PreservedCopy.empty();
    }

    void UserSettings::Uninstall()
    {
        const u32 revision = Live().InterfaceRevision;
        Live() = LiveState{};
        // Monotonic across installs, so a reader never mistakes a new install for no change.
        Live().InterfaceRevision = revision + 1;
    }

    bool UserSettings::IsInstalled()
    {
        return Live().Installed;
    }

    u32 UserSettings::InterfaceRevision()
    {
        return Live().InterfaceRevision;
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
        if (!(live.Current.Interface == settings.Interface))
            ++live.InterfaceRevision;
        // The player chose a window mode other than the session's (--windowed and the like): it is
        // theirs from now on, whether or not a save gets to write it.
        if (live.Loaded.SavedWindowMode && settings.Display.Mode != live.Loaded.Settings.Display.Mode)
            live.Loaded.SavedWindowMode.reset();
        live.Current = settings;
        live.PendingApply = settings;
        live.DisplaySwitchFailed = false;
    }

    void UserSettings::ReportDisplayApplied(const bool applied)
    {
        Live().DisplaySwitchFailed = !applied;
    }

    bool UserSettings::DisplaySwitchFailed()
    {
        return Live().DisplaySwitchFailed;
    }

    namespace
    {
        // The whole file in `out`, read from the opened file to its end (a file replaced between
        // a size lookup and the read is never cut short); false when it cannot be opened, a read
        // fails, or it is larger than any settings file (1 MiB).
        [[nodiscard]] bool ReadWholeFile(const std::filesystem::path& path, std::string& out)
        {
            constexpr sizet kLimit = 1u << 20;
            std::ifstream file(path, std::ios::binary);
            if (!file)
                return false;
            out.clear();
            std::array<char, 16384> chunk{};
            while (file)
            {
                file.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                const auto got = static_cast<sizet>(file.gcount());
                if (out.size() + got > kLimit)
                    return false;
                out.append(chunk.data(), got);
            }
            return file.eof() && !file.bad();
        }

        // Whether two files hold the same bytes (false when either cannot be read whole).
        [[nodiscard]] bool SameFileContents(const std::filesystem::path& a, const std::filesystem::path& b)
        {
            if (a.empty() || b.empty())
                return false;
            std::string left;
            std::string right;
            return ReadWholeFile(a, left) && ReadWholeFile(b, right) && left == right;
        }

        // Save's guard: an unreadable file that was not copied aside at startup is copied now, and
        // never replaced while that fails. False when it must not be written over.
        [[nodiscard]] bool KeepUnreadableOriginal(LiveState& live)
        {
            if (live.OriginalKept || live.Path.empty())
                return true;
            // The unreadable file was not copied aside at startup: try again, and refuse to
            // replace the only copy of the player's settings while that fails.
            std::error_code ec;
            const bool exists = std::filesystem::exists(live.Path, ec);
            if (!ec && exists)
            {
                live.Loaded.PreservedCopy = PreserveUnreadable(live.Path, ec);
                if (!ec)
                    OLO_CORE_INFO("[Settings] The unreadable {} was copied to {}", live.Path.string(), live.Loaded.PreservedCopy.string());
            }
            if (ec)
            {
                OLO_CORE_ERROR("[Settings] Not saving over {}: it could not be read at startup and cannot be copied aside ({})",
                               live.Path.string(), ec.message());
                return false;
            }
            live.OriginalKept = true;
            return true;
        }

        // The settings file as a save finds it now: its text and what it holds when it reads.
        struct CurrentFile
        {
            std::string Text;
            UserSettingsLoadResult Parsed;
        };

        // Every save's guard on the file as it is now, not as startup found it: an unreadable file
        // is copied aside before it is written over (one startup already copied needs no second
        // copy), and never written over while that fails. False when nothing may be written;
        // `readable` holds the file when it reads.
        [[nodiscard]] bool GuardCurrentFile(LiveState& live, std::optional<CurrentFile>& readable)
        {
            readable.reset();
            if (!KeepUnreadableOriginal(live))
                return false;
            if (live.Path.empty())
                return true;
            std::error_code ec;
            const bool exists = std::filesystem::exists(live.Path, ec);
            if (ec)
            {
                // It may hold settings that cannot be read now: no later save writes over it
                // either until a copy of it is made.
                live.OriginalKept = false;
                OLO_CORE_ERROR("[Settings] Not saving: cannot tell whether {} exists ({})", live.Path.string(), ec.message());
                return false;
            }
            if (!exists)
                return true;
            // A partial read counts as unreadable: Parse never sees a truncated file.
            CurrentFile file;
            file.Parsed.Source = UserSettingsSource::DefaultsAfterError;
            if (ReadWholeFile(live.Path, file.Text))
                file.Parsed = UserSettings::Parse(file.Text);
            if (file.Parsed.Source == UserSettingsSource::File)
            {
                readable = std::move(file);
                return true;
            }
            if (SameFileContents(live.Path, live.Loaded.PreservedCopy))
                return true;
            // The file changed under the game into one it cannot read (another version's, a hand
            // edit): keep a copy before writing over it, as at startup, or write nothing, now or
            // in a later save, until a copy is made.
            live.OriginalKept = false;
            const auto copy = PreserveUnreadable(live.Path, ec);
            if (ec)
            {
                OLO_CORE_ERROR("[Settings] Not saving over {}: it cannot be read now and cannot be copied aside ({})", live.Path.string(),
                               ec.message());
                return false;
            }
            live.OriginalKept = true;
            live.Loaded.PreservedCopy = copy;
            OLO_CORE_WARN("[Settings] {} could not be read back; it was copied to {} and the live settings are saved", live.Path.string(),
                          copy.string());
            return true;
        }

        // The live settings as a save writes them: a session-only window mode (a command-line
        // flag) is replaced by the mode it overrode until the player picks another mode in
        // Settings, which is theirs from then on.
        [[nodiscard]] UserSettingsData WithoutSessionWindowMode(LiveState& live)
        {
            UserSettingsData written = live.Current;
            // Set() retires the marker when the player picks another mode.
            if (const auto saved = live.Loaded.SavedWindowMode; saved && written.Display.Mode == live.Loaded.Settings.Display.Mode)
                written.Display.Mode = *saved;
            return written;
        }

        struct InterfaceEdit
        {
            // The file with only the interface settings changed; empty when the document cannot be edited.
            std::string Text;
            // The file has an Interface value that is not a section (another version's, a hand
            // edit): an interface save would replace it, so nothing may be written.
            bool Refused = false;
        };

        // `text` (a readable settings file) with only the interface settings set to `ui`: every other
        // value keeps its written form, and keys this version does not know are kept. A missing
        // Interface section is added; a choice the player never made is not.
        [[nodiscard]] InterfaceEdit WithInterface(const std::string& text, const UserInterfaceSettings& ui)
        {
            try
            {
                YAML::Node document = YAML::Load(text);
                YAML::Node root = document[kRootKey];
                if (!root.IsMap())
                    return {};
                YAML::Node section = root["Interface"];
                if (section.IsDefined() && !section.IsNull() && !section.IsMap())
                    return { {}, true };
                if (!section.IsMap())
                    root["Interface"] = YAML::Node(YAML::NodeType::Map);
                root["Interface"]["Theme"] = ui.Theme;
                if (ui.FrameRate != FrameRateDisplay::GameDefault || root["Interface"]["FrameRate"].IsDefined())
                    root["Interface"]["FrameRate"] = std::string(ToString(ui.FrameRate));
                root["Interface"]["AutosaveMinutes"] = ui.AutosaveMinutes;
                YAML::Emitter out;
                out << document;
                if (!out.good())
                    return {};
                return { std::string(out.c_str()) + "\n", false };
            }
            catch (const YAML::Exception&)
            {
                return {};
            }
        }
    } // namespace

    bool UserSettings::Save()
    {
        auto& live = Live();
        if (!live.Installed)
        {
            OLO_CORE_ERROR("[Settings] Cannot save: no settings are installed");
            return false;
        }
        std::optional<CurrentFile> readable;
        if (!GuardCurrentFile(live, readable))
            return false;
        return SaveToFile(live.Path, WithoutSessionWindowMode(live));
    }

    bool UserSettings::SaveInterface(const UserInterfaceSettings& ui)
    {
        auto& live = Live();
        if (!live.Installed)
        {
            OLO_CORE_ERROR("[Settings] Cannot save: no settings are installed");
            return false;
        }
        // Interface settings need no apply: the game reads them where it draws.
        if (!(live.Current.Interface == ui))
            ++live.InterfaceRevision;
        live.Current.Interface = ui;
        if (live.PendingApply)
            live.PendingApply->Interface = ui;
        std::optional<CurrentFile> readable;
        if (!GuardCurrentFile(live, readable))
            return false;
        if (readable)
        {
            // Only the interface settings change in a readable file: its other values stay as written.
            const auto edit = WithInterface(readable->Text, ui);
            if (edit.Refused)
            {
                OLO_CORE_ERROR("[Settings] Not saving the interface settings: Interface in {} is not a section this version can write to; "
                               "the file is left as it is (the change applies for this session)",
                               live.Path.string());
                return false;
            }
            if (!edit.Text.empty())
                return WriteSettingsText(live.Path, edit.Text);
            UserSettingsData written = readable->Parsed.Settings;
            written.Interface = ui;
            return SaveToFile(live.Path, written);
        }
        // With no readable file, the live settings without a session-only window mode.
        return SaveToFile(live.Path, WithoutSessionWindowMode(live));
    }

    std::optional<UserSettingsData> UserSettings::ConsumePendingApply()
    {
        return std::exchange(Live().PendingApply, std::nullopt);
    }

    bool DisplaySettingsNeedModeSwitch(const UserDisplaySettings& display, const DisplayModeState& window,
                                       const std::optional<UserDisplaySettings>& applied)
    {
        if (window.Mode != display.Mode)
            return true;
        switch (display.Mode)
        {
            case WindowMode::BorderlessFullscreen:
                // Borderless always covers the monitor at its desktop mode.
                return false;
            case WindowMode::Windowed:
                // A windowed size of 0 keeps the current one, and so does the size already applied:
                // a difference from it is the player's own resize.
                if (applied && applied->Mode == WindowMode::Windowed && applied->Width == display.Width && applied->Height == display.Height)
                    return false;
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

    bool ApplyUserDisplaySettings(Window& window, const UserDisplaySettings& display, const std::optional<UserDisplaySettings>& applied)
    {
        const DisplayModeState state{ window.GetWindowMode(), window.GetWidth(), window.GetHeight(), window.GetCurrentVideoMode(),
                                      window.GetDesktopMode() };
        bool switched = true;
        if (DisplaySettingsNeedModeSwitch(display, state, applied))
            switched = window.SetDisplayMode({ display.Mode, display.Width, display.Height, display.RefreshRate });
        if (window.IsVSync() != display.VSync)
            window.SetVSync(display.VSync);
        return switched;
    }

    void ApplyUserAudioSettings(const UserAudioSettings& audio)
    {
        AudioEngine::SetMasterVolume(audio.MasterVolume);
    }
} // namespace OloEngine
