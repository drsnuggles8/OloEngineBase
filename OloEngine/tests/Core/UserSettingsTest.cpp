// OLO_TEST_LAYER: unit
//
// Guards Core/UserSettings.{h,cpp}, a player's per-user game settings (issue #1759): the file
// round-trips, a missing file is the first launch, an unreadable file falls back loudly to the
// defaults and is kept aside, one bad value keeps every good one, and the live state hands a
// change to the runtime exactly once, and the window switches only when the settings ask for
// another mode, size or refresh rate. Arbitrary bytes are FuzzUserSettingsYaml's. The window and
// audio effects need a real window and are covered by the packaged checks
// (scripts/steam/Test-KestrelPlaytest.ps1 -Settings).

#include "OloEngine/Core/UserSettings.h"

#include "TestTempDir.h"

#include <gtest/gtest.h>

#include <format>
#include <fstream>
#include <sstream>
#include <string>

namespace OloEngine::Tests
{
    namespace
    {
        [[nodiscard]] UserSettingsData NonDefault()
        {
            UserSettingsData s;
            s.Display.Mode = WindowMode::ExclusiveFullscreen;
            s.Display.Width = 2560;
            s.Display.Height = 1440;
            s.Display.RefreshRate = 144;
            s.Display.VSync = true;
            s.Graphics.SelectPreset(QualityPreset::Low);
            s.Graphics.Bloom = true;
            s.Graphics.Preset = QualityPreset::Custom;
            s.Audio.MasterVolume = 0.35f;
            s.Controls.CameraTurnSpeed = 1.75f;
            s.Controls.InvertCameraTurn = true;
            s.Controls.InvertCameraTilt = true;
            s.Interface.Theme = "glacier-instrument";
            s.Interface.FrameRate = FrameRateDisplay::FpsAndTime;
            s.Interface.AutosaveMinutes = 20;
            return s;
        }

        [[nodiscard]] std::string ReadAll(const std::filesystem::path& path)
        {
            std::ifstream file(path, std::ios::binary);
            std::stringstream text;
            text << file.rdbuf();
            return text.str();
        }

        void Write(const std::filesystem::path& path, const std::string& text)
        {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file << text;
        }

        [[nodiscard]] UserGraphicsSettings Preset(const QualityPreset preset)
        {
            UserGraphicsSettings graphics;
            graphics.SelectPreset(preset);
            return graphics;
        }

        // The live settings are process-global: a test that installs them leaves them uninstalled.
        class UserSettingsLiveTest : public ::testing::Test
        {
          protected:
            void TearDown() override
            {
                UserSettings::Uninstall();
            }
        };
    } // namespace

    TEST(UserSettingsTest, BorderlessFullscreenIsTheDefault)
    {
        // The owner's CP1 decision on #1759.
        EXPECT_EQ(UserSettingsData{}.Display.Mode, WindowMode::BorderlessFullscreen);
    }

