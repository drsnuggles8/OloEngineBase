// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of KESTREL's front-end screens (#1759) in every UI theme:
// Settings on each of its five tabs and Credits, on the evening behind the main menu, and once, in
// the main menu's own style, the main menu before and after the first save (focus on its first
// entry), New game, Load (a fixed list of saves) and one resort's saves, over the launcher scene, and the pause menu, its Save page,
// the save notices and Settings opened from it over a paused
// KestrelStart.olo. Run in its own process with OLO_KESTREL_MENU_VISUAL=gl or
// OLO_KESTREL_MENU_VISUAL=vulkan. Writes KestrelMenu_<Backend>_<Theme>_<screen>.png into the
// git-ignored OloEditor/assets/tests/visual/.
//
// Windowless (KestrelVisualCapture.h): nothing appears on screen and no display setting is
// applied. The screens draw from the shell's own classes through the scene's UI overlay, as the
// runtime draws them; Settings edits a copy (its Display tab is shown on a fixed list of video
// modes, not this machine's monitors) and nothing here presses Apply. Asserts each screen draws
// over its scene, the themes differ on every screen, Alpine Enamel's card is the light one, and
// the pause menu lays exactly its theme's shade over the paused game.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelConstructionTestSupport.h"
#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Playtest/MenuBackdrop.h"
#include "Kestrel/Playtest/MenuFlow.h"
#include "Kestrel/Playtest/MenuTheme.h"
#include "Kestrel/Playtest/PlaytestShell.h"
#include "Kestrel/Playtest/ResortSaves.h"
#include "Kestrel/Playtest/SettingsScreen.h"
#include "Kestrel/Playtest/StyledMenu.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <gtest/gtest.h>

