// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of the resort from every distance the strategy camera allows, in
// clear, overcast and snowing weather, with and without the clouds between it and the ground
// (#2151). Run in its own process with OLO_KESTREL_CLOUD_FADE_VISUAL=gl or vulkan. No window is
// shown. The PNGs (KestrelCloudFade_<Backend>_<Weather>_<Distance>_<On|Off|NoClouds>.png) go to
// git-ignored OloEditor/assets/tests/visual/; look at them.
//
// "Off" is this branch with the fade at 0. For the game as it was before #2151, put the older
// PostProcess_Cloudscape*.glsl and include/CloudscapeCommon.glsl in place and also set
// OLO_KESTREL_CLOUD_FADE_BASELINE=1: the same views are then written as _Base, and nothing else runs.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Presentation/KestrelOverlays.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;

        Ref<Scene> LoadScene(const char* file)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            if (!SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / file))
                return nullptr;
            return scene;
        }

        // Mean luminance step between horizontal neighbours in the middle of the frame: what is left
        // of the terrain's detail. An even grey has none. A capture that could not be read fails the test.
        f64 Detail(const std::vector<u8>& pixels)
        {
            if (pixels.size() != static_cast<sizet>(kCaptureWidth) * kCaptureHeight * 4)
            {
                ADD_FAILURE() << "no capture to measure: " << pixels.size() << " bytes";
                return 0.0;
            }
            const auto luminance = [&](u32 x, u32 y)
            {
                const sizet at = (static_cast<sizet>(y) * kCaptureWidth + x) * 4;
                return 0.2126 * pixels[at] + 0.7152 * pixels[at + 1] + 0.0722 * pixels[at + 2];
            };
            f64 sum = 0.0;
            u64 count = 0;
            for (u32 y = 390; y < 690; ++y)
            {
                for (u32 x = 660; x < 1'260; ++x, ++count)
                    sum += std::abs(luminance(x + 1, y) - luminance(x, y));
            }
            return sum / static_cast<f64>(count);
        }
    } // namespace

    // The runtime keeps the menu's scene on screen while the game's loads only when both draw under
    // the same render settings (OloRuntimeApp, KeepsPreviousScene), so the shell carries the fade too.
    TEST(KestrelCloudFade, TheGameSceneAsksForTheFadeAndTheShellMatchesIt)
    {
        const auto game = LoadScene("KestrelStart.olo");
        const auto shell = LoadScene("KestrelShell.olo");
        ASSERT_TRUE(game && shell);
        EXPECT_FLOAT_EQ(game->GetPostProcessSettings().CloudGroundFade, 1.0f);
        EXPECT_TRUE(SceneTransition::SceneRenderSettings::Capture(*game) == SceneTransition::SceneRenderSettings::Capture(*shell));
    }

    TEST(KestrelCloudFadeVisualEvidence, TheResortFromEveryStrategyDistanceInEveryWeather)
    {
        const auto mode = Env::Get("OLO_KESTREL_CLOUD_FADE_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_CLOUD_FADE_VISUAL=gl or vulkan to capture the clouds from strategy distances";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const auto baselineFlag = Env::Get("OLO_KESTREL_CLOUD_FADE_BASELINE");
        const bool baseline = baselineFlag && *baselineFlag == "1";

        const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
        struct RestoreCwd
        {
            std::filesystem::path Path = std::filesystem::current_path();
            ~RestoreCwd()
            {
                std::error_code ignored;
                std::filesystem::current_path(Path, ignored);
            }
        } restoreCwd;
        std::filesystem::current_path(editorRoot);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL cloud fade capture"));

        auto scene = LoadScene("KestrelStart.olo");
        ASSERT_TRUE(scene);
        // The test drives the camera's native rig itself, and the HUD would cover the view.
        for (const auto entity : scene->GetAllEntitiesWith<ScriptComponent>())
            scene->GetAllEntitiesWith<ScriptComponent>().get<ScriptComponent>(entity).ClassName.clear();
        std::vector<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.emplace_back(entity, scene.get());
        for (Entity canvas : canvases)
            canvas.RemoveComponent<UICanvasComponent>();
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        ASSERT_FLOAT_EQ(Renderer3D::GetPostProcessSettings().CloudGroundFade, 1.0f);
        scene->PinGameContent();
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };

        auto* clock = Clock::Find(*scene);
        ASSERT_NE(clock, nullptr);
        clock->StepBudgetMicroseconds = 0;
        clock->Pacing.Speed = 0;
        const auto tick = [&](u32 frames, f32 dt = 1.0f / 60.0f)
        {
            for (u32 i = 0; i < frames; ++i)
                scene->OnUpdateRuntime(Timestep{ dt });
        };
        const auto render = [&](u32 frames)
        {
            scene->SetRenderingEnabled(true);
            for (u32 i = 0; i < frames; ++i)
                device.Frame([&]
                             { tick(1); });
            scene->SetRenderingEnabled(false);
        };
        constexpr u64 kMorning = 10 * 3'600 + 30 * 60;
        ASSERT_TRUE(scene->GetGameState().Commands.Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ kMorning, 0, 0 }).Accepted);
        for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < kMorning; ++i)
            tick(1);
        ASSERT_EQ(Clock::Now(*scene), kMorning);
        tick(64, 0.25f); // the shown sun catches up with the calendar's hour

        // The first slope from above, one radian down.
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        StrategyCameraRig rig;
        // No ground to follow or to stay clear of: the middle of the view stays on the valley base.
        const StrategyCameraWorld open{ [](glm::vec2, f32)
                                        { return std::optional<f32>{}; },
                                        [](glm::vec3, glm::vec3)
                                        { return std::optional<f32>{}; },
                                        {} };
        const StrategyCameraSettings limits{ glm::vec2(-4990.0f), glm::vec2(4990.0f) };
        const auto stepCamera = [&](f32 logZoom, f32 tilt)
        {
            const auto& pose = rig.Step(1.0f / 60.0f,
                                        { .Gesture = std::abs(tilt) > 0.0f ? StrategyCameraGesture::Turn : StrategyCameraGesture::None,
                                          .Turn = { 0.0f, tilt },
                                          .WheelZoom = logZoom },
                                        {}, open);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = pose.Position;
            transform.SetRotationEuler(pose.Rotation);
        };
        const auto lookFrom = [&](f32 distance, f32 pitch = 1.0f)
        {
            rig.LookFrom(limits, { 362.0f, 150.0f, -1936.0f }, 0.0f, pitch, distance);
            stepCamera(0.0f, 0.0f);
        };

        struct WeatherCase
        {
            const char* Name;
            f32 PrecipitationMm;
            f32 CloudFraction;
        };
        constexpr std::array<WeatherCase, 3> kWeathers{ { { "Clear", 0.0f, 0.15f }, { "Overcast", 0.0f, 0.95f }, { "Snow", 24.0f, 1.0f } } };
        const auto setWeather = [&](const WeatherCase& weather)
        {
            auto& today = Weather::Find(*scene)->Today;
            for (auto* conditions : { &today.Station, &today.Summit })
            {
                conditions->TemperatureC = -8.0f;
                conditions->PrecipitationMm = weather.PrecipitationMm;
                conditions->CloudFraction = weather.CloudFraction;
            }
            today.PrecipitationStartHour = 0;
            today.PrecipitationHours = 24;
            tick(240); // past the director's 2.5 s transition
        };
        auto clouds = scene->GetAllEntitiesWith<CloudscapeComponent>();
        ASSERT_NE(clouds.begin(), clouds.end());
        auto& deck = clouds.get<CloudscapeComponent>(*clouds.begin());
        auto& fade = Renderer3D::GetPostProcessSettings().CloudGroundFade;

        const auto save = [&](const std::string& view)
        { return CaptureUIComposite(editorRoot / "assets" / "tests" / "visual" / std::format("KestrelCloudFade_{}_{}.png", backend, view)); };
        enum class Clouds
        {
            Fade,    // as the game draws them
            Hiding,  // before #2151
            Disabled // the control
        };
        const auto shoot = [&](const std::string& view, Clouds state, u32 frames)
        {
            fade = state == Clouds::Hiding ? 0.0f : 1.0f;
            deck.m_Enabled = state != Clouds::Disabled;
            render(frames);
            auto pixels = save(view + (state == Clouds::Fade ? "_On" : state == Clouds::Hiding ? "_Off"
                                                                                               : "_NoClouds"));
            fade = 1.0f;
            deck.m_Enabled = true;
            return pixels;
        };

        struct Distance
        {
            const char* Name;
            f32 Metres;
        };
        constexpr std::array<Distance, 5> kDistances{ { { "00500m", 500.0f }, { "01000m", 1'000.0f }, { "02500m", 2'500.0f }, { "06000m", 6'000.0f }, { "17000m", 17'000.0f } } };
        for (const auto& weather : kWeathers)
        {
            setWeather(weather);
            for (const auto& distance : kDistances)
            {
                lookFrom(distance.Metres);
                const auto view = std::format("{}_{}", weather.Name, distance.Name);
                render(24); // terrain tiles and textures stream in
                if (baseline)
                {
                    fade = 0.0f;
                    render(12);
                    std::cout << std::format("[CloudFade] {} {}: terrain detail {:.3f} with the shaders on disk\n", backend, view, Detail(save(view + "_Base")));
                    continue;
                }
                const auto on = shoot(view, Clouds::Fade, 12);
                const auto off = shoot(view, Clouds::Hiding, 12);
                const auto none = shoot(view, Clouds::Disabled, 12);
                ASSERT_FALSE(on.empty() || off.empty() || none.empty());
                const f64 kept = Detail(on) / std::max(Detail(none), 1e-6);
                std::cout << std::format("[CloudFade] {} {}: terrain detail {:.3f} without clouds, {:.0f} % kept with the fade, {:.0f} % before\n",
                                         backend, view, Detail(none), 100.0 * kept, 100.0 * Detail(off) / std::max(Detail(none), 1e-6));
                EXPECT_GT(kept, 0.5) << view << ": the clouds still hide the ground";
            }
        }

        if (baseline)
            return;

        // What the snowfall's fog alone takes: the same views without it.
        auto& snow = scene->GetAllEntitiesWith<WeatherStateComponent>().get<WeatherStateComponent>(*clouds.begin()).m_PresetSnow;
        const f32 fogOpacity = std::exchange(snow.FogMaxOpacity, 0.0f);
        tick(240);
        for (const auto& distance : { kDistances[2], kDistances[3] })
        {
            lookFrom(distance.Metres);
            render(24);
            const auto view = std::format("SnowNoFog_{}", distance.Name);
            std::cout << std::format("[CloudFade] {} {}: terrain detail {:.3f}\n", backend, view, Detail(shoot(view, Clouds::Fade, 12)));
        }
        snow.FogMaxOpacity = fogOpacity;
        tick(240);

        // The Slope overlay in the snowfall, from the three distances the issue names.
        {
            Overlays::Description description;
            TerrainOverlayField field;
            u64 terrainId = 0;
            std::string reason;
            ASSERT_TRUE(Overlays::Describe(*scene, Overlays::Kind::Slope, description, reason)) << reason;
            ASSERT_TRUE(Overlays::BuildField(*scene, Overlays::Kind::Slope, field, terrainId, reason)) << reason;
            const auto terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(terrainId));
            ASSERT_TRUE(terrain);
            ASSERT_TRUE(ShowTerrainOverlay(*scene, *terrain, BakeTerrainOverlay(field, description.Legend)));
            for (const auto& distance : { kDistances[1], kDistances[2], kDistances[3] })
            {
                lookFrom(distance.Metres);
                render(24);
                const auto view = std::format("SnowSlopeOverlay_{}", distance.Name);
                const f64 on = Detail(shoot(view, Clouds::Fade, 12));
                const f64 off = Detail(shoot(view, Clouds::Hiding, 12));
                std::cout << std::format("[CloudFade] {} {}: detail {:.3f} with the fade, {:.3f} before\n", backend, view, on, off);
            }
            HideTerrainOverlay(*scene, *terrain);
        }

        // Zoom out through the cloud base (1,800 m; at about 1,960 m from the focus) with the wheel,
        // then tilt: every frame as the player sees it. An overcast day, so nothing falls.
        setWeather(kWeathers[1]);
        const auto worstStep = [&](const char* move, f32 logZoom, f32 tilt, u32 frames)
        {
            std::vector<u8> pixels;
            f64 last = 0.0;
            f64 worst = 0.0;
            f64 low = 255.0;
            f64 high = 0.0;
            u32 at = 0;
            for (u32 i = 0; i < frames; ++i)
            {
                stepCamera(logZoom, tilt);
                render(1);
                pixels = save(std::format("{}Frame", move));
                const f64 level = MeanLuminance(pixels, 660, 390, 1'260, 690);
                if (i > 0 && std::abs(level - last) > worst)
                {
                    worst = std::abs(level - last);
                    at = i;
                }
                last = level;
                low = std::min(low, level);
                high = std::max(high, level);
            }
            std::cout << std::format("[CloudFade] {} {}: luminance {:.1f}..{:.1f}, largest frame step {:.2f} at frame {} (distance now {:.0f} m)\n",
                                     backend, move, low, high, worst, at, rig.GetDistance());
            return worst;
        };
        // The camera's lowest tilt, where the far edge of the terrain meets the sky and its clouds.
        for (const auto& distance : { kDistances[2], kDistances[4] })
        {
            lookFrom(distance.Metres, glm::radians(StrategyCameraRig::kMinPitchDegrees));
            render(24);
            const auto view = std::format("OvercastLowTilt_{}", distance.Name);
            (void)shoot(view, Clouds::Fade, 12);
            (void)shoot(view, Clouds::Hiding, 12);
        }
        lookFrom(1'700.0f);
        render(24);
        EXPECT_LT(worstStep("Zoom", 0.008f, 0.0f, 60), 6.0);
        lookFrom(4'000.0f);
        render(24);
        EXPECT_LT(worstStep("Tilt", 0.0f, -0.009f, 60), 6.0);
        const auto moving = save("TiltEnd_FirstFrame");
        render(40);
        const auto settled = save("TiltEnd_Settled");
        std::cout << std::format("[CloudFade] {} tilt end: {} pixels differ from the settled view\n", backend, DifferingPixels(moving, settled));

        // The other rendering paths draw the same composite: one view each.
        const RenderingPath authored = scene->GetRenderingPath();
        setWeather(kWeathers[2]);
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            scene->SetRenderingPath(path);
            SceneTransition::ApplySceneRenderSettings(*scene);
            lookFrom(6'000.0f);
            render(24);
            const auto view = std::format("{}{}_Snow_06000m", ToToken(path), path == authored ? "Authored" : "");
            const f64 on = Detail(shoot(view, Clouds::Fade, 12));
            const f64 none = Detail(shoot(view, Clouds::Disabled, 12));
            std::cout << std::format("[CloudFade] {} {}: {:.0f} % of the terrain detail kept\n", backend, view, 100.0 * on / std::max(none, 1e-6));
            EXPECT_GT(on, 0.5 * none) << view;
        }
    }
} // namespace Kestrel::Tests
