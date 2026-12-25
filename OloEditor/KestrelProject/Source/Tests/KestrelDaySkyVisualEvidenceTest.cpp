// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of KESTREL's start scene through a day, under the sky computed from
// the air (#2190): noon, evening, an overcast noon and a snowfall, from 500 m, 10 km and toward the
// horizon. Run in its own process with OLO_KESTREL_DAY_SKY_VISUAL=gl or vulkan. No window is shown.
// The PNGs (KestrelDaySky_<Backend>_<View>_<Cell>.png) go to git-ignored
// OloEditor/assets/tests/visual/; look at them beside photographs.
//
// Then the first resort, with its tow, run and guests, from the camera a game starts with
// (KestrelDaySky_<Backend>_Resort_<Cell>.png), also in a stormy dusk and in a clear and a cloudy
// night. OLO_KESTREL_DAY_SKY_PART=resort takes only these, =night only the last three.
//
// The scene is shown as it is saved, with its own sun, tone curve and automatic exposure (#2166,
// #2215), in midwinter on the simulation's snow.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/TimeOfDaySky.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <gtest/gtest.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    TEST(KestrelDaySkyVisualEvidence, TheStartSceneThroughADay)
    {
        using namespace OloEngine;

        const auto mode = Env::Get("OLO_KESTREL_DAY_SKY_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_DAY_SKY_VISUAL=gl or vulkan to capture the start scene through a day";
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const std::string part = Env::Get("OLO_KESTREL_DAY_SKY_PART").value_or("");
        ASSERT_TRUE(part.empty() || part == "resort" || part == "night") << part;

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
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL day sky capture"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        // The test holds the camera itself, and the HUD would cover the view.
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
        scene->PinGameContent();
        // A game starts on the bare ground of November; the snow of midwinter is what the light is judged on.
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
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
        // The hours are set here: a winter day with the noon sun at 31 degrees.
        clock->DriveTimeOfDay = false;
        auto suns = scene->GetAllEntitiesWith<TimeOfDayComponent, ProceduralSkyComponent>();
        ASSERT_NE(suns.begin(), suns.end());
        const auto world = *suns.begin();
        auto& day = suns.get<TimeOfDayComponent>(world);
        auto& sky = suns.get<ProceduralSkyComponent>(world);

        const auto tick = [&](u32 frames, f32 dt = 1.0f / 60.0f)
        {
            for (u32 i = 0; i < frames; ++i)
                scene->OnUpdateRuntime(Timestep{ dt });
        };
        const auto render = [&](u32 frames)
        {
            scene->SetRenderingEnabled(true);
            for (u32 i = 0; i < frames; ++i)
            {
                device.Frame([&]
                             {
                    // The frame presentation needs a running application.
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    tick(1); });
            }
            scene->SetRenderingEnabled(false);
        };
        const auto setWeather = [&](f32 precipitationMm, f32 cloudFraction)
        {
            auto& today = Weather::Find(*scene)->Today;
            for (auto* conditions : { &today.Station, &today.Summit })
            {
                conditions->TemperatureC = -8.0f;
                conditions->PrecipitationMm = precipitationMm;
                conditions->CloudFraction = cloudFraction;
            }
            today.PrecipitationStartHour = 0;
            today.PrecipitationHours = 24;
            tick(240); // past the director's 2.5 s transition
        };

        struct View
        {
            const char* Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };
        constexpr std::array<View, 3> kViews{ { { "1_500m", { -2350.0f, 1420.0f, 2050.0f }, { -2920.0f, 1130.0f, 2560.0f } },
                                                { "2_10km", { 3600.0f, 2350.0f, -3900.0f }, { -2600.0f, 700.0f, 3600.0f } },
                                                { "3_Horizon", { -1200.0f, 1550.0f, 2300.0f }, { -1000.0f, 1330.0f, 9000.0f } } } };
        struct Cell
        {
            const char* Name;
            f32 Hour;
            f32 PrecipitationMm;
            f32 CloudFraction;
        };
        constexpr std::array<Cell, 4> kCells{ { { "Noon", 12.0f, 0.0f, 0.10f },
                                                { "Evening", 16.8f, 0.0f, 0.10f },
                                                { "Overcast", 12.0f, 0.0f, 0.95f },
                                                { "Snowfall", 12.0f, 24.0f, 1.0f } } };

        // Terrain tiles and textures stream in, the clouds and the exposure settle.
        constexpr u32 kFramesPerView = 90;
        const auto prefix = editorRoot / "assets" / "tests" / "visual";
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto setHour = [&day](f32 hour)
        {
            day.m_Paused = true;
            day.m_DayOfYear = 50;
            day.m_TimeOfDayHours = hour;
        };
        const auto aim = [&](const View& view)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(view.Eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0.0f, 1.0f, 0.0f)));
        };
        const auto capture = [&](const std::string& name)
        {
            render(kFramesPerView);
            const auto pixels = CaptureUIComposite(prefix / std::format("KestrelDaySky_{}_{}.png", backend, name));
            ASSERT_FALSE(pixels.empty()) << name;
            const f64 level = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
            std::cout << std::format("[KestrelDaySky] {} {}: mean luminance {:.1f}, sun {:.1f} degrees\n", backend, name, level, day.m_SunElevationDegrees);
            EXPECT_GT(level, day.m_SunElevationDegrees > 0.0f ? 12.0 : 4.0) << "black";
            EXPECT_LT(level, 250.0) << "blown out";
        };

        const glm::vec3 startEye = scene->RebasedToAbsolute(camera.GetComponent<TransformComponent>().Translation);
        const glm::quat startTurn = camera.GetComponent<TransformComponent>().GetRotation();
        for (const Cell& cell : kCells)
        {
            if (!part.empty())
                break;
            setWeather(cell.PrecipitationMm, cell.CloudFraction);
            setHour(cell.Hour);
            for (const View& view : kViews)
            {
                aim(view);
                ASSERT_NO_FATAL_FAILURE(capture(std::format("{}_{}", view.Name, cell.Name)));
            }
            if (cell.CloudFraction < 0.5f && cell.Hour < 13.0f)
            {
                // What the issue asks of a clear day, for this scene's own air at the camera.
                const f32 elevation = glm::radians(day.m_SunElevationDegrees);
                const ClearAir::Air air = TimeOfDaySystem::GatherAir(*scene, scene->RebasedToAbsolute(camera.GetComponent<TransformComponent>().Translation).y);
                const glm::vec3 luma(0.2126f, 0.7152f, 0.0722f);
                // The sky's light on a surface that faces the sun, added up over the sky.
                const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, elevation);
                const glm::vec3 towardSun(std::cos(elevation), std::sin(elevation), 0.0f);
                constexpr u32 kDirections = 4096; // of the half sphere above
                f32 fromSky = 0.0f;
                for (u32 i = 0; i < kDirections; ++i)
                {
                    const f32 up = (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kDirections);
                    const f32 turn = static_cast<f32>(i) * glm::pi<f32>() * (3.0f - std::sqrt(5.0f));
                    const f32 level = std::sqrt(1.0f - up * up);
                    const glm::vec3 direction(level * std::cos(turn), up, level * std::sin(turn));
                    fromSky += glm::dot(ClearAir::SkyRadiance(table, direction, towardSun), luma) * std::max(glm::dot(direction, towardSun), 0.0f);
                }
                fromSky *= 2.0f * glm::pi<f32>() / static_cast<f32>(kDirections);
                const f32 fromSun = glm::dot(ClearAir::Sunlight(air, elevation), luma);
                const f32 ratio = fromSun / fromSky;
                std::cout << std::format("[KestrelDaySky] sun over sky on a surface facing the sun {:.2f}, over the sky on level ground {:.2f}, at {:.0f} m\n", ratio,
                                         fromSun / glm::dot(table.LevelLight, luma), air.HeightKm * 1000.0f);
                EXPECT_GE(ratio, 7.0f);
                EXPECT_LE(ratio, 13.0f) << "the scene's air is clearer than the issue's clear day";
            }
        }
        if (const TimeOfDaySky* presenter = sky.m_TimeOfDaySky.Find(); part.empty())
        {
            ASSERT_NE(presenter, nullptr);
            std::cout << std::format("[KestrelDaySky] {} pictures, {} faces, {} ambient blends, {} bakes (the first included) in {} frames with a standing clock\n", presenter->GetPictureCount(),
                                     presenter->GetPaintedFaceCount(), presenter->GetBlendCount(), presenter->GetBakeCount(), kCells.size() * kViews.size() * kFramesPerView);
        }

        // The first morning's tow and piste with their guests, from where a game starts.
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            tick(1);
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        const auto runUntil = [&](u64 second)
        {
            ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ second, 0, 0 }));
            for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < second; ++i)
                tick(1);
            ASSERT_EQ(Clock::Now(*scene), second);
        };
        ASSERT_NO_FATAL_FAILURE(apply(LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const u64 lift = Construction::Find(*scene)->Records[0].Id;
        const auto built = LiftTool::FindBuilt(*scene, lift);
        ASSERT_TRUE(built);
        ASSERT_NO_FATAL_FAILURE(apply(PisteNetwork::kBuildTrail, FirstDescent::Run(*scene, *built)));
        const u64 piste = Construction::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kTest, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(runUntil(FirstDescent::kMorning));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ lift }));
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kOpen, Construction::ObjectCommand{ piste }));
        Guests::DemandArrivalBatch crowd;
        crowd.AccessNode = built->Bottom;
        crowd.Tier = 2;
        crowd.Count = 260;
        crowd.DayPassPrice = 1;
        crowd.WindowFrom = Clock::Now(*scene) + 600;
        crowd.WindowTo = crowd.WindowFrom + 3'600;
        ASSERT_GT(Guests::AdmitDemandVisitors(*scene, Simulation::Rng(*scene, RngDomain::Guests), crowd).Admitted, 200u);
        ASSERT_NO_FATAL_FAILURE(runUntil(10 * 3'600 + 30 * 60));
        constexpr std::array<Cell, 3> kDarkCells{ { { "StormyDusk", 17.3f, 24.0f, 1.0f },
                                                    { "ClearNight", 22.0f, 0.0f, 0.10f },
                                                    { "CloudyNight", 22.0f, 0.0f, 0.95f } } };
        std::vector<Cell> resortCells(kDarkCells.begin(), kDarkCells.end());
        if (part != "night")
            resortCells.insert(resortCells.begin(), kCells.begin(), kCells.end());
        for (const Cell& cell : resortCells)
        {
            setWeather(cell.PrecipitationMm, cell.CloudFraction);
            setHour(cell.Hour);
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(startEye);
            transform.SetRotation(startTurn);
            ASSERT_NO_FATAL_FAILURE(capture(std::string("Resort_") + cell.Name));
        }
    }
} // namespace Kestrel::Tests