#include <array>
#include <cctype>
#include <filesystem>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        const Timestep kFrame{ 1.0f / 60.0f };
        // Frames drawn before a capture: a window's height is measured the frame before, and the
        // focus moves on the frame after the key.
        constexpr int kSettle = 4;

        // The screens the scene's UI pass draws: Scene::SetUIOverlay takes a plain function.
        const Menu::Ui* s_Screens = nullptr;

        void DrawScreens(const u32 width, const u32 height)
        {
            if (s_Screens)
                s_Screens->Render(width, height);
        }

        struct ScreensOverlay
        {
            explicit ScreensOverlay(const Menu::Ui& ui)
            {
                s_Screens = &ui;
            }
            ~ScreensOverlay()
            {
                s_Screens = nullptr;
            }
            ScreensOverlay(const ScreensOverlay&) = delete;
            ScreensOverlay& operator=(const ScreensOverlay&) = delete;
        };

        // A running scene that is stopped on every exit, while the device is still alive.
        struct RunningScene
        {
            Ref<Scene> Instance;

            explicit RunningScene(const std::filesystem::path& file)
            {
                auto scene = Scene::Create();
                if (!SceneSerializer(scene).Deserialize(file))
                {
                    ADD_FAILURE() << "could not load " << file.string();
                    return;
                }
                scene->SetIs3DModeEnabled(true);
                scene->SetRenderingEnabled(true);
                scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
                Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
                scene->SetUIOverlay(&DrawScreens);
                scene->PinGameContent();
                scene->OnRuntimeStart();
                Instance = std::move(scene);
            }
            ~RunningScene()
            {
                if (Instance)
                    Instance->OnRuntimeStop();
            }
            RunningScene(const RunningScene&) = delete;
            RunningScene& operator=(const RunningScene&) = delete;
        };

        // What the Display tab offers: a fixed list, so the capture is the same on every machine
        // and nothing asks this one's monitors.
        TArray<VideoMode> CaptureModes()
        {
            TArray<VideoMode> modes;
            modes.Add({ 1280, 720, 60 });
            modes.Add({ 1600, 900, 60 });
            modes.Add({ 1920, 1080, 60 });
            modes.Add({ 1920, 1080, 144 });
            modes.Add({ 2560, 1440, 144 });
            return modes;
        }
        constexpr VideoMode kCaptureDesktop{ 2560, 1440, 144 };

        // What the Load page lists: a resort with a name, one from before the names (#2208), each
        // kind of save (autosaves too), one this build cannot load and one from before the resort IDs.
        std::vector<SaveFileInfo> CaptureSaves()
        {
            constexpr i64 noon = 1'797'940'800; // 22 December 2026, 12:00 UTC
            const auto save = [](const std::string& slot, const i64 at, const std::string& name, const f32 played = 0.0f)
            {
                SaveFileInfo info;
                info.FilePath = "Saves/" + slot + ".olosave";
                info.Metadata.TimestampUTC = at;
                info.Metadata.DisplayName = name;
                info.Metadata.PlaytimeSeconds = played;
                return info;
            };
            std::vector<SaveFileInfo> saves{
                save("quicksave_resort-4_0", noon, "Falkenalm: 3 January 1950, 09:20, 2 lifts", 22'800.0f),
                save("save_resort-4_1", noon - 1800, "Falkenalm: 3 January 1950, 08:10, 2 lifts: Before the Zürich lift – second try", 21'000.0f),
                save("quicksave_resort-4_1", noon - 7200, "Falkenalm: 2 January 1950, 14:05, 1 lift", 15'600.0f),
                save("quicksave_lab-3_2", noon - 86'400, "First Descent lab 3: 1 January 1950, 10:15"),
                save("quicksave_0", noon - 500'000, "Quick Save"),
                // #2164: the game's own saves beside the player's.
                save("autosave_resort-4_2", noon + 600, "Falkenalm: 3 January 1950, 09:45, 2 lifts", 23'400.0f),
                save("autosave_resort-4_0", noon - 3600, "Falkenalm: 3 January 1950, 07:30, 2 lifts", 19'200.0f),
            };
            saves[3].Compatible = false;
            saves[3].IncompatibleReason = "Kestrel save version 13; this build loads 15";
            return saves;
        }

        // The edited copy as a player would see it with this theme chosen and exclusive 1920x1080
        // picked (never applied).
        void PrepareEdit(SettingsScreen& settings, const Menu::Theme& theme)
        {
            auto& edit = settings.Edited();
            edit.Interface.Theme = std::string(theme.Key);
            edit.Display.Mode = WindowMode::ExclusiveFullscreen;
            edit.Display.Width = 1920;
            edit.Display.Height = 1080;
            edit.Display.RefreshRate = 144;
        }

        struct Capture
        {
            std::string Screen;
            sizet Theme = 0;
            std::vector<u8> Pixels;
        };

        TEST(KestrelMenuVisualEvidence, CapturesEveryScreenInEveryThemeAt1080p)
        {
#if OLO_ENABLE_CSHARP_SCRIPTING
            const auto mode = Env::Get("OLO_KESTREL_MENU_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_MENU_VISUAL=gl or vulkan to capture 1920x1080 menu screenshots";

            const bool vulkan = (*mode == "vulkan" || *mode == "Vulkan");
            const std::string backendName = vulkan ? "Vulkan" : "OpenGL";

            const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
            const std::filesystem::path prevCwd = std::filesystem::current_path();
            std::filesystem::current_path(editorRoot);
            struct RestoreCwd
            {
                std::filesystem::path Path;
                ~RestoreCwd()
                {
                    std::error_code ignored;
                    std::filesystem::current_path(Path, ignored);
                }
            } restoreCwd{ prevCwd };

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL menu capture"));

            ASSERT_NE(Project::GetActive(), nullptr) << "KestrelTestMain must have Kestrel.oloproj mounted";
            ASSERT_TRUE(std::filesystem::is_regular_file("Resources/Scripts/OloEngine-ScriptCore.dll"));
            ASSERT_TRUE(std::filesystem::is_regular_file("KestrelProject/Assets/Scripts/Binaries/Kestrel-Scripting.dll"))
                << "build OloProjectScripts first";
            ASSERT_TRUE(StartScriptRuntimeOnce());

            Menu::Ui ui;
            // The package ships every theme's fonts: a missing one would draw in the default font.
            ASSERT_TRUE(ui.LoadFonts()) << "a theme font could not be loaded (see the log)";
            Menu::Backdrop evening;
            ASSERT_TRUE(evening.Load()) << "a picture of the main menu could not be loaded (see the log)";
            const ScreensOverlay overlay(ui);

            const std::filesystem::path outDir = editorRoot / "assets" / "tests" / "visual";
            const auto themes = Menu::Themes();
            ASSERT_GE(themes.size(), 4u);
            std::vector<Capture> captures;
            // The main menu's own style, after the player's themes.
            const sizet front = themes.size();

            // One screen: kSettle frames of `draw` in the styled UI, then the frame read back.
            // `focusFirst` moves the keyboard focus to the first control, as Down would.
            const auto captureScreen = [&](Scene& scene, const Menu::Theme* theme, const std::function<void()>& draw, bool focusFirst, bool input = false)
            {
                const auto& drawTheme = theme ? *theme : themes[0];
                for (int frame = 0; frame < kSettle; ++frame)
                {
                    if (focusFirst && frame == 1)
                        EXPECT_TRUE(ui.OnKey(Key::Down)) << "the screen showed no control to focus";
                    device.Frame([&]()
                                 {
                        ui.Begin(kCaptureWidth, kCaptureHeight, drawTheme, /*input=*/focusFirst || input, { -1000.0f, -1000.0f });
                        if (theme)
                            draw();
                        ui.End();
                        scene.OnUpdateRuntime(kFrame); });
                }
            };

            const auto save = [&](const std::string& screen, const sizet themeIndex)
            {
                const auto name = themeIndex == front ? std::string("Front") : std::string(themes[themeIndex].DisplayName);
                std::string fileTheme;
                for (const char c : name)
                {
                    if (std::isalnum(static_cast<unsigned char>(c)))
                        fileTheme += c;
                }
                const auto png = outDir / ("KestrelMenu_" + backendName + "_" + fileTheme + "_" + screen + ".png");
                auto pixels = CaptureUIComposite(png);
                EXPECT_EQ(pixels.size(), static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4) << screen;
                std::cout << "[KestrelMenu] " << backendName << ' ' << fileTheme << ' ' << screen << " path=" << png.string() << '\n';
                captures.push_back({ screen, themeIndex, std::move(pixels) });
            };

            // ── The launcher's screens, over Scenes/KestrelShell.olo ──
            std::vector<u8> shellBaseline;
            {
                RunningScene shellScene(ProjectDirectory() / "Assets" / PlaytestShell::ShellScene);
                ASSERT_TRUE(shellScene.Instance);
                Scene& scene = *shellScene.Instance;
                captureScreen(scene, nullptr, {}, false);
                shellBaseline = CaptureUIComposite(outDir / ("KestrelMenu_" + backendName + "_ShellSceneOnly.png"));
                ASSERT_FALSE(shellBaseline.empty());

                struct ShellScreen
                {
                    std::string Name;
                    std::optional<SettingsScreen::Tab> Tab;
                };
                // A moment of the evening, the same in every run.
                constexpr f64 kMoment = 21.4;
                for (const std::string screen : { "main", "main-continue", "new-game", "load", "load-resort" })
                {
                    PlaytestShell shell;
                    shell.Start("menu-capture", {}, Project::GetAssetDirectory() / "Credits" / "Credits.yaml");
                    if (screen == "main-continue")
                        shell.RefreshSaves(CaptureSaves());
                    if (screen == "new-game")
                        shell.ShowNewGame();
                    if (screen.starts_with("load"))
                        shell.ShowSaves(CaptureSaves());
                    if (screen == "load-resort")
                        shell.OpenResort("resort-4");
                    EXPECT_TRUE(shell.IsOnFrontPage()) << screen;
                    PlaytestShell::Choice chosen = PlaytestShell::Choice::None;
                    // New game has its focus in the name field from the start.
                    captureScreen(scene, &Menu::FrontTheme(), [&]()
                                  { evening.Draw(ui, kMoment);
                                    chosen = shell.Draw(ui); }, screen != "new-game", /*input=*/true);
                    EXPECT_EQ(chosen, PlaytestShell::Choice::None) << "a capture chose " << screen;
                    save(screen, front);
                }
                const std::array<ShellScreen, 6> screens{ {
                    { "settings-graphics", SettingsScreen::Tab::Graphics },
                    { "settings-display", SettingsScreen::Tab::Display },
                    { "settings-audio", SettingsScreen::Tab::Audio },
                    { "settings-controls", SettingsScreen::Tab::Controls },
                    { "settings-interface", SettingsScreen::Tab::Interface },
                    { "credits", std::nullopt },
                } };
                for (sizet t = 0; t < themes.size(); ++t)
                {
                    for (const auto& screen : screens)
                    {
                        // A fresh launcher per screen, as a --playtest-page launch opens it.
                        PlaytestShell shell;
                        shell.Start("menu-capture", {}, Project::GetAssetDirectory() / "Credits" / "Credits.yaml");
                        if (screen.Tab)
                        {
                            shell.Settings().Open(screen.Tab, CaptureModes(), kCaptureDesktop);
                            PrepareEdit(shell.Settings(), themes[t]);
                        }
                        else
                        {
                            shell.ShowCredits();
                        }
                        EXPECT_FALSE(shell.IsOnFrontPage()) << screen.Name;
                        PlaytestShell::Choice chosen = PlaytestShell::Choice::None;
                        captureScreen(scene, &themes[t], [&]()
                                      { evening.Draw(ui, kMoment);
                                        chosen = shell.Draw(ui); }, false);
                        EXPECT_EQ(chosen, PlaytestShell::Choice::None) << "a capture chose " << screen.Name;
                        save(screen.Name, t);
                    }
                }
                // Clear the overlay's last frame before the scene stops.
                captureScreen(scene, nullptr, {}, false);
            }

            // ── The pause menu and Settings from it, over a paused Scenes/KestrelStart.olo ──
            std::vector<u8> gameBaseline;
            {
                RunningScene gameScene(ProjectDirectory() / "Assets" / PlaytestShell::GameScene);
                ASSERT_TRUE(gameScene.Instance);
                Scene& scene = *gameScene.Instance;
                // A game opens at midnight, and a November night is too dark to show a dim.
                ASSERT_NO_FATAL_FAILURE(ConstructionFixture::AdvanceTo(scene, 12 * 3'600, 0));
                for (int frame = 0; frame < 8; ++frame)
                    captureScreen(scene, nullptr, {}, false);
                gameBaseline = CaptureUIComposite(outDir / ("KestrelMenu_" + backendName + "_GameSceneOnly.png"));
                ASSERT_FALSE(gameBaseline.empty());

                // A player's way in: Esc that no script consumed pauses after the tick that saw it.
                MenuFlow menu;
                ResortSaves::CurrentResort resort;
                resort.StartNew("Falkenalm");
                ResortSaves::Notice notice;
                menu.UseResort(resort, notice);
                SettingsScreen settings;
                menu.SceneStarted(scene, /*onShell=*/false, /*onGame=*/true);
                Input::OnKeyAction(Key::Escape, true);
                // A simulation tick without a render: outside a device frame (Vulkan records only
                // inside one).
                scene.SetRenderingEnabled(false);
                scene.OnUpdateRuntime(kFrame);
                scene.SetRenderingEnabled(true);
                Input::OnKeyAction(Key::Escape, false);
                const auto step = menu.Frame(scene, false, true, settings);
                EXPECT_FALSE(step.Request);
                ASSERT_TRUE(menu.IsPaused()) << "Esc did not pause the game";
                struct ResumeOnExit
                {
                    MenuFlow& Menu;
                    SettingsScreen& Settings;
                    Scene& Running;
                    ~ResumeOnExit()
                    {
                        Settings.Close();
                        if (Menu.IsPaused())
                            (void)Menu.KeyPressed(Key::Escape, Running, true, Settings);
                    }
                } resume{ menu, settings, scene };

                for (sizet t = 0; t < themes.size(); ++t)
                {
                    captureScreen(scene, &themes[t], [&]()
                                  { EXPECT_TRUE(menu.Draw(ui, true, settings)); }, false);
                    save("pause", t);

                    // What F5 and Save say, over the menu they are pressed on.
                    captureScreen(scene, &themes[t], [&]()
                                  { EXPECT_TRUE(menu.Draw(ui, true, settings));
                                    ui.Toast(ResortSaves::ResultText(SaveLoadResult::Success, "Falkenalm"), false); }, false);
                    save("pause-saved", t);
                    captureScreen(scene, &themes[t], [&]()
                                  { EXPECT_TRUE(menu.Draw(ui, true, settings));
                                    ui.Toast(ResortSaves::ResultText(SaveLoadResult::IOError, "Falkenalm"), true); }, false);
                    save("pause-not-saved", t);

                    // The Save page, opened by keyboard: Resume, Save, Enter.
                    const auto drawMenu = [&]()
                    { EXPECT_TRUE(menu.Draw(ui, true, settings)); };
                    captureScreen(scene, &themes[t], drawMenu, false, /*input=*/true);
                    for (const auto key : { Key::Down, Key::Down, Key::Enter })
                    {
                        EXPECT_TRUE(ui.OnKey(key));
                        captureScreen(scene, &themes[t], drawMenu, false, /*input=*/true);
                    }
                    (void)menu.Frame(scene, false, true, settings);
                    captureScreen(scene, &themes[t], drawMenu, false, /*input=*/true);
                    save("pause-save-page", t);
                    (void)menu.KeyPressed(Key::Escape, scene, true, settings);

                    // The Keys page (#2207), with the frame rate in its corner: Resume, Save, Settings, Keys.
                    const auto drawWithRate = [&]()
                    {
                        EXPECT_TRUE(menu.Draw(ui, true, settings));
                        ui.Corner("144 FPS   6.9 ms");
                    };
                    captureScreen(scene, &themes[t], drawWithRate, false, /*input=*/true);
                    for (const auto key : { Key::Down, Key::Down, Key::Down, Key::Down, Key::Enter })
                    {
                        EXPECT_TRUE(ui.OnKey(key));
                        captureScreen(scene, &themes[t], drawWithRate, false, /*input=*/true);
                    }
                    captureScreen(scene, &themes[t], drawWithRate, false, /*input=*/true);
                    save("pause-keys", t);
                    (void)menu.KeyPressed(Key::Escape, scene, true, settings);

                    settings.Open(SettingsScreen::Tab::Graphics, CaptureModes(), kCaptureDesktop);
                    PrepareEdit(settings, themes[t]);
                    captureScreen(scene, &themes[t], drawMenu, false);
                    save("pause-settings", t);
                    settings.Close();
                }
                captureScreen(scene, nullptr, {}, false);
                (void)menu.KeyPressed(Key::Escape, scene, true, settings);
                EXPECT_FALSE(menu.IsPaused());
            }

            // Every screen drew over its scene, and each theme drew it differently.
            for (const auto& capture : captures)
            {
                const auto& baseline = capture.Screen.starts_with("pause") ? gameBaseline : shellBaseline;
                const u64 drawn = DifferingPixels(capture.Pixels, baseline);
                std::cout << "[KestrelMenu] " << capture.Screen << " theme " << capture.Theme << " differs from its scene in " << drawn << " pixels\n";
                EXPECT_GT(drawn, 100'000u) << capture.Screen << " in theme " << capture.Theme << " drew nothing over its scene";
            }
            const auto find = [&](const std::string& screen, const sizet theme) -> const std::vector<u8>&
            {
                for (const auto& capture : captures)
                {
                    if (capture.Screen == screen && capture.Theme == theme)
                        return capture.Pixels;
                }
                static const std::vector<u8> none;
                ADD_FAILURE() << "no capture of " << screen;
                return none;
            };
            for (const auto& capture : captures)
            {
                if (capture.Theme != 0)
                    continue;
                for (sizet other = 1; other < themes.size(); ++other)
                {
                    const u64 differ = DifferingPixels(capture.Pixels, find(capture.Screen, other));
                    EXPECT_GT(differ, 50'000u) << capture.Screen << ": theme 0 and theme " << other << " look the same";
                }
            }

            // A light theme's Credits card is lighter than a dark one's.
            // The card is centred; sample its middle band below the title.
            std::vector<f64> card(themes.size());
            for (sizet t = 0; t < themes.size(); ++t)
            {
                card[t] = MeanLuminance(find("credits", t), 760, 380, 1160, 700);
                std::cout << "[KestrelMenu] credits card luminance " << themes[t].Key << ": " << card[t] << '\n';
            }
            for (sizet t = 0; t < themes.size(); ++t)
            {
                for (sizet o = 0; o < themes.size(); ++o)
                {
                    if (themes[t].IsLight && !themes[o].IsLight)
                        EXPECT_GT(card[t], card[o] + 40.0) << themes[t].Key << " is a light theme, " << themes[o].Key << " a dark one";
                }
            }

            // The pause menu lays its theme's shade over the paused game: outside the card (the left
            // edge) the frame is the game blended with the shade at its alpha, nothing more or less.
            const f64 gameEdge = MeanLuminance(gameBaseline, 0, 0, 300, kCaptureHeight);
            EXPECT_GT(gameEdge, 20.0) << "the game behind the pause menu is too dark to show a dim";
            for (sizet t = 0; t < themes.size(); ++t)
            {
                const glm::vec4 shade = Menu::DimShade(themes[t]);
                const f64 shadeLuma = 255.0 * (0.2126 * shade.r + 0.7152 * shade.g + 0.0722 * shade.b);
                const f64 predicted = gameEdge * (1.0 - shade.a) + shadeLuma * shade.a;
                const f64 pausedEdge = MeanLuminance(find("pause", t), 0, 0, 300, kCaptureHeight);
                std::cout << "[KestrelMenu] pause edge luminance theme " << t << ": " << pausedEdge << " (game " << gameEdge
                          << ", predicted " << predicted << ")\n";
                EXPECT_NEAR(pausedEdge, predicted, 2.0) << "the pause menu's shade is not the theme's";
                // How far a shade dims depends on the theme: Alpine Enamel's light one darkens this frame by 1.9,
                // measured (1.95 predicted), a dark one by 16.8. So the bar is half of what this theme's shade
                // should do; an undimmed frame is above it.
                EXPECT_LT(predicted, gameEdge - 1.0) << "the theme's shade is too weak here for the frame to show a dim";
                EXPECT_LT(pausedEdge, 0.5 * (gameEdge + predicted)) << "the pause menu did not dim the game";
            }
#else
            GTEST_SKIP() << "C# scripting disabled in this build";
#endif
        }
    } // namespace
} // namespace Kestrel::Tests
#endif
