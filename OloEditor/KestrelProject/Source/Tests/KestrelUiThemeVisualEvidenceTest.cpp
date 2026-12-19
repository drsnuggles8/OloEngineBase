// OLO_TEST_LAYER: L6

// Headless 1920x1080 visual evidence capture for all three KESTREL UI themes (#2071).
// Run in its own process with OLO_KESTREL_THEME_VISUAL=gl or OLO_KESTREL_THEME_VISUAL=vulkan.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/: four stages per theme
// (the mockup view with the Build menu and a testing lift, Research with an overlay
// legend, the Theme popover and the Advance dialog), so every HUD panel is captured
// (the pause menu is the app shell's, #1759) in Glacier Instrument, Alpine Enamel and Timber & Brass. Asserts
// the themes differ measurably and the top bar's polarity on KestrelStart.olo.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Renderer/Framebuffer.h"
#include "OloEngine/Renderer/GraphicsContext.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RHI/RHIProjectionSeam.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#include "OloEngine/Task/Scheduler.h"

#include <GLFW/glfw3.h>
#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#if OLO_WITH_VULKAN
#include "../../../../OloEngine/tests/Rendering/VulkanTestSupport.h"
#endif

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

        constexpr u32 kWidth = 1920;
        constexpr u32 kHeight = 1080;

        struct ThemeRenderDevice
        {
#if OLO_WITH_VULKAN
            using Selection = OloEngine::Tests::ScopedVulkanRenderCommandSelection;
            std::optional<Selection> Backend;

            void SelectVulkan()
            {
                ASSERT_EQ(RendererAPI::GetAPI(), RendererAPI::API::OpenGL);
                Backend.emplace(Selection::BeforeFirstContext{});
            }
#endif
            GLFWwindow* Window = nullptr;
            Scope<GraphicsContext> Context;
            Ref<EditorAssetManager> Assets;
            Ref<AssetManagerBase> PrevAssets;
            bool Started = false;

            void Start(bool vulkan)
            {
                if (vulkan)
                {
#if OLO_WITH_VULKAN
                    ASSERT_NO_FATAL_FAILURE(SelectVulkan());
                    Context = GraphicsContext::CreateWindowless(kWidth, kHeight);
#else
                    FAIL() << "Vulkan visual capture requested in a build without Vulkan";
#endif
                }
                else
                {
                    ASSERT_TRUE(glfwInit());
                    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
                    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
                    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
                    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
                    Window = glfwCreateWindow(1, 1, "KESTREL UI theme capture", nullptr, nullptr);
                    ASSERT_NE(Window, nullptr);
                    Context = GraphicsContext::Create(Window);
                }
                ASSERT_TRUE(Context);
                Context->Init();
                Renderer::Init(RendererType::Renderer3D);
                Started = true;
                LowLevelTasks::FScheduler::Get().StartWorkers();
                Renderer3D::ResetSceneState();
                PrevAssets = Project::HasAssetManager() ? Project::GetAssetManager() : nullptr;
                Assets = Ref<EditorAssetManager>::Create();
                Assets->InitializeReadOnly();
                Project::SetAssetManager(Assets);
            }

            ~ThemeRenderDevice()
            {
                if (Assets)
                {
                    Assets->UnloadLoadedAssets();
                    Assets->Shutdown();
                    Project::RestoreActive(Project::GetActive(), PrevAssets);
                    PrevAssets.Reset();
                    Assets.Reset();
                }
                if (Started)
                {
                    LowLevelTasks::FScheduler::Get().StopWorkers();
                    Renderer::Shutdown();
                }
                Context.reset();
                if (Window)
                {
                    glfwDestroyWindow(Window);
                    glfwTerminate();
                }
            }

            template<typename F>
            void Frame(F&& draw)
            {
                if (!Context->DrivesFrameRendering())
                    return draw();
                bool completed = false;
                Context->SetFrameRenderCallback([&](const GraphicsContext::FrameRenderTarget&)
                                                {
                    draw();
                    completed = true;
                    return true; });
                Context->SwapBuffers();
                Context->SetFrameRenderCallback({});
                ASSERT_TRUE(completed);
            }
        };

        std::vector<u8> CaptureUIComposite(const std::filesystem::path& file)
        {
            const auto target = Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::UIComposite);
            EXPECT_TRUE(target);
            if (!target)
                return {};
            EXPECT_EQ(target->GetSpecification().Width, kWidth);
            EXPECT_EQ(target->GetSpecification().Height, kHeight);
            if (target->GetSpecification().Width != kWidth || target->GetSpecification().Height != kHeight)
                return {};
            constexpr u32 row = kWidth * 4;
            std::vector<u8> pixels(row * kHeight);
            const bool read = RenderCommand::ReadTextureImage(target->GetColorAttachmentHandle(0), 0, RHI::Format::RGBA8UNorm, pixels.size(), pixels.data());
            EXPECT_TRUE(read);
            // Never overwrite a good screenshot with bytes that are not the frame.
            if (!read)
                return {};
            if (RHI::RenderTargetRowsAreBottomUp())
            {
                for (u32 y = 0; y < kHeight / 2; ++y)
                    std::swap_ranges(pixels.data() + row * y, pixels.data() + row * (y + 1), pixels.data() + row * (kHeight - 1 - y));
            }
            std::filesystem::create_directories(file.parent_path());
            EXPECT_NE(stbi_write_png(file.string().c_str(), kWidth, kHeight, 4, pixels.data(), row), 0);
            return pixels;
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

        // Mean luminance inside the top HUD bar at 1920x1080 (1.5x of the 1280x720 canvas: the bar
        // starts at x=16, y=14, is 46 px tall and at least 330 px wide). Proves Alpine Enamel is
        // genuinely light and Glacier/Timber are dark.
        f64 MeanHudBarLuminance(const std::vector<u8>& pixels)
        {
            f64 sum = 0.0;
            u64 count = 0;
            for (u32 y = 20; y < 55; ++y)
            {
                for (u32 x = 24; x < 340; ++x)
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

            ThemeRenderDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan));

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
            constexpr std::array<ThemeCase, 3> kThemes = { {
                { 0, "GlacierInstrument" },
                { 1, "AlpineEnamel" },
                { 2, "TimberAndBrass" },
            } };

            struct StageCase
            {
                i32 Id;
                const char* Name;
            };
            // The pause menu is the app shell's (#1759), captured by the packaged menu captures.
            constexpr std::array<StageCase, 4> kStages = { {
                { 0, "BuildAndLift" },
                { 1, "ResearchAndLegend" },
                { 2, "ThemePopover" },
                { 3, "AdvanceDialog" },
            } };

            std::array<std::vector<u8>, 3> captures;
            std::array<f64, 3> hudLuminance{};
            std::array<f64, 3> buildStatusContrast{};

            for (sizet i = 0; i < kThemes.size(); ++i)
            {
                for (const StageCase& stage : kStages)
                {
                    u64 idArg = liftId;
                    i32 themeArg = kThemes[i].Id;
                    i32 stageArg = stage.Id;
                    void* args[3] = { &idArg, &themeArg, &stageArg };
                    bool threw = false;
                    (void)themeChecks.InvokeMethod(nullptr, prepareStage, args, &threw);
                    ASSERT_FALSE(threw) << "PrepareVisualStage threw for " << kThemes[i].Name << " " << stage.Name;

                    for (int frame = 0; frame < 3; ++frame)
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });

                    {
                        void* readyArgs[1] = { &stageArg };
                        bool readyThrew = false;
                        (void)themeChecks.InvokeMethod(nullptr, assertStageReady, readyArgs, &readyThrew);
                        ASSERT_FALSE(readyThrew) << "panel state diverged for " << kThemes[i].Name << " " << stage.Name;
                    }

                    scene->SetRenderingEnabled(true);
                    for (int warmup = 0; warmup < 2; ++warmup)
                    {
                        device.Frame([&]()
                                     { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                    }
                    scene->SetRenderingEnabled(false);

                    const std::filesystem::path pngPath =
                        outDir / ("KestrelUiTheme_" + backendName + "_" + kThemes[i].Name + "_" + stage.Name + ".png");
                    std::vector<u8> pixels = CaptureUIComposite(pngPath);
                    ASSERT_EQ(pixels.size(), static_cast<sizet>(kWidth) * kHeight * 4);
                    std::cout << "[KestrelUiTheme] " << backendName << " " << kThemes[i].Name << " " << stage.Name
                              << " path=" << pngPath.string() << '\n';
                    if (stage.Id != 0)
                        continue;
                    captures[i] = std::move(pixels);
                    hudLuminance[i] = MeanHudBarLuminance(captures[i]);
                    buildStatusContrast[i] = MaxBuildStatusTextContrast(captures[i]);
                    std::cout << "[KestrelUiTheme] " << backendName << " " << kThemes[i].Name
                              << " hud_bar_lum=" << hudLuminance[i]
                              << " build_status_contrast=" << buildStatusContrast[i] << '\n';
                }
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