    TEST(UserSettingsTest, EverySettingRoundTripsThroughTheFile)
    {
        const UserSettingsData original = NonDefault();
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, original));

        const auto loaded = UserSettings::LoadFromFile(path);
        EXPECT_EQ(loaded.Source, UserSettingsSource::File);
        EXPECT_TRUE(loaded.Problems.IsEmpty()) << (loaded.Problems.IsEmpty() ? std::string_view() : loaded.Problems[0].ToView());
        EXPECT_TRUE(Equivalent(loaded.Settings, original));
        EXPECT_EQ(loaded.Settings.Display, original.Display);
        EXPECT_EQ(loaded.Settings.Graphics, original.Graphics);
        EXPECT_FLOAT_EQ(loaded.Settings.Audio.MasterVolume, 0.35f);
        EXPECT_FLOAT_EQ(loaded.Settings.Controls.CameraTurnSpeed, 1.75f);
        EXPECT_TRUE(loaded.Settings.Controls.InvertCameraTurn);
        EXPECT_TRUE(loaded.Settings.Controls.InvertCameraTilt);
        EXPECT_EQ(loaded.Settings.Interface.Theme, "glacier-instrument");
        EXPECT_EQ(loaded.Settings.Interface.FrameRate, FrameRateDisplay::FpsAndTime);
        EXPECT_EQ(loaded.Settings.Interface.AutosaveMinutes, 20u);
    }

    // #2164: every ten minutes unless the player chose another of the offered intervals. An older
    // file has no such value; one the game does not offer is reported and the default kept.
    TEST(UserSettingsTest, TheAutosaveIntervalIsOneTheGameOffers)
    {
        EXPECT_EQ(UserSettingsData{}.Interface.AutosaveMinutes, 10u);
        const auto older = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Interface:\n    Theme: alpine-enamel\n");
        EXPECT_TRUE(older.Problems.IsEmpty());
        EXPECT_EQ(older.Settings.Interface.AutosaveMinutes, 10u);
        const auto off = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Interface:\n    AutosaveMinutes: 0\n");
        EXPECT_TRUE(off.Problems.IsEmpty());
        EXPECT_EQ(off.Settings.Interface.AutosaveMinutes, 0u);
        const auto wrong = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Interface:\n    AutosaveMinutes: 7\n");
        EXPECT_EQ(wrong.Problems.Num(), 1);
        EXPECT_EQ(wrong.Settings.Interface.AutosaveMinutes, 10u);
    }

    // #2207: no choice is told apart from "off", so a game can show it in a playtest build and not
    // in a release. An older file has no such value; a wrong one is reported and is no choice.
    TEST(UserSettingsTest, TheFrameRateDisplayIsAChoiceOnlyWhenThePlayerMadeOne)
    {
        EXPECT_EQ(UserSettingsData{}.Interface.FrameRate, FrameRateDisplay::GameDefault);
        for (const auto display : { FrameRateDisplay::GameDefault, FrameRateDisplay::Off, FrameRateDisplay::Fps, FrameRateDisplay::FpsAndTime })
        {
            FrameRateDisplay parsed{};
            EXPECT_TRUE(TryParseFrameRateDisplay(ToString(display), parsed)) << ToString(display);
            EXPECT_EQ(parsed, display);
        }
        const auto older = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Interface:\n    Theme: alpine-enamel\n");
        EXPECT_TRUE(older.Problems.IsEmpty());
        EXPECT_EQ(older.Settings.Interface.FrameRate, FrameRateDisplay::GameDefault);
        const auto wrong = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Interface:\n    Theme: alpine-enamel\n    FrameRate: 60\n");
        EXPECT_EQ(wrong.Problems.Num(), 1);
        EXPECT_EQ(wrong.Settings.Interface.FrameRate, FrameRateDisplay::GameDefault);
        EXPECT_EQ(wrong.Settings.Interface.Theme, "alpine-enamel");
    }

    TEST(UserSettingsTest, AMissingFileIsTheFirstLaunch)
    {
        const auto loaded = UserSettings::LoadFromFile(TempDir() / "never-written" / "Settings.yaml");
        EXPECT_EQ(loaded.Source, UserSettingsSource::Defaults);
        EXPECT_TRUE(loaded.Problems.IsEmpty());
        EXPECT_TRUE(loaded.PreservedCopy.empty());
        EXPECT_TRUE(Equivalent(loaded.Settings, UserSettingsData{}));
    }

    TEST(UserSettingsTest, AnUnreadableFileGivesTheDefaultsAndIsKeptAside)
    {
        const auto path = TempFile("Settings.yaml");
        const std::string corrupt = "UserSettings: [SchemaVersion: 1, Display: {Mode: Windowed\n";
        Write(path, corrupt);

        const auto loaded = UserSettings::LoadFromFile(path);
        EXPECT_EQ(loaded.Source, UserSettingsSource::DefaultsAfterError);
        ASSERT_EQ(loaded.Problems.Num(), 1);
        EXPECT_TRUE(loaded.Problems[0].Contains("not valid YAML")) << loaded.Problems[0].ToView();
        EXPECT_TRUE(Equivalent(loaded.Settings, UserSettingsData{}));
        // The only copy of the player's file survives the next save.
        ASSERT_FALSE(loaded.PreservedCopy.empty());
        EXPECT_EQ(ReadAll(loaded.PreservedCopy), corrupt);
    }

    TEST(UserSettingsTest, ALaterUnreadableFileNeverOverwritesAnEarlierCopy)
    {
        const auto path = TempFile("Settings.yaml");
        const std::string first = "UserSettings: [first\n";
        const std::string second = "UserSettings: [second\n";
        Write(path, first);
        const auto a = UserSettings::LoadFromFile(path);
        Write(path, second);
        const auto b = UserSettings::LoadFromFile(path);
        ASSERT_FALSE(a.PreservedCopy.empty());
        ASSERT_FALSE(b.PreservedCopy.empty());
        EXPECT_NE(a.PreservedCopy, b.PreservedCopy);
        EXPECT_EQ(ReadAll(a.PreservedCopy), first);
        EXPECT_EQ(ReadAll(b.PreservedCopy), second);
    }

    TEST_F(UserSettingsLiveTest, AnUnreadableFileThatCouldNotBeKeptAsideIsNeverSavedOver)
    {
        const auto path = TempFile("Settings.yaml");
        const std::string corrupt = "UserSettings: [SchemaVersion: 1\n";
        Write(path, corrupt);
        // Every name a copy could take is a directory, so copying aside fails.
        std::filesystem::path lastBlocker;
        for (u32 n = 1; n <= UserSettings::MaxPreservedCopies; ++n)
        {
            lastBlocker = path;
            lastBlocker += n == 1 ? std::string(".unreadable") : std::format(".unreadable.{}", n);
            ASSERT_TRUE(std::filesystem::create_directory(lastBlocker));
        }
        auto loaded = UserSettings::LoadFromFile(path);
        ASSERT_EQ(loaded.Source, UserSettingsSource::DefaultsAfterError);
        ASSERT_TRUE(loaded.PreservedCopy.empty());

        UserSettings::Install(path, std::move(loaded));
        UserSettings::Set(NonDefault());
        EXPECT_FALSE(UserSettings::Save());
        EXPECT_EQ(ReadAll(path), corrupt) << "the only copy of the player's file was replaced";

        // Once a copy can be made, Save makes it first and then writes.
        std::filesystem::remove(lastBlocker);
        ASSERT_TRUE(UserSettings::Save());
        EXPECT_EQ(UserSettings::GetLoadResult().PreservedCopy, lastBlocker);
        EXPECT_EQ(ReadAll(lastBlocker), corrupt);
        EXPECT_TRUE(Equivalent(UserSettings::LoadFromFile(path).Settings, NonDefault()));
    }

    TEST(UserSettingsTest, AFileWithoutTheSectionOrItsVersionIsUnreadable)
    {
        EXPECT_EQ(UserSettings::Parse("Something: else\n").Source, UserSettingsSource::DefaultsAfterError);
        EXPECT_EQ(UserSettings::Parse("UserSettings:\n  Display:\n    Mode: Windowed\n").Source, UserSettingsSource::DefaultsAfterError);
        EXPECT_EQ(UserSettings::Parse("").Source, UserSettingsSource::DefaultsAfterError);
    }

    TEST(UserSettingsTest, AFileFromANewerVersionIsNotGuessedAt)
    {
        const auto loaded = UserSettings::Parse("UserSettings:\n  SchemaVersion: 99\n  Display:\n    Mode: Windowed\n");
        EXPECT_EQ(loaded.Source, UserSettingsSource::DefaultsAfterError);
        EXPECT_EQ(loaded.Settings.Display.Mode, WindowMode::BorderlessFullscreen);
        ASSERT_EQ(loaded.Problems.Num(), 1);
        EXPECT_TRUE(loaded.Problems[0].Contains("newer version")) << loaded.Problems[0].ToView();
    }

    TEST(UserSettingsTest, OneBadValueKeepsEveryGoodOneAndIsReported)
    {
        const auto loaded = UserSettings::Parse("UserSettings:\n"
                                                "  SchemaVersion: 1\n"
                                                "  Display:\n"
                                                "    Mode: Sideways\n"
                                                "    Width: 100\n"
                                                "    Height: 900\n"
                                                "    VSync: true\n"
                                                "  Graphics:\n"
                                                "    Preset: Medium\n"
                                                "  Audio:\n"
                                                "    MasterVolume: .nan\n"
                                                "  Controls:\n"
                                                "    CameraTurnSpeed: 40\n"
                                                "    InvertCameraTilt: true\n");
        EXPECT_EQ(loaded.Source, UserSettingsSource::File);
        // Mode, Width (whose Height then has no partner), the volume and the turning speed.
        EXPECT_EQ(loaded.Problems.Num(), 5);
        EXPECT_EQ(loaded.Settings.Display.Mode, WindowMode::BorderlessFullscreen);
        EXPECT_EQ(loaded.Settings.Display.Width, 0u);
        EXPECT_EQ(loaded.Settings.Display.Height, 0u);
        EXPECT_TRUE(loaded.Settings.Display.VSync);
        EXPECT_EQ(loaded.Settings.Graphics.Preset, QualityPreset::Medium);
        EXPECT_FLOAT_EQ(loaded.Settings.Audio.MasterVolume, 1.0f);
        EXPECT_FLOAT_EQ(loaded.Settings.Controls.CameraTurnSpeed, 1.0f);
        EXPECT_TRUE(loaded.Settings.Controls.InvertCameraTilt);
    }

    TEST(UserSettingsTest, ANamedPresetOwnsItsOptionsAndCustomKeepsThePlayers)
    {
        // A named preset's options are the preset's, whatever else the file says.
        const auto named = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Graphics:\n    Preset: Low\n    Shadows: true\n");
        EXPECT_EQ(named.Settings.Graphics, Preset(QualityPreset::Low));
        EXPECT_FALSE(named.Settings.Graphics.Shadows);

        const auto custom = UserSettings::Parse("UserSettings:\n  SchemaVersion: 1\n  Graphics:\n    Preset: Custom\n    Shadows: false\n    Bloom: false\n");
        EXPECT_EQ(custom.Settings.Graphics.Preset, QualityPreset::Custom);
        const QualityTieringSettings tier = custom.Settings.Graphics.Resolve();
        EXPECT_EQ(tier.Preset, QualityPreset::Custom);
        EXPECT_FALSE(tier.ShadowEnabled);
        EXPECT_FALSE(tier.SoftShadows);
        EXPECT_FALSE(tier.BloomEnabled);
        EXPECT_TRUE(tier.DDGIEnabled);
    }

    // #1759 review: a project's own Custom tier (an authored shadow resolution) is what the frame
    // uses until the player changes the graphics, so saving another setting never replaces it.
    TEST(UserSettingsTest, TheProjectsOwnTierIsKeptUntilThePlayerChangesTheGraphics)
    {
        QualityTieringSettings project = GetPresetSettings(QualityPreset::High);
        project.Preset = QualityPreset::Custom;
        project.ShadowResolution = 1024;
        const auto shown = UserGraphicsSettings::FromTier(project);
        EXPECT_EQ(shown.Resolve(project).ShadowResolution, 1024u);

        auto changed = shown;
        changed.Bloom = !changed.Bloom;
        const auto custom = changed.Resolve(project);
        EXPECT_EQ(custom.ShadowResolution, 1024u) << "a player's Custom options lie over the project's Custom tier";
        EXPECT_EQ(custom.BloomEnabled, changed.Bloom);

        const auto named = Preset(QualityPreset::Low).Resolve(project);
        EXPECT_EQ(named.ShadowResolution, GetPresetSettings(QualityPreset::Low).ShadowResolution) << "a named preset is that preset";
    }

    // #1759 review: a project's High with a lower shadow resolution (a value the player's options
    // do not show) is Custom to the player. Left alone it is the project's tier; an explicit pick of
    // High is the canonical High.
    TEST(UserSettingsTest, PickingANamedPresetIsThatPresetOverAProjectTierThatDiffersOnlyInHiddenValues)
    {
        EXPECT_EQ(UserGraphicsSettings::FromTier(QualityTieringSettings{}).Preset, QualityPreset::High)
            << "a project that authors no tier is shown as High";
        QualityTieringSettings project = GetPresetSettings(QualityPreset::High);
        project.ShadowResolution = 1024;
        const auto shown = UserGraphicsSettings::FromTier(project);
        EXPECT_EQ(shown.Preset, QualityPreset::Custom);
        EXPECT_EQ(shown.Resolve(project).ShadowResolution, 1024u) << "untouched: the project's tier";

        auto picked = shown;
        picked.SelectPreset(QualityPreset::High);
        EXPECT_EQ(picked.Resolve(project).ShadowResolution, GetPresetSettings(QualityPreset::High).ShadowResolution)
            << "an explicit High is the canonical High";
    }

    TEST(UserSettingsTest, ANamedPresetResolvesToThatTier)
    {
        for (const auto preset : { QualityPreset::Low, QualityPreset::Medium, QualityPreset::High, QualityPreset::Ultra })
        {
            const UserGraphicsSettings graphics = Preset(preset);
            EXPECT_EQ(graphics.Preset, preset);
            const auto tier = graphics.Resolve();
            const auto expected = GetPresetSettings(preset);
            EXPECT_EQ(tier.ShadowEnabled, expected.ShadowEnabled) << QualityPresetToString(preset);
            EXPECT_EQ(tier.AO, expected.AO) << QualityPresetToString(preset);
            EXPECT_EQ(tier.DDGIEnabled, expected.DDGIEnabled) << QualityPresetToString(preset);
            EXPECT_EQ(UserGraphicsSettings::FromTier(expected).Shadows, graphics.Shadows) << QualityPresetToString(preset);
        }
    }

    TEST(UserSettingsTest, WindowModeTokensRoundTrip)
    {
        for (const auto mode : { WindowMode::Windowed, WindowMode::BorderlessFullscreen, WindowMode::ExclusiveFullscreen })
        {
            WindowMode parsed = WindowMode::Windowed;
            EXPECT_TRUE(TryParseWindowMode(ToString(mode), parsed));
            EXPECT_EQ(parsed, mode);
        }
        WindowMode untouched = WindowMode::ExclusiveFullscreen;
        EXPECT_FALSE(TryParseWindowMode("Fullscreen", untouched));
        EXPECT_EQ(untouched, WindowMode::ExclusiveFullscreen);
    }

    TEST(UserSettingsTest, AnExclusiveModeSwitchComparesTheRefreshRate)
    {
        // The window holds 1920x1080@60 exclusively on a 3840x2160@60 desktop.
        const DisplayModeState window{ WindowMode::ExclusiveFullscreen, 1920, 1080, { 1920, 1080, 60 }, { 3840, 2160, 60 } };
        UserDisplaySettings display;
        display.Mode = WindowMode::ExclusiveFullscreen;
        display.Width = 1920;
        display.Height = 1080;
        display.RefreshRate = 144;
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, window)) << "the same size at another rate is another mode";
        display.RefreshRate = 60;
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, window));
        display.RefreshRate = 0;
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, window)) << "a zero rate takes any rate";
    }

    TEST(UserSettingsTest, TheDesktopExclusiveModeIsTheDesktopsNotTheWindowsSize)
    {
        UserDisplaySettings display;
        display.Mode = WindowMode::ExclusiveFullscreen; // Width and Height 0: the desktop's mode.
        // Started exclusive at 1280x720: the desktop (3840x2160) is still owed.
        const DisplayModeState small{ WindowMode::ExclusiveFullscreen, 1280, 720, { 1280, 720, 60 }, { 3840, 2160, 60 } };
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, small));
        const DisplayModeState atDesktop{ WindowMode::ExclusiveFullscreen, 3840, 2160, { 3840, 2160, 60 }, { 3840, 2160, 60 } };
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, atDesktop));
        // The desktop's size at another rate is not the desktop's mode.
        const DisplayModeState slower{ WindowMode::ExclusiveFullscreen, 1920, 1080, { 1920, 1080, 60 }, { 1920, 1080, 144 } };
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, slower)) << "Desktop includes the desktop's rate";
    }

    TEST(UserSettingsTest, BorderlessAndAKeptWindowSizeNeedNoSwitch)
    {
        const VideoMode desktop{ 3840, 2160, 60 };
        UserDisplaySettings display; // Borderless, desktop size.
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, { WindowMode::BorderlessFullscreen, 3840, 2160, desktop, desktop }));
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, { WindowMode::Windowed, 1280, 720, desktop, desktop }));
        display.Mode = WindowMode::Windowed;
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, { WindowMode::Windowed, 1000, 700, desktop, desktop })) << "0 keeps the size";
        display.Width = 1600;
        display.Height = 900;
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, { WindowMode::Windowed, 1280, 720, desktop, desktop }));
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, { WindowMode::Windowed, 1600, 900, desktop, desktop }));
    }

    TEST(UserSettingsTest, AWindowThePlayerResizedKeepsItsSizeUntilAnotherOneIsChosen)
    {
        const VideoMode desktop{ 3840, 2160, 60 };
        UserDisplaySettings display;
        display.Mode = WindowMode::Windowed;
        display.Width = 1600;
        display.Height = 900;
        const DisplayModeState resized{ WindowMode::Windowed, 1210, 803, desktop, desktop };
        EXPECT_FALSE(DisplaySettingsNeedModeSwitch(display, resized, display)) << "another setting was changed, not the size";
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, resized)) << "nothing was applied yet: the size is still owed";
        UserDisplaySettings larger = display;
        larger.Width = 1920;
        larger.Height = 1080;
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(larger, resized, display));
        const DisplayModeState borderless{ WindowMode::BorderlessFullscreen, 3840, 2160, desktop, desktop };
        EXPECT_TRUE(DisplaySettingsNeedModeSwitch(display, borderless, display)) << "the mode is not the one applied";
    }

    TEST(UserSettingsTest, ThePathIsOneDirectoryPerGame)
    {
        for (const char* unusable : { "", ".", "..", "../Other", "A/B", "C:\\Windows", "a:b" })
            EXPECT_TRUE(UserSettings::DefaultPath(unusable).empty()) << unusable;
        // Empty only on a machine that names no per-user directory at all.
        if (const auto path = UserSettings::DefaultPath("KESTREL"); !path.empty())
        {
            EXPECT_EQ(path.filename(), "Settings.yaml");
            EXPECT_EQ(path.parent_path().filename(), "KESTREL");
        }
    }

    TEST(UserSettingsTest, VolumesCompareWithinTheFilesPrecision)
    {
        const UserSettingsData a;
        UserSettingsData b;
        b.Audio.MasterVolume = a.Audio.MasterVolume - 0.00001f;
        EXPECT_TRUE(Equivalent(a, b));
        b.Audio.MasterVolume = 0.5f;
        EXPECT_FALSE(Equivalent(a, b));

        b = a;
        b.Controls.CameraTurnSpeed = a.Controls.CameraTurnSpeed + 0.00001f;
        EXPECT_TRUE(Equivalent(a, b));
        b.Controls.CameraTurnSpeed = 1.5f;
        EXPECT_FALSE(Equivalent(a, b));
        b = a;
        b.Controls.InvertCameraTurn = true;
        EXPECT_FALSE(Equivalent(a, b)) << "Apply stays available for a switch alone";
        b = a;
        b.Controls.InvertCameraTilt = true;
        EXPECT_FALSE(Equivalent(a, b));
    }

    // #1759: the HUD's theme switch saves the theme alone. A command-line window mode (live, not
    // saved) stays out of the file, and nothing is queued for the runtime to apply.
    TEST_F(UserSettingsLiveTest, AnInterfaceSaveKeepsTheFilesOtherValuesAndAppliesNothing)
    {
        const auto path = TempFile("Settings.yaml");
        const UserSettingsData saved = NonDefault();
        ASSERT_TRUE(UserSettings::SaveToFile(path, saved));
        auto loaded = UserSettings::LoadFromFile(path);
        loaded.Settings.Display.Mode = WindowMode::Windowed; // as --windowed does for one session
        UserSettings::Install(path, std::move(loaded));

        UserInterfaceSettings ui;
        ui.Theme = "timber-and-brass";
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        EXPECT_EQ(UserSettings::Get().Interface.Theme, "timber-and-brass");
        EXPECT_EQ(UserSettings::Get().Display.Mode, WindowMode::Windowed) << "the session's window mode stays live";
        EXPECT_FALSE(UserSettings::ConsumePendingApply()) << "a theme needs no apply";

        const auto reread = UserSettings::LoadFromFile(path);
        EXPECT_EQ(reread.Settings.Interface.Theme, "timber-and-brass");
        EXPECT_EQ(reread.Settings.Display.Mode, WindowMode::ExclusiveFullscreen) << "the file keeps its own window mode";
        auto expected = saved;
        expected.Interface = ui;
        EXPECT_TRUE(Equivalent(reread.Settings, expected)) << "nothing else in the file changed";
    }

    TEST_F(UserSettingsLiveTest, AnInterfaceSaveWithNoFileYetWritesTheLiveSettingsWithoutTheSessionMode)
    {
        const auto path = TempFile("Settings.yaml");
        std::error_code ec;
        std::filesystem::remove(path, ec);
        UserSettingsLoadResult first; // a first launch: no file
        first.SavedWindowMode = first.Settings.Display.Mode;
        first.Settings.Display.Mode = WindowMode::Windowed; // --windowed, for this session
        UserSettings::Install(path, std::move(first));
        UserInterfaceSettings ui;
        ui.Theme = "alpine-enamel";
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        const auto reread = UserSettings::LoadFromFile(path);
        EXPECT_EQ(reread.Source, UserSettingsSource::File);
        EXPECT_EQ(reread.Settings.Interface.Theme, "alpine-enamel");
        EXPECT_EQ(reread.Settings.Display.Mode, WindowMode::BorderlessFullscreen) << "the session's --windowed is not saved";
        EXPECT_EQ(UserSettings::Get().Display.Mode, WindowMode::Windowed) << "and stays live";
    }

    TEST_F(UserSettingsLiveTest, AnInterfaceSaveKeepsACopyOfAFileThatBecameUnreadable)
    {
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, NonDefault()));
        UserSettings::Install(path, UserSettings::LoadFromFile(path));
        {
            std::ofstream later(path, std::ios::binary | std::ios::trunc);
            later << "UserSettings: [this is: not, a map\n";
        }
        UserInterfaceSettings ui;
        ui.Theme = "timber-and-brass";
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        const auto& copy = UserSettings::GetLoadResult().PreservedCopy;
        ASSERT_FALSE(copy.empty()) << "the file it could not read was copied aside before the write";
        std::ifstream kept(copy, std::ios::binary);
        std::stringstream text;
        text << kept.rdbuf();
        EXPECT_NE(text.str().find("not, a map"), std::string::npos);
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Interface.Theme, "timber-and-brass");
    }

    TEST_F(UserSettingsLiveTest, AnInterfaceSaveDoesNotCopyTheUnreadableFileStartupKeptAgain)
    {
        const auto path = TempFile("Settings.yaml");
        {
            std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
            corrupt << "UserSettings: [this is: not, a map\n";
        }
        auto loaded = UserSettings::LoadFromFile(path);
        ASSERT_EQ(loaded.Source, UserSettingsSource::DefaultsAfterError);
        ASSERT_FALSE(loaded.PreservedCopy.empty());
        UserSettings::Install(path, std::move(loaded));
        UserInterfaceSettings ui;
        ui.Theme = "alpine-enamel";
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        auto second = path;
        second += ".unreadable.2";
        EXPECT_FALSE(std::filesystem::exists(second)) << "the file startup copied aside is not copied twice";
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Interface.Theme, "alpine-enamel");
    }

    TEST_F(UserSettingsLiveTest, AFileThatBecameUnreadableAndCannotBeCopiedIsNeverSavedOver)
    {
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, NonDefault()));
        UserSettings::Install(path, UserSettings::LoadFromFile(path));
        // Every copy slot is taken, so no copy of the file can be made.
        for (u32 n = 1; n <= UserSettings::MaxPreservedCopies; ++n)
        {
            auto slot = path;
            slot += n == 1 ? std::string(".unreadable") : std::format(".unreadable.{}", n);
            std::ofstream(slot, std::ios::binary) << "taken";
        }
        const std::string unreadable = "UserSettings: [this is: not, a map\n";
        {
            std::ofstream later(path, std::ios::binary | std::ios::trunc);
            later << unreadable;
        }
        UserInterfaceSettings ui;
        ui.Theme = "timber-and-brass";
        EXPECT_FALSE(UserSettings::SaveInterface(ui)) << "no copy, no write";
        EXPECT_FALSE(UserSettings::Save()) << "and a later full Save does not write over it either";
        std::ifstream kept(path, std::ios::binary);
        std::stringstream text;
        text << kept.rdbuf();
        EXPECT_EQ(text.str(), unreadable);
    }

    // #1759 review: a theme save changes Interface.Theme alone. Every other value keeps its
    // written form (a volume with six decimals is not rounded) and keys this version does not
    // know survive.
    TEST_F(UserSettingsLiveTest, AnInterfaceSaveRewritesOnlyTheInterfaceSettings)
    {
        const auto path = TempFile("Settings.yaml");
        Write(path, "UserSettings:\n  SchemaVersion: 1\n  Audio:\n    MasterVolume: 0.123456\n  Later:\n    Key: 7\n");
        UserSettings::Install(path, UserSettings::LoadFromFile(path));
        UserInterfaceSettings ui;
        ui.Theme = "alpine-enamel";
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        const auto text = ReadAll(path);
        EXPECT_NE(text.find("0.123456"), std::string::npos) << text;
        EXPECT_NE(text.find("Later"), std::string::npos) << "an unknown key is kept:\n"
                                                         << text;
        const auto reread = UserSettings::LoadFromFile(path);
        EXPECT_EQ(reread.Source, UserSettingsSource::File);
        EXPECT_EQ(reread.Settings.Interface.Theme, "alpine-enamel");
        EXPECT_EQ(text.find("FrameRate"), std::string::npos) << "a choice the player did not make is not written";

        // The key that switches the frame-rate display saves the same way.
        ui.FrameRate = FrameRateDisplay::Fps;
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        EXPECT_NE(ReadAll(path).find("0.123456"), std::string::npos);
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Interface.FrameRate, FrameRateDisplay::Fps);
        ui.FrameRate = FrameRateDisplay::GameDefault;
        ASSERT_TRUE(UserSettings::SaveInterface(ui));
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Interface.FrameRate, FrameRateDisplay::GameDefault) << "and can be taken back";
    }

    // #1759 review: Settings > Apply checks the file as it is now, as a theme save does. A file
    // that became unreadable while the game ran is copied aside before Apply writes over it.
    TEST_F(UserSettingsLiveTest, AFullSaveKeepsACopyOfAFileThatBecameUnreadable)
    {
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, NonDefault()));
        UserSettings::Install(path, UserSettings::LoadFromFile(path));
        const std::string unreadable = "UserSettings: [this is: not, a map\n";
        Write(path, unreadable);
        UserSettings::Set(UserSettingsData{});
        ASSERT_TRUE(UserSettings::Save());
        const auto& copy = UserSettings::GetLoadResult().PreservedCopy;
        ASSERT_FALSE(copy.empty()) << "the file it could not read was copied aside before the write";
        EXPECT_EQ(ReadAll(copy), unreadable);
        EXPECT_TRUE(Equivalent(UserSettings::LoadFromFile(path).Settings, UserSettingsData{}));
    }

    // #1759 review: --windowed is for one session. Applying another setting writes the mode it
    // overrode; a mode the player picks in Settings is saved from then on.
    TEST_F(UserSettingsLiveTest, AFullSaveWritesTheModeASessionFlagOverrode)
    {
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, NonDefault())); // exclusive fullscreen
        auto loaded = UserSettings::LoadFromFile(path);
        loaded.SavedWindowMode = loaded.Settings.Display.Mode;
        loaded.Settings.Display.Mode = WindowMode::Windowed; // --windowed
        UserSettings::Install(path, std::move(loaded));

        auto edit = UserSettings::Get();
        edit.Audio.MasterVolume = 0.6f;
        UserSettings::Set(edit);
        ASSERT_TRUE(UserSettings::Save());
        auto reread = UserSettings::LoadFromFile(path);
        EXPECT_EQ(reread.Settings.Display.Mode, WindowMode::ExclusiveFullscreen) << "the session's --windowed is not saved";
        EXPECT_NEAR(reread.Settings.Audio.MasterVolume, 0.6f, 1e-4f);
        EXPECT_EQ(UserSettings::Get().Display.Mode, WindowMode::Windowed) << "and stays live";

        edit.Display.Mode = WindowMode::BorderlessFullscreen;
        UserSettings::Set(edit);
        ASSERT_TRUE(UserSettings::Save());
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Display.Mode, WindowMode::BorderlessFullscreen) << "a mode the player picked";
        edit.Display.Mode = WindowMode::Windowed;
        UserSettings::Set(edit);
        ASSERT_TRUE(UserSettings::Save());
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Display.Mode, WindowMode::Windowed) << "is saved from then on, Windowed included";
    }

    // #1759 review: the player's pick of another window mode retires the session override when it
    // goes live, not when a save writes it; a save in between may be refused or never happen.
    TEST_F(UserSettingsLiveTest, APickedWindowModeIsThePlayersBeforeAnySaveWritesIt)
    {
        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, NonDefault())); // exclusive fullscreen
        auto loaded = UserSettings::LoadFromFile(path);
        loaded.SavedWindowMode = loaded.Settings.Display.Mode;
        loaded.Settings.Display.Mode = WindowMode::Windowed; // --windowed
        UserSettings::Install(path, std::move(loaded));

        auto edit = UserSettings::Get();
        edit.Display.Mode = WindowMode::BorderlessFullscreen;
        UserSettings::Set(edit); // applied, not saved
        edit.Display.Mode = WindowMode::Windowed;
        UserSettings::Set(edit);
        ASSERT_TRUE(UserSettings::Save());
        EXPECT_EQ(UserSettings::LoadFromFile(path).Settings.Display.Mode, WindowMode::Windowed)
            << "Windowed is the player's choice now, not the session's override";
    }

    // #1759 review: a project tier authored as a named preset with other options ("High without
    // shadows") is the player's setting as Custom, so it reads back the same after a save and a
    // relaunch and still resolves to the tier as authored. A preset's own options stay named.
    TEST_F(UserSettingsLiveTest, AProjectsModifiedNamedTierSurvivesASaveAndARelaunch)
    {
        EXPECT_EQ(UserGraphicsSettings::FromTier(GetPresetSettings(QualityPreset::High)).Preset, QualityPreset::High);

        QualityTieringSettings project = GetPresetSettings(QualityPreset::High);
        project.ShadowEnabled = false;
        project.ShadowResolution = 1024;
        UserSettingsData first;
        first.Graphics = UserGraphicsSettings::FromTier(project);
        EXPECT_EQ(first.Graphics.Preset, QualityPreset::Custom);

        const auto path = TempFile("Settings.yaml");
        ASSERT_TRUE(UserSettings::SaveToFile(path, first));
        const auto tier = UserSettings::LoadFromFile(path).Settings.Graphics.Resolve(project);
        EXPECT_FALSE(tier.ShadowEnabled) << "the project's shadows stay off after a relaunch";
        EXPECT_EQ(tier.ShadowResolution, 1024u) << "and the tier is the project's as authored";

        auto changed = first.Graphics;
        changed.Bloom = !changed.Bloom;
        const auto custom = changed.Resolve(project);
        EXPECT_EQ(custom.ShadowResolution, 1024u) << "a player's option lies over the project's tier, not High's";
        EXPECT_FALSE(custom.ShadowEnabled);
        EXPECT_EQ(custom.BloomEnabled, changed.Bloom);
    }

    // #1759 review: an Interface value that is not a section (another version's, a hand edit) is
    // never replaced by a theme save: the save is refused and the file left as it is. The theme
    // still applies for the session.
    TEST_F(UserSettingsLiveTest, AThemeSaveNeverReplacesAnInterfaceValueThatIsNotASection)
    {
        const auto path = TempFile("Settings.yaml");
        const std::string original = "UserSettings:\n  SchemaVersion: 1\n  Interface: [custom]\n  Audio:\n    MasterVolume: 0.5\n";
        Write(path, original);
        UserSettings::Install(path, UserSettings::LoadFromFile(path));
        UserInterfaceSettings ui;
        ui.Theme = "alpine-enamel";
        EXPECT_FALSE(UserSettings::SaveInterface(ui));
        EXPECT_EQ(ReadAll(path), original) << "the file is left as it is";
        EXPECT_EQ(UserSettings::Get().Interface.Theme, "alpine-enamel") << "the theme applies for the session";
    }

    TEST_F(UserSettingsLiveTest, AChangeIsHandedToTheRuntimeOnce)
    {
        UserSettings::Set(NonDefault());
        EXPECT_FALSE(UserSettings::ConsumePendingApply()) << "nothing is applied before the runtime installs settings";

        UserSettings::Install(TempFile("Settings.yaml"), {});
        EXPECT_TRUE(UserSettings::IsInstalled());
        EXPECT_FALSE(UserSettings::ConsumePendingApply()) << "installing applies nothing by itself";

        UserSettings::Set(NonDefault());
        EXPECT_TRUE(Equivalent(UserSettings::Get(), NonDefault()));
        const auto pending = UserSettings::ConsumePendingApply();
        ASSERT_TRUE(pending);
        EXPECT_TRUE(Equivalent(*pending, NonDefault()));
        EXPECT_FALSE(UserSettings::ConsumePendingApply());

        ASSERT_TRUE(UserSettings::Save());
        EXPECT_TRUE(Equivalent(UserSettings::LoadFromFile(UserSettings::GetPath()).Settings, NonDefault()));
    }
} // namespace OloEngine::Tests
