// OLO_TEST_LAYER: L6

// Headless 1920x1080 visual evidence capture for all three KESTREL UI themes (#2071).
// Run in its own process with OLO_KESTREL_THEME_VISUAL=gl or OLO_KESTREL_THEME_VISUAL=vulkan.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/: eleven stages per theme
// (the normal view, the list of problems, the mockup view with the Build menu and a testing lift, Research with an overlay
// legend, the Theme popover, the Advance dialog and a night shift, then, twelve days
// into the business, the three finance tabs and an open restaurant's panel, #1866), so
// every HUD panel is captured
// and the build menu, lift, problems, research and results again at 200 and 300 % UI text (#2097)
// (the pause menu is the app shell's: KestrelMenuVisualEvidenceTest, #1759) in Glacier Instrument, Alpine Enamel and Timber & Brass. Asserts
// the themes differ measurably and the top bar's polarity on KestrelStart.olo.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Accessibility/AccessibilitySettings.h"
#include "OloEngine/Core/Environment.h"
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
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        constexpr u32 kWidth = kCaptureWidth;
        constexpr u32 kHeight = kCaptureHeight;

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

        // Max luminance contrast between glyphs in the Build Status lines (canvas x=24..260, y=632..657)
        // and the Build Readout card behind them (canvas 517, 667: right of the key help). Pins text
        // drawing on top of its panel rather than a draw order painting Build Readout over it.
        f64 MaxBuildStatusTextContrast(const std::vector<u8>& pixels)
        {
            if (pixels.size() < static_cast<sizet>(kWidth) * kHeight * 4)
                return 0.0;
            const sizet bgIdx = (static_cast<sizet>(1000) * kWidth + 775) * 4;
            const f64 bgLum = 0.2126 * pixels[bgIdx] + 0.7152 * pixels[bgIdx + 1] + 0.0722 * pixels[bgIdx + 2];
            f64 maxDelta = 0.0;
            for (u32 y = 948; y < 986; ++y)
            {
                for (u32 x = 36; x < 390; ++x)
                {
                    const sizet idx = (static_cast<sizet>(y) * kWidth + x) * 4;
                    const f64 lum = 0.2126 * pixels[idx] + 0.7152 * pixels[idx + 1] + 0.0722 * pixels[idx + 2];
                    maxDelta = std::max(maxDelta, std::abs(lum - bgLum));
                }
            }
            return maxDelta;
        }

        TEST(KestrelUiThemeVisualEvidence, CapturesAllThreeSwappableThemesAt1080p)
        {
#if OLO_ENABLE_CSHARP_SCRIPTING
            const auto mode = Env::Get("OLO_KESTREL_THEME_VISUAL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_THEME_VISUAL=gl or vulkan to capture 1920x1080 UI theme screenshots";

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
            scene->OnViewportResize(kWidth, kHeight);
            Renderer3D::OnWindowResize(kWidth, kHeight);
            scene->PinGameContent();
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
            constexpr std::array<StageCase, 7> kStages = { {
                { 14, "Normal" },
                { 0, "BuildAndLift" },
                { 13, "Problems" },
                { 1, "ResearchAndLegend" },
                { 2, "ThemePopover" },
                { 3, "AdvanceDialog" },
                { 4, "SnowOperations" },
            } };
            // These need days to show (#1866).
            constexpr std::array<StageCase, 4> kBusinessStages = { {
                { 5, "FinanceResults" },
                { 6, "FinancePrices" },
                { 7, "FinanceLoans" },
                { 8, "RestaurantPanel" },
            } };

            std::array<std::vector<u8>, 4> captures;
            std::array<f64, 4> hudLuminance{};
            std::array<f64, 4> buildStatusContrast{};

            // Puts the HUD in a stage under a theme and reads the frame a player would see.
            const auto capture = [&](const ThemeCase& themeCase, const StageCase& stage, u64 idArg, f32 textScale = 1.0f) -> std::vector<u8>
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

                scene->SetRenderingEnabled(true);
                for (int warmup = 0; warmup < 2; ++warmup)
                {
                    device.Frame([&]()
                                 { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                scene->SetRenderingEnabled(false);

                const std::filesystem::path pngPath =
                    outDir / ("KestrelUiTheme_" + backendName + "_" + themeCase.Name + "_" + stage.Name +
                              (textScale > 1.0f ? "_Text" + std::to_string(static_cast<int>(textScale * 100.0f)) : "") + ".png");
                std::vector<u8> pixels = CaptureUIComposite(pngPath);
                EXPECT_EQ(pixels.size(), static_cast<sizet>(kWidth) * kHeight * 4);
                std::cout << "[KestrelUiTheme] " << backendName << " " << themeCase.Name << " " << stage.Name
                          << " path=" << pngPath.string() << '\n';
                return pixels;
            };

            for (sizet i = 0; i < kThemes.size(); ++i)
            {
                for (const StageCase& stage : kStages)
                {
                    std::vector<u8> pixels = capture(kThemes[i], stage, stage.Id == 4 ? pisteId : liftId);
                    ASSERT_FALSE(::testing::Test::HasFailure());
                    if (stage.Id != 0)
                        continue;
                    captures[i] = std::move(pixels);
                    const char* readout = kThemes[i].Id == 1 || kThemes[i].Id == 3 ? "HUD Plate 1" : "HUD Bar";
                    hudLuminance[i] = MeanLuminance(captures[i], scene->FindEntityByName(readout).GetComponent<UIResolvedRectComponent>());
                    buildStatusContrast[i] = MaxBuildStatusTextContrast(captures[i]);
                    std::cout << "[KestrelUiTheme] " << backendName << " " << kThemes[i].Name
                              << " hud_bar_lum=" << hudLuminance[i]
                              << " build_status_contrast=" << buildStatusContrast[i] << '\n';
                }
            }

            // Large text (#2097): what grows, wraps and scrolls, in each theme.
            for (const ThemeCase& themeCase : kThemes)
                for (const f32 textScale : { 2.0f, 3.0f })
                    for (const StageCase& stage : { StageCase{ 0, "BuildAndLift" }, StageCase{ 13, "Problems" }, StageCase{ 1, "ResearchAndLegend" } })
                        (void)capture(themeCase, stage, liftId, textScale);
            ASSERT_FALSE(::testing::Test::HasFailure());

            // Twelve days of business with a restaurant opened on the sixth, then the
            // finance tabs and that restaurant's panel.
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
                ASSERT_NO_FATAL_FAILURE(advanceTo(5 * kSecondsPerDay + FirstDescent::kMorning));
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kPlace, FirstDescent::Restaurant(*scene)));
                const u64 restaurant = Construction::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(submit(Construction::kTest, Construction::ObjectCommand{ restaurant }));
                ASSERT_NO_FATAL_FAILURE(advanceTo(5 * kSecondsPerDay + FirstDescent::kMorning + 60 + test));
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
                i32 stageArg = 2; // Theme popover only: closes the menu and the lift
                void* args[3] = { &idArg, &themeArg, &stageArg };
                bool threw = false;
                (void)themeChecks.InvokeMethod(nullptr, prepareStage, args, &threw);
            }

            scene->OnRuntimeStop();
            scene.Reset();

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
                EXPECT_GT(buildStatusContrast[i], 120.0)
                    << "Build Status text must render on top of Build Readout for " << kThemes[i].Name;
            }
#else
            GTEST_SKIP() << "C# scripting disabled in this build";
#endif
        }
    } // namespace
} // namespace Kestrel::Tests
