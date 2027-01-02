// OLO_TEST_LAYER: L6

// Headless 1920x1080 visual evidence capture for all three KESTREL UI themes (#2071).
// Run in its own process with OLO_KESTREL_THEME_VISUAL=gl or OLO_KESTREL_THEME_VISUAL=vulkan.
// OLO_KESTREL_THEME_4K=1 writes them at 3840x2160 instead (a "_4K" in the name).
// OLO_KESTREL_THEME_ARRIVAL=1 stops after the pictures of a first lift being planned (#2209); "snow" takes them in
// midwinter (a "_Snow" in the name); "play" takes the panels on a sunny day with snow and guests;
// "hut" a hut's panel at lunch on such a day and the list of problems when it is full (#2318);
// "hours" a piste's opening hours at 100, 200 and 300 % text and after it closed (#2294).
// OLO_KESTREL_THEME_GOALS=1 takes only the first view of a new game on 1 November and its goals (#2285);
// "brief" those that show most, in two themes.
// OLO_KESTREL_THEME_HIDDEN=1 takes only pictures before, while and after everything over the mountain is hidden (#2347),
// KestrelHidden_<Backend>_<Theme>_<Stage>_<Before|Hidden|After>.png, and compares them.
// OLO_KESTREL_THEME_PROBLEMS=1 takes only the pictures of what does not work, in two themes (#2177).
// OLO_KESTREL_THEME_NAMES=1 takes only the panels of a lift, a piste and a building while their name is typed and
// afterwards (#2286).
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/: fifteen stages per theme
// (the normal view, the list of problems, the mockup view with the Build menu and a testing lift, Research with an overlay
// legend, the resort's panel, the feed with events, the same with a tool's line, the snow depth map, the Advance dialog and a night shift, then, twelve days
// into the business, the three finance tabs, an open restaurant's panel, #1866, and the rating panel, #1860), so
// every HUD panel is captured
// and the build menu, lift, problems, research and results again at 200 and 300 % UI text (#2097)
// (the pause menu is the app shell's: KestrelMenuVisualEvidenceTest, #1759) in Glacier Instrument, Alpine Enamel and Timber & Brass. Asserts
// the themes differ measurably and the top bar's polarity on KestrelStart.olo.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteHours.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Playtest/HiddenInterface.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u32 kWidth = kCaptureWidth;
        constexpr u32 kHeight = kCaptureHeight;
        // The metrics below read 1080p frames; the 4K run only writes pictures.
        [[nodiscard]] u32 CaptureScale()
        {
            const auto large = Env::Get("OLO_KESTREL_THEME_4K");
            return large && *large == "1" ? 2u : 1u;
        }

        struct FrameMetrics
        {
            u64 DifferingPixels = 0;
            u8 MaxChannelDelta = 0;
        };

        FrameMetrics DiffFrames(const std::vector<u8>& a, const std::vector<u8>& b)
        {
            FrameMetrics metrics;
            if (a.size() != b.size())
                return metrics;
            for (sizet i = 0; i + 3 < a.size(); i += 4)
            {
                const u8 dr = static_cast<u8>(std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
                const u8 dg = static_cast<u8>(std::abs(static_cast<int>(a[i + 1]) - static_cast<int>(b[i + 1])));
                const u8 db = static_cast<u8>(std::abs(static_cast<int>(a[i + 2]) - static_cast<int>(b[i + 2])));
                const u8 m = std::max({ dr, dg, db });
                if (m > 2)
                {
                    ++metrics.DifferingPixels;
                    metrics.MaxChannelDelta = std::max(metrics.MaxChannelDelta, m);
                }
            }
            return metrics;
        }

        // Mean luminance inside a widget at 1920x1080: the top bar, or the funds plate in a theme that
        // puts each readout on its own. Proves Alpine Enamel is genuinely light and Glacier/Timber dark.
        f64 MeanLuminance(const std::vector<u8>& pixels, const UIResolvedRectComponent& rect)
        {
            f64 sum = 0.0;
            u64 count = 0;
            const auto x0 = static_cast<u32>(std::clamp(rect.m_Position.x + 8.0f, 0.0f, kWidth - 1.0f)), y0 = static_cast<u32>(std::clamp(rect.m_Position.y + 8.0f, 0.0f, kHeight - 1.0f));
            const auto x1 = static_cast<u32>(std::clamp(rect.m_Position.x + rect.m_Size.x - 8.0f, 0.0f, kWidth - 1.0f)), y1 = static_cast<u32>(std::clamp(rect.m_Position.y + rect.m_Size.y - 8.0f, 0.0f, kHeight - 1.0f));
            for (u32 y = y0; y < y1; ++y)
            {
                for (u32 x = x0; x < x1; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * kWidth + x) * 4;
                    sum += 0.2126 * pixels[idx] + 0.7152 * pixels[idx + 1] + 0.0722 * pixels[idx + 2];
                    ++count;
                }
            }
            return count > 0 ? sum / static_cast<f64>(count) : 0.0;
        }

        // Max luminance contrast between a tool's line and its card at 1920x1080: pins text drawing on top of
        // its panel rather than a draw order painting the panel over it. The card's corner is the ground.
        f64 MaxToolLineContrast(const std::vector<u8>& pixels, const UIResolvedRectComponent& card, const UIResolvedRectComponent& line)
        {
            const auto luminance = [&](f32 x, f32 y)
            {
                const auto px = static_cast<sizet>(std::clamp(x, 0.0f, kWidth - 1.0f)), py = static_cast<sizet>(std::clamp(y, 0.0f, kHeight - 1.0f));
                const sizet i = (py * kWidth + px) * 4;
                return 0.2126 * pixels[i] + 0.7152 * pixels[i + 1] + 0.0722 * pixels[i + 2];
            };
            const f64 ground = luminance(card.m_Position.x + 8.0f, card.m_Position.y + card.m_Size.y * 0.5f);
            f64 most = 0.0;
            for (f32 y = line.m_Position.y; y < line.m_Position.y + line.m_Size.y; y += 1.0f)
                for (f32 x = line.m_Position.x; x < line.m_Position.x + line.m_Size.x; x += 1.0f)
                    most = std::max(most, std::abs(luminance(x, y) - ground));
            return most;
        }

        TEST(KestrelUiThemeVisualEvidence, CapturesEverySwappableThemeAt1080p)
        {
#if OLO_ENABLE_CSHARP_SCRIPTING
            const auto mode = Env::Get("OLO_KESTREL_THEME_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_THEME_VISUAL=gl or vulkan to capture 1920x1080 UI theme screenshots";

            const bool vulkan = (*mode == "vulkan" || *mode == "Vulkan");
            const std::string backendName = vulkan ? "Vulkan" : "OpenGL";
            const u32 scale = CaptureScale(), width = kWidth * scale, height = kHeight * scale;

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
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL UI theme capture"));

            ASSERT_NE(Project::GetActive(), nullptr) << "KestrelTestMain must have Kestrel.oloproj mounted";
            ASSERT_TRUE(std::filesystem::is_regular_file("Resources/Scripts/OloEngine-ScriptCore.dll"));
            const std::filesystem::path kestrelDll = "KestrelProject/Assets/Scripts/Binaries/Kestrel-Scripting.dll";
            ASSERT_TRUE(std::filesystem::is_regular_file(kestrelDll)) << "build OloProjectScripts first";
            ASSERT_TRUE(StartScriptRuntimeOnce());

            auto scene = Scene::Create();
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
            scene->SetIs3DModeEnabled(true);
            scene->SetRenderingEnabled(false);
            scene->OnViewportResize(width, height);
            Renderer3D::OnWindowResize(width, height);
            scene->PinGameContent();
            // What the pictures of names show costs more than a new game has, and so do the tow, the piste and the restaurant of
            // the run without an option (#2293).
            const bool namesOnly = Env::Get("OLO_KESTREL_THEME_NAMES") == "1";
            const bool buildingsOnly = Env::Get("OLO_KESTREL_THEME_BUILDINGS") == "1";
            const bool anyOption = std::ranges::any_of(std::array{ "ARRIVAL", "BUILDINGS", "GOALS", "GUEST_NUMBERS", "HIDDEN", "PROBLEMS" }, [](const char* option)
                                                       { const auto set = Env::Get(std::string("OLO_KESTREL_THEME_") + option); return set && !set->empty(); });
            if (namesOnly || buildingsOnly || !anyOption)
            {
                for (const auto entity : scene->GetAllEntitiesWith<KestrelConstructionComponent>())
                    Entity{ entity, scene.Raw() }.GetComponent<KestrelConstructionComponent>().OpeningCapital = 100'000;
            }
            const auto arrival = Env::Get("OLO_KESTREL_THEME_ARRIVAL");
            // "play": the panels as a player sees them, on a sunny winter day with guests on an open piste.
            // "season": the same day with the page of the season's end alone (#2179).
            const bool hutOnly = arrival == "hut", seasonOnly = arrival == "season", hoursOnly = arrival == "hours", inPlay = arrival == "play" || hutOnly || seasonOnly || hoursOnly, onSnow = arrival == "snow" || inPlay;
            const auto goalsMode = Env::Get("OLO_KESTREL_THEME_GOALS");
            const bool goalsBrief = goalsMode == "brief", goalsOnly = goalsBrief || goalsMode == "1";
            scene->PrepareNewGameWorld(onSnow ? GameNewWorldParams{ .Seed = std::nullopt, .Data = World::MidwinterStart() } : goalsOnly ? GameNewWorldParams{}
                                                                                                                                        : BareJanuary());
            scene->OnRuntimeStart();
            // A fatal assertion returns early: stop Play while the scene and the device are alive, so
            // the shared script runtime lets go of this scene before it is destroyed.
            struct StopRuntimeOnExit
            {
                Ref<Scene>& Target;
                ~StopRuntimeOnExit()
                {
                    if (Target)
                        Target->OnRuntimeStop();
                }
            } stopRuntime{ scene };

            // Advance to morning and place the real First Descent rope tow ("Valley lift")
            // + start a test run so the Lift Panel, HUD Bar, and Build Menu show real playtest data.
            if (auto* clock = Clock::Find(*scene))
            {
                clock->StepBudgetMicroseconds = 0;
                clock->State.Now = FirstDescent::kMorning;
                clock->Pacing.Speed = 1;
            }
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });

            ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
            MonoMethod* prepareStage = themeChecks.GetMethod("PrepareVisualStage", 3);
            ASSERT_NE(prepareStage, nullptr);
            MonoMethod* assertStageReady = themeChecks.GetMethod("AssertVisualStageReady", 1);
            ASSERT_NE(assertStageReady, nullptr);

            const std::filesystem::path outDir = editorRoot / "assets" / "tests" / "visual";
            struct ThemeCase
            {
                i32 Id;
                const char* Name;
            };
            constexpr std::array<ThemeCase, 4> kThemes = { {
                { 0, "GlacierInstrument" },
                { 1, "AlpineEnamel" },
                { 2, "TimberAndBrass" },
                { 3, "MapAndNotebook" },
            } };

            struct StageCase
            {
                i32 Id;
                const char* Name;
            };
            // The pause menu is the app shell's (#1759): KestrelMenuVisualEvidenceTest captures it.
            constexpr std::array<StageCase, 23> kStages = { {
                { 14, "Normal" },
                { 15, "Events" },
                { 16, "EventsAndTool" },
                { 24, "HungryAndCold" },
                { 17, "SnowDepth" },
                { 0, "BuildAndLift" },
                { 13, "Problems" },
                { 1, "ResearchAndLegend" },
                { 2, "Resort" },
                { 3, "AdvanceDialog" },
                { 27, "SeasonEnd" },
                { 4, "PisteToday" },
                { 26, "PisteFacts" },
                { 30, "GoalsLift" },
                { 31, "GoalsLiftAndPiste" },
                { 32, "GoalsTicketOffice" },
                { 33, "GoalsSeason" },
                { 34, "GoalsFolded" },
                { 35, "GoalsEventsAndTool" },
                { 36, "GoalsAndBuildMenu" },
                { 37, "GoalsAndLift" },
                { 38, "GoalsAndProblems" },
                { 39, "GoalsFood" },
            } };
            // These need days to show (#1866).
            constexpr std::array<StageCase, 5> kBusinessStages = { {
                { 5, "FinanceResults" },
                { 6, "FinancePrices" },
                { 7, "FinanceLoans" },
                { 8, "RestaurantPanel" },
                { 18, "Rating" },
            } };

            std::array<std::vector<u8>, 4> captures;
            std::array<f64, 4> hudLuminance{};
            std::array<f64, 4> toolLineContrast{};

            // Puts the HUD in a stage under a theme and reads the frame a player would see.
            const auto capture = [&](const ThemeCase& themeCase, const StageCase& stage, u64 idArg, f32 textScale = 1.0f, const std::function<void()>& then = {}) -> std::vector<u8>
            {
                auto accessibility = Accessibility::Get();
                accessibility.UITextScale = textScale;
                Accessibility::Set(accessibility);
                i32 themeArg = themeCase.Id;
                i32 stageArg = stage.Id;
                void* args[3] = { &idArg, &themeArg, &stageArg };
                bool threw = false;
                (void)themeChecks.InvokeMethod(nullptr, prepareStage, args, &threw);
                EXPECT_FALSE(threw) << "PrepareVisualStage threw for " << themeCase.Name << " " << stage.Name;

                for (int frame = 0; frame < 5; ++frame)
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });

                {
                    void* readyArgs[1] = { &stageArg };
                    bool readyThrew = false;
                    (void)themeChecks.InvokeMethod(nullptr, assertStageReady, readyArgs, &readyThrew);
                    EXPECT_FALSE(readyThrew) << "panel state diverged for " << themeCase.Name << " " << stage.Name;
                }

                if (then)
                    then();

                scene->SetRenderingEnabled(true);
                for (int warmup = 0; warmup < (inPlay ? 90 : onSnow ? 30
                                                                    : 2);
                     ++warmup)
                {
                    device.Frame([&]()
                                 {
                                     // The running game does this for every frame: the snow comes from the simulation.
                                     if (inPlay)
                                         GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                                     if (onSnow)
                                         WinterLook::Present(*scene, 1.0f / 60.0f);
                                     scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                scene->SetRenderingEnabled(false);

                const std::filesystem::path pngPath =
                    outDir / ("KestrelUiTheme_" + backendName + "_" + themeCase.Name + "_" + stage.Name +
                              (textScale > 1.0f ? "_Text" + std::to_string(static_cast<int>(textScale * 100.0f)) : "") + (scale > 1 ? "_4K" : "") + (onSnow ? "_Snow" : "") + ".png");
                std::vector<u8> pixels = CaptureUIComposite(pngPath, kCaptureWidth * scale, kCaptureHeight * scale);
                EXPECT_EQ(pixels.size(), static_cast<sizet>(width) * height * 4);
                std::cout << "[KestrelUiTheme] " << backendName << " " << themeCase.Name << " " << stage.Name
                          << " path=" << pngPath.string() << '\n';
                return pixels;
            };

            if (goalsOnly) // the game's own goals
            {
                for (const ThemeCase& themeCase : kThemes)
                    if (!goalsBrief || themeCase.Id == 1)
                        (void)capture(themeCase, { 14, "NewGame" }, 0);
            }
            const bool problemsOnly = Env::Get("OLO_KESTREL_THEME_PROBLEMS") == "1";
            const bool noticesOnly = Env::Get("OLO_KESTREL_THEME_NOTICES") == "1";
            // Before anything stands: the first lift is planned 200 m from where guests arrive (#2209).
            for (const ThemeCase& themeCase : noticesOnly || problemsOnly || namesOnly || buildingsOnly || goalsOnly || inPlay ? std::span<const ThemeCase>{} : std::span<const ThemeCase>(kThemes))
                for (const f32 textScale : { 1.0f, 2.0f })
                    for (const StageCase& stage : { StageCase{ 21, "FirstLift" }, StageCase{ 22, "FirstLiftPrice" }, StageCase{ 23, "FirstLiftElsewhere" } })
                        (void)capture(themeCase, stage, 0, textScale);
            ASSERT_FALSE(::testing::Test::HasFailure());
            if (arrival && !inPlay)
                return;

            const auto towCmd = FirstDescent::Tow(*scene);
            const auto towReceipt = scene->GetGameState().Commands.Submit(*scene, LiftTool::kBuildCommand, towCmd);
            ASSERT_TRUE(towReceipt.Accepted) << towReceipt.Reason;
            for (int i = 0; i < 4; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });

            u64 liftId = 0;
            if (const auto* site = Construction::Find(*scene); site && !site->Records.IsEmpty())
                liftId = site->Records[0].Id;
            ASSERT_NE(liftId, 0u) << "expected constructed Valley lift record";

            // Start a test run on the lift so the lift panel shows active Testing state.
            const Construction::ObjectCommand testCmd{ liftId };
            (void)scene->GetGameState().Commands.Submit(*scene, Construction::kTest, testCmd);
            for (int i = 0; i < 4; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });

            if (noticesOnly)
            {
                // Messages panel (Events) with Clear all & per-row dismiss across all 4 themes at 100% and 200% text.
                for (const ThemeCase& themeCase : kThemes)
                {
                    (void)capture(themeCase, { 15, "Events" }, liftId, 1.0f);
                    (void)capture(themeCase, { 15, "Events" }, liftId, 2.0f);
                }
                // Lift panel with test progress bar at ~50%, both running (Watch) and paused.
                if (auto* clock = Clock::Find(*scene))
                {
                    clock->Pacing.Speed = Clock::kWatchSpeed;
                    clock->Pacing.OwedMicroseconds = 30'000'000ull; // halfway through 60 s test
                }
                (void)capture(kThemes[0], { 0, "LiftTestHalfRunning" }, liftId, 1.0f);
                (void)capture(kThemes[1], { 0, "LiftTestHalfRunning" }, liftId, 1.0f);
                if (auto* clock = Clock::Find(*scene))
                {
                    clock->Pacing.Speed = 0; // paused, keeping OwedMicroseconds
                    clock->Pacing.OwedMicroseconds = 30'000'000ull;
                }
                (void)capture(kThemes[0], { 0, "LiftTestHalfPaused" }, liftId, 1.0f);
                (void)capture(kThemes[1], { 0, "LiftTestHalfPaused" }, liftId, 1.0f);
                Accessibility::Reset();
                return;
            }

            const auto built = LiftTool::FindBuilt(*scene, liftId);
            ASSERT_TRUE(built);
            const auto trail = FirstDescent::Run(*scene, *built);
            const auto placed = scene->GetGameState().Commands.Submit(*scene, PisteNetwork::kBuildTrail, trail);
            ASSERT_TRUE(placed.Accepted) << placed.Reason;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_EQ(scene->GetGameState().Commands.GetOutcome(placed.Id).Status, GameCommandStatus::Applied);
            const auto pisteId = Construction::Find(*scene)->Records.Last().Id;

            const auto open = scene->GetGameState().Commands.Submit(*scene, Construction::kOpen, Construction::ObjectCommand{ pisteId });
            ASSERT_TRUE(open.Accepted) << open.Reason;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            ASSERT_EQ(scene->GetGameState().Commands.GetOutcome(open.Id).Status, GameCommandStatus::Applied);

            if (inPlay)
            {
                World::OpenResort(*scene);
                const auto submit = [&](std::string_view name, const auto& command)
                {
                    const auto receipt = scene->GetGameState().Commands.Submit(*scene, name, command);
                    ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
                    for (int frame = 0; frame < 2; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                };
                const auto advanceTo = [&](u64 target)
                {
                    submit(Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
                    for (int frame = 0; frame < 20'000 && Clock::Now(*scene) < target; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    ASSERT_EQ(Clock::Now(*scene), target);
                };
                ASSERT_NO_FATAL_FAILURE(advanceTo((Clock::Now(*scene) / 60 + 1) * 60 + Construction::Find(*scene)->TestDurationSeconds));
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kOpen, Construction::ObjectCommand{ liftId }));
                // What the guest numbers say (#2293): everybody knows the resort, so its only lift holds everything up.
                const bool guestNumbers = Env::Get("OLO_KESTREL_THEME_GUEST_NUMBERS") == "1";
                if (guestNumbers)
                    Economy::Ensure(*scene).KnownBasisPoints = 10'000;
                u64 hut = 0;
                if (hutOnly)
                {
                    ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene, "kestrel.building.hut")));
                    hut = Construction::Find(*scene)->Records.Last().Id;
                    ASSERT_NO_FATAL_FAILURE(submit(Construction::kOpen, Construction::ObjectCommand{ hut }));
                }
                // The first day at half past eleven with a clear sky and guests on the snow, after a week that filled the rating.
                const auto skiers = [&]
                {
                    const auto* guests = Guests::Find(*scene);
                    return guests ? guests->ArrivedToday : u64{ 0 };
                };
                bool sunny = false;
                for (u64 day = 7; day < 45 && !sunny; ++day)
                {
                    ASSERT_NO_FATAL_FAILURE(advanceTo(day * kSecondsPerDay + 11 * 3'600 + 1'800));
                    const auto weather = Weather::Sample(*scene, { 0.0f, 800.0f, 0.0f });
                    ASSERT_TRUE(weather);
                    sunny = weather->CloudFraction < 0.25f && weather->PrecipitationMm < 0.01f && skiers() > 50 &&
                            (!guestNumbers || Economy::Find(*scene)->Ahead.BottleneckLift != 0);
                }
                ASSERT_TRUE(sunny) << "no clear day with guests in the winter";
                std::cout << "[KestrelUiTheme] in play on day " << Clock::Now(*scene) / kSecondsPerDay << " with " << skiers() << " guests\n";
                if (guestNumbers)
                {
                    for (const ThemeCase& themeCase : kThemes)
                        for (const StageCase& stage : { StageCase{ 2, "ResortForecast" }, StageCase{ 8, "LiftHoldsUp" }, StageCase{ 13, "ProblemsHoldsUp" } })
                            (void)capture(themeCase, stage, liftId);
                    // In the evening nobody waits, and the list still names it.
                    ASSERT_NO_FATAL_FAILURE(advanceTo(Clock::Now(*scene) / kSecondsPerDay * kSecondsPerDay + 20 * 3'600));
                    for (int frame = 0; frame < 70; ++frame) // the HUD reads the list about once a second
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    for (const ThemeCase& themeCase : kThemes)
                        (void)capture(themeCase, { 13, "ProblemsHoldsUpEvening" }, liftId);
                    return;
                }
                if (hutOnly)
                {
                    ASSERT_NO_FATAL_FAILURE(advanceTo(Clock::Now(*scene) + 3'600));
                    const auto seats = Guests::SeatingOf(*scene, hut);
                    ASSERT_TRUE(seats);
                    std::cout << "[KestrelUiTheme] the hut: " << seats->InsideTaken << " inside, " << seats->TerraceTaken << " outside, terrace " << static_cast<u32>(seats->Outdoors) << '\n';
                    EXPECT_GT(seats->InsideTaken + seats->TerraceTaken, 0u) << "nobody has lunch";
                    for (const ThemeCase& themeCase : kThemes)
                        (void)capture(themeCase, { 8, "Hut" }, hut);
                    // Staged: a day on which many found it full.
                    auto& places = Guests::Ensure(*scene).FoodPlaces;
                    const auto place = std::ranges::find(places, hut, &Guests::FoodPlace::Building);
                    ASSERT_NE(place, places.end());
                    place->Missed = 23;
                    place->AtNoon = 20;
                    for (int frame = 0; frame < 70; ++frame) // the HUD reads the list about once a second
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    for (const ThemeCase& themeCase : kThemes)
                        for (const StageCase& stage : { StageCase{ 8, "HutFull" }, StageCase{ 13, "HutFullProblems" } })
                            (void)capture(themeCase, stage, hut);
                    return;
                }
                if (hoursOnly)
                {
                    (void)capture(kThemes[1], { 4, "HoursOfTheLifts" }, pisteId);
                    ASSERT_NO_FATAL_FAILURE(submit(PisteHours::kSetCommand, PisteHours::SetCommand{ pisteId, 9 * 60, 17 * 60 + 30 }));
                    for (const ThemeCase& themeCase : kThemes)
                        for (const f32 textScale : { 1.0f, 2.0f, 3.0f })
                            (void)capture(themeCase, { 4, "HoursTooLong" }, pisteId, textScale);
                    ASSERT_NO_FATAL_FAILURE(submit(PisteHours::kSetCommand, PisteHours::SetCommand{ pisteId, PisteHours::kFollowsLifts, 11 * 60 }));
                    for (int frame = 0; frame < 70; ++frame) // the HUD reads the state about once a second
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    (void)capture(kThemes[1], { 4, "HoursOver" }, pisteId);
                    return;
                }
                if (seasonOnly)
                {
                    for (const ThemeCase& themeCase : kThemes)
                    {
                        (void)capture(themeCase, { 27, "SeasonEnd" }, liftId);
                        (void)capture(themeCase, { 28, "SeasonEndPoor" }, liftId);
                        (void)capture(themeCase, { 28, "SeasonEndPoor" }, liftId, 2.0f);
                    }
                    return;
                }
                for (const ThemeCase& themeCase : kThemes)
                {
                    // The camera of stage 20 stays: it looks at the lift from the opening distance.
                    (void)capture(themeCase, { 20, "LiftInPlay" }, liftId);
                    for (const StageCase& stage : { StageCase{ 4, "PisteToday" }, StageCase{ 26, "PisteFacts" }, StageCase{ 15, "Events" }, StageCase{ 3, "AdvanceDialog" },
                                                    StageCase{ 1, "ResearchAndLegend" }, StageCase{ 5, "FinanceResults" }, StageCase{ 18, "Rating" } })
                        (void)capture(themeCase, stage, stage.Id == 4 || stage.Id == 26 ? pisteId : liftId);
                }
                return;
            }

            // Everything over the mountain hidden (#2347): what is left has no trace of the look, the panels, the map
            // overlay or the tool, so all of these pictures are the same one.
            if (Env::Get("OLO_KESTREL_THEME_HIDDEN") == "1")
            {
                ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }).Accepted);
                const auto differs = [](const std::vector<u8>& a, const std::vector<u8>& b)
                {
                    if (a.empty() || a.size() != b.size())
                        return 1.0;
                    u64 count = 0;
                    for (sizet pixel = 0; pixel < a.size(); pixel += 4)
                    {
                        int most = 0;
                        for (sizet c = 0; c < 3; ++c)
                            most = std::max(most, std::abs(static_cast<int>(a[pixel + c]) - static_cast<int>(b[pixel + c])));
                        count += most > 12 ? 1u : 0u;
                    }
                    return static_cast<f64>(count) / (static_cast<f64>(a.size()) / 4.0);
                };
                const auto shoot = [&](const std::string& name)
                {
                    scene->SetRenderingEnabled(true);
                    for (int warmup = 0; warmup < 30; ++warmup)
                        device.Frame([&]()
                                     { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                    scene->SetRenderingEnabled(false);
                    return CaptureUIComposite(outDir / ("KestrelHidden_" + backendName + "_" + name + ".png"), width, height);
                };
                // Fog, exposure and the sun come to rest first: until then every picture is another one.
                {
                    auto last = shoot("Settling");
                    u32 still = 0;
                    for (u32 i = 0; i < 40 && still < 2; ++i)
                    {
                        auto next = shoot("Settling");
                        still = differs(last, next) < 0.0005 ? still + 1 : 0;
                        last = std::move(next);
                    }
                    ASSERT_EQ(still, 2u) << "the view never came to rest";
                }
                std::vector<u8> world;
                for (const ThemeCase& themeCase : kThemes)
                {
                    for (const StageCase& stage : { StageCase{ 0, "BuildAndLift" }, StageCase{ 16, "EventsAndTool" }, StageCase{ 17, "SnowDepth" }, StageCase{ 13, "Problems" },
                                                    StageCase{ 1, "ResearchAndLegend" }, StageCase{ 2, "Resort" }, StageCase{ 3, "AdvanceDialog" }, StageCase{ 36, "GoalsAndBuildMenu" } })
                    {
                        // Each look with the four that show most, the first look with every panel.
                        if (themeCase.Id != 0 && (stage.Id < 4 ? stage.Id != 0 : stage.Id == 36))
                            continue;
                        (void)capture(themeCase, stage, liftId);
                        const std::string name = std::string(themeCase.Name) + "_" + stage.Name;
                        const auto before = shoot(name + "_Before");
                        HiddenInterface hidden;
                        ASSERT_TRUE(hidden.Hide(*scene));
                        const auto bare = shoot(name + "_Hidden");
                        hidden.Show();
                        const auto after = shoot(name + "_After");
                        if (world.empty())
                            world = bare;
                        const f64 gone = differs(before, bare), left = differs(world, bare), back = differs(before, after);
                        std::cout << std::format("[KestrelHidden] {} {}: hiding changes {:.2f} %, against the first hidden picture {:.3f} %, back again {:.3f} % of the pixels\n",
                                                 backendName, name, 100.0 * gone, 100.0 * left, 100.0 * back);
                        EXPECT_GT(gone, 0.05) << name;
                        EXPECT_LT(left, 0.002) << name << " leaves something over the mountain";
                        EXPECT_LT(back, 0.002) << name << " is not what it was";
                    }
                }
                return;
            }

            if (goalsOnly)
            {
                // Every step in the default look, and the two that need the most room in each.
                for (const ThemeCase& themeCase : kThemes)
                {
                    for (const StageCase& stage : kStages)
                    {
                        const bool widest = stage.Id == 31 || stage.Id == 37;
                        if (goalsBrief)
                        {
                            if (widest && (themeCase.Id == 1 || themeCase.Id == 2))
                                (void)capture(themeCase, stage, liftId);
                            continue;
                        }
                        if (stage.Id >= 30 && (themeCase.Id == 1 || widest))
                            (void)capture(themeCase, stage, liftId);
                        if (widest)
                            (void)capture(themeCase, stage, liftId, 2.0f);
                    }
                }
                return;
            }

            if (buildingsOnly)
            {
                const auto submit = [&](std::string_view name, const auto& command)
                {
                    const auto receipt = scene->GetGameState().Commands.Submit(*scene, name, command);
                    ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
                    for (int frame = 0; frame < 2; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
                    ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
                };
                // Pause the clock so the lift's active test waits for the clock and shows "Start the clock" (#2287).
                ASSERT_NO_FATAL_FAILURE(submit(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
                const auto schoolCost = GameModuleHost::GetActiveContent()->Database->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
                ASSERT_NO_FATAL_FAILURE(submit(Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), schoolCost }));
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene, "kestrel.building.ticket_office")));
                const u64 officeId = Construction::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene, "kestrel.building.restaurant")));
                const u64 restaurantId = Construction::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene, SkiSchool::kBuilding)));
                const u64 schoolId = Construction::Find(*scene)->Records.Last().Id;

                struct BuildingPanelCase
                {
                    const char* Name;
                    u64 Id;
                };
                const std::array<BuildingPanelCase, 4> cases{ {
                    { "ClosedTicketOffice", officeId },
                    { "ClosedRestaurant", restaurantId },
                    { "ClosedSkiSchool", schoolId },
                    { "PausedLiftTest", liftId },
                } };
                for (const ThemeCase& themeCase : kThemes)
                {
                    for (const f32 textScale : { 1.0f, 2.0f })
                    {
                        for (const BuildingPanelCase& item : cases)
                            (void)capture(themeCase, { 8, item.Name }, item.Id, textScale);
                    }
                }
                Accessibility::Reset();
                return;
            }

            if (namesOnly)
            {
                const auto placedKitchen = scene->GetGameState().Commands.Submit(*scene, Construction::kPlace, FirstDescent::Restaurant(*scene));
                ASSERT_TRUE(placedKitchen.Accepted) << placedKitchen.Reason;
                const auto frames = [&](int count)
                {
                    for (int i = 0; i < count; ++i)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                };
                frames(2);
                struct Named
                {
                    const char* Thing;
                    u64 Id;
                    i32 Stage;
                    std::u32string_view Name;
                };
                const std::array<Named, 3> named{ { { "Lift", liftId, 8, U"Übungslift Süd" },
                                                    { "Piste", pisteId, 4, U"Großglockner Westgipfel Nordbahn" },
                                                    { "Building", Construction::Find(*scene)->Records.Last().Id, 8, U"Zur schönen Aussicht" } } };
                const auto press = [&](KeyCode key)
                {
                    Input::OnKeyAction(key, true);
                    Input::OnKeyAction(key, false);
                    frames(4);
                };
                for (const ThemeCase& themeCase : kThemes)
                {
                    for (const Named& one : named)
                    {
                        for (const f32 textScale : { 1.0f, 2.0f })
                        {
                            const std::string typing = std::string("Name") + one.Thing + "Typing", done = std::string("Name") + one.Thing + "Done";
                            (void)capture(themeCase, { one.Stage, typing.c_str() }, one.Id, textScale, [&]
                                          {
                                              auto& button = scene->FindEntityByName("Lift Rename").GetComponent<UIButtonComponent>();
                                              for (const auto state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
                                              {
                                                  button.m_State = state;
                                                  frames(1);
                                              }
                                              for (const char32_t letter : one.Name)
                                                  Input::OnCharTyped(static_cast<u32>(letter));
                                              frames(4);
                                              EXPECT_TRUE(scene->FindEntityByName("Lift Title").GetComponent<UITextComponent>().m_Text.ends_with('_')) << "the field takes what is typed"; });
                            (void)capture(themeCase, { one.Stage, done.c_str() }, one.Id, textScale, [&]
                                          { press(Key::Enter); });
                            EXPECT_FALSE(scene->FindEntityByName("Lift Title").GetComponent<UITextComponent>().m_Text.ends_with('_'));
                        }
                    }
                }
                Accessibility::Reset();
                return;
            }

            for (sizet i = 0; i < kThemes.size() && !problemsOnly; ++i)
            {
                for (const StageCase& stage : kStages)
                {
                    std::vector<u8> pixels = capture(kThemes[i], stage, stage.Id == 4 || stage.Id == 26 ? pisteId : liftId);
                    ASSERT_FALSE(::testing::Test::HasFailure());
                    if (stage.Id == 16 && scale == 1)
                        toolLineContrast[i] = MaxToolLineContrast(pixels, scene->FindEntityByName("Build Readout").GetComponent<UIResolvedRectComponent>(),
                                                                  scene->FindEntityByName("Build Status").GetComponent<UIResolvedRectComponent>());
                    if (stage.Id != 0 || scale > 1)
                        continue;
                    captures[i] = std::move(pixels);
                    const char* readout = kThemes[i].Id == 1 || kThemes[i].Id == 3 ? "HUD Plate 1" : "HUD Bar";
                    hudLuminance[i] = MeanLuminance(captures[i], scene->FindEntityByName(readout).GetComponent<UIResolvedRectComponent>());
                    std::cout << "[KestrelUiTheme] " << backendName << " " << kThemes[i].Name
                              << " hud_bar_lum=" << hudLuminance[i] << " tool_line_contrast=" << toolLineContrast[i] << '\n';
                }
            }

            // Large text (#2097): what grows, wraps and scrolls, in each theme.
            for (const ThemeCase& themeCase : problemsOnly ? std::span<const ThemeCase>{} : std::span<const ThemeCase>(kThemes))
                for (const f32 textScale : { 2.0f, 3.0f })
                    for (const StageCase& stage : { StageCase{ 0, "BuildAndLift" }, StageCase{ 8, "Lift" }, StageCase{ 13, "Problems" }, StageCase{ 1, "ResearchAndLegend" },
                                                    StageCase{ 14, "Normal" }, StageCase{ 16, "EventsAndTool" }, StageCase{ 24, "HungryAndCold" }, StageCase{ 2, "Resort" },
                                                    StageCase{ 3, "AdvanceDialog" }, StageCase{ 4, "PisteToday" }, StageCase{ 26, "PisteFacts" },
                                                    StageCase{ 31, "GoalsLiftAndPiste" }, StageCase{ 36, "GoalsAndBuildMenu" } })
                        (void)capture(themeCase, stage, stage.Id == 4 || stage.Id == 26 ? pisteId : liftId, textScale);
            ASSERT_FALSE(::testing::Test::HasFailure());

            // Twelve days of business with a restaurant opened on the sixth, then the
            // finance tabs, that restaurant's panel and the rating those days earned (#1860).
            {
                (void)Reputation::Ensure(*scene);
                const auto submit = [&](std::string_view name, const auto& command)
                {
                    const auto receipt = scene->GetGameState().Commands.Submit(*scene, name, command);
                    ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
                    for (int frame = 0; frame < 2; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
                    ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << name << ": " << outcome.Reason;
                };
                const auto advanceTo = [&](u64 target)
                {
                    submit(Clock::kAdvanceToCommand, AdvanceToCommand{ target, 0, 0 });
                    for (int frame = 0; frame < 20'000 && Clock::Now(*scene) < target; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                    ASSERT_EQ(Clock::Now(*scene), target);
                };
                const u64 test = Construction::Find(*scene)->TestDurationSeconds;
                ASSERT_NO_FATAL_FAILURE(advanceTo((Clock::Now(*scene) / 60 + 1) * 60 + test));
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kOpen, Construction::ObjectCommand{ liftId }));

                // What does not work (#2177): the tow runs above a piste without snow, then nobody operates it,
                // somebody lies hurt and guests go home hungry.
                if (problemsOnly)
                {
                    const auto said = [&](const StageCase& stage, u64 thing)
                    {
                        // The HUD reads the list about once a second.
                        for (int frame = 0; frame < 70; ++frame)
                            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
                        for (const ThemeCase& themeCase : { kThemes[0], kThemes[1] })
                            for (const f32 textScale : { 1.0f, 2.0f, 3.0f })
                                (void)capture(themeCase, stage, thing, textScale);
                    };
                    // After the morning's opening, so that the lift runs.
                    ASSERT_NO_FATAL_FAILURE(advanceTo(10 * 3'600));
                    said({ 25, "PointerLiftWithoutReturn" }, liftId);
                    said({ 25, "PointerPisteWithoutSnow" }, pisteId);
                    said({ 8, "PisteWithoutSnow" }, pisteId);
                    said({ 13, "NobodyComes" }, liftId);
                    ASSERT_NO_FATAL_FAILURE(submit(Lifts::kSetOperatorLimitCommand, Lifts::SetOperatorLimitCommand{ 0 }));
                    said({ 25, "PointerStoppedLift" }, liftId);
                    said({ 8, "StoppedLift" }, liftId);

                    // The world the labs start has no patrol.
                    auto& patrol = Patrol::Ensure(*scene);
                    const auto* ways = PisteNetwork::Find(*scene);
                    ASSERT_TRUE(ways);
                    const auto corridor = std::ranges::find_if(ways->GetCorridors(), [&](const auto& entry)
                                                               { return entry.second.Edge.ConstructionObject == pisteId; });
                    ASSERT_TRUE(corridor != ways->GetCorridors().end());
                    patrol.Tasks.Add({ .Id = 1, .Subject = 1, .Segment = corridor->first, .ReportedAt = Clock::Now(*scene), .Kind = Patrol::TaskKind::Crash });
                    auto& guests = Guests::Ensure(*scene);
                    guests.ArrivedToday = 350;
                    guests.Day.Complaints[static_cast<sizet>(Guests::Reason::Hunger)] = 60;
                    said({ 13, "MixedProblems" }, liftId);
                    Accessibility::Reset();
                    return;
                }
                ASSERT_NO_FATAL_FAILURE(advanceTo(5 * kSecondsPerDay + FirstDescent::kMorning));
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene)));
                const u64 restaurant = Construction::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kOpen, Construction::ObjectCommand{ restaurant }));
                ASSERT_NO_FATAL_FAILURE(advanceTo(12 * kSecondsPerDay + 14 * 3'600));
                // Five loans: the loans tab at its tallest, with its pager.
                for (const std::string_view product : { "kestrel.loan.mountain_development", "kestrel.loan.mountain_development", "kestrel.loan.bank_credit",
                                                        "kestrel.loan.bank_credit", "kestrel.loan.bank_credit" })
                    ASSERT_NO_FATAL_FAILURE(submit(Economy::kDrawLoanCommand, Economy::DrawLoanCommand{ ContentRef::FromId(product), 500'000 }));
                for (const ThemeCase& themeCase : kThemes)
                    for (const StageCase& stage : kBusinessStages)
                        (void)capture(themeCase, stage, restaurant);
                for (const ThemeCase& themeCase : kThemes)
                    (void)capture(themeCase, kBusinessStages[0], restaurant, 2.0f);
                Accessibility::Reset();
            }

            // Restore default theme before stopping scene.
            {
                u64 idArg = liftId;
                i32 themeArg = 0;
                i32 stageArg = 14; // nothing open
                void* args[3] = { &idArg, &themeArg, &stageArg };
                bool threw = false;
                (void)themeChecks.InvokeMethod(nullptr, prepareStage, args, &threw);
            }

            scene->OnRuntimeStop();
            scene.Reset();

            if (scale > 1)
                return;
            const FrameMetrics glacierVsEnamel = DiffFrames(captures[0], captures[1]);
            const FrameMetrics glacierVsTimber = DiffFrames(captures[0], captures[2]);
            const FrameMetrics enamelVsTimber = DiffFrames(captures[1], captures[2]);
            std::cout << "[KestrelUiTheme] Diff Glacier vs AlpineEnamel: pixels=" << glacierVsEnamel.DifferingPixels
                      << " max_delta=" << static_cast<int>(glacierVsEnamel.MaxChannelDelta) << '\n';
            std::cout << "[KestrelUiTheme] Diff Glacier vs TimberAndBrass: pixels=" << glacierVsTimber.DifferingPixels
                      << " max_delta=" << static_cast<int>(glacierVsTimber.MaxChannelDelta) << '\n';
            std::cout << "[KestrelUiTheme] Diff AlpineEnamel vs TimberAndBrass: pixels=" << enamelVsTimber.DifferingPixels
                      << " max_delta=" << static_cast<int>(enamelVsTimber.MaxChannelDelta) << '\n';

            EXPECT_GT(glacierVsEnamel.DifferingPixels, 100'000u);
            EXPECT_GT(glacierVsTimber.DifferingPixels, 100'000u);
            EXPECT_GT(enamelVsTimber.DifferingPixels, 100'000u);
            EXPECT_GT(DiffFrames(captures[1], captures[3]).DifferingPixels, 100'000u) << "the two light themes";
            EXPECT_GT(hudLuminance[3], 160.0) << "Map & Notebook's slips should be light paper";
            EXPECT_GT(hudLuminance[1], 160.0) << "Alpine Enamel HUD bar should be light porcelain";
            EXPECT_LT(hudLuminance[0], 90.0) << "Glacier Instrument HUD bar should be dark frosted slate";
            EXPECT_LT(hudLuminance[2], 90.0) << "Timber & Brass HUD bar should be dark smoked timber";
            for (sizet i = 0; i < kThemes.size(); ++i)
            {
                EXPECT_GT(toolLineContrast[i], 80.0) << "a tool's line must render on top of its card for " << kThemes[i].Name;
            }
#else
            GTEST_SKIP() << "C# scripting disabled in this build";
#endif
        }
    } // namespace
} // namespace Kestrel::Tests
