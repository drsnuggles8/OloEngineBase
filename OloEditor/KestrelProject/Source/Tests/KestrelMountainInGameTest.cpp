// OLO_TEST_LAYER: L6

// The mountain look of #2173 as the game shows it, for the owner's judgement: one valley side at 500 m,
// 2.5 km and 10 km and the horizon behind it, morning, noon and evening of one clear day, each view
// four times:
//   Form     with the surveyed relief, rock and scree, open sky, and the shade of the ridges;
//   NoShade  the same without that shade;
//   Bare     the same with the simulation's snow not drawn: open ground;
//   NoForm   bare too, the ground as the simulation has it, lit by its own slope.
// Form alone also gets the strategy camera's own views (the first of a new game, the edge of the play
// area to its left, the ground from near, straight down from the highest zoom) and then a day of rain,
// one of snowfall and one dry under cloud.
// The horizon's heights and mesh are the same in both: for those, compare with a build from before #2173.
// The eyes are those of tools/kestrel-terrain/preview_form.py.
// OLO_KESTREL_MOUNTAIN_DAY=70 shows it in January. OLO_KESTREL_MOUNTAIN_SHOTS=9_6km_Noon_Rain,9_6km_Noon_Snowfall
// takes these pictures alone. OLO_KESTREL_MOUNTAIN_SCENE=<file> takes them of a changed copy of KestrelStart.olo.
// OLO_KESTREL_MOUNTAIN_PATH=Forward, ForwardPlus or Deferred draws them on another render path than the project's.
// The day of rain also shows what is sealed (#2266): an asphalt road, a car park and a roof,
// and the valley road at the coach stop.
// Run in its own process with OLO_KESTREL_MOUNTAIN=vulkan or gl. Writes PNGs into git-ignored
// OloEditor/assets/tests/visual/mountain/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshPrimitives.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/TerrainForm.h"
#include "OloEngine/Terrain/TerrainLayer.h"
#include "OloEngine/Terrain/TerrainMaterial.h"
#include "OloEngine/Terrain/TerrainStreamer.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;

        constexpr u64 kHour = 3600;
        constexpr u64 kDay = 24 * kHour;
        constexpr int kWarmupFrames = 90; // sky bake, terrain pages, clouds and foliage settle

        struct View
        {
            const char* Name;
            glm::vec3 Eye;
            glm::vec3 Target;
            bool EyeFromTarget = false; // Eye is the way from the target, which stands on the ground
        };
        constexpr f32 kClearance = 12.0f; // an eye below this over the ground is lifted to it
        const View kViews[] = {
            { "1_500m", { -2350.0f, 1420.0f, 2050.0f }, { -2920.0f, 1130.0f, 2560.0f } },
            { "2_2500m", { -1300.0f, 1500.0f, 900.0f }, { -3000.0f, 1050.0f, 3100.0f } },
            { "3_10km", { 3600.0f, 2350.0f, -3900.0f }, { -2600.0f, 700.0f, 3600.0f } },
            { "4_Horizon", { -1200.0f, 1550.0f, 2300.0f }, { -1000.0f, 1330.0f, 9000.0f } },
        };
        const View kGameViews[] = {
            { "5_FirstView", FirstDescent::kOverlook, FirstDescent::OverlookTarget() },
            // The camera looks along +Z, so its left is +X, where the play area ends at 5000 m.
            { "6_Edge", FirstDescent::kOverlook + glm::vec3(900.0f, 0.0f, 0.0f), FirstDescent::OverlookTarget() + glm::vec3(900.0f, 0.0f, 0.0f) },
            { "7_Near", { -2350.0f, 0.0f, 2050.0f }, { -2440.0f, 0.0f, 2130.0f } }, // both at 0: on the ground
            { "8_Down", { 0.0f, 17'000.0f, -10.0f }, { 0.0f, 800.0f, 0.0f } },
            // The tow of the first descent from 6 km, 55 degrees down: the last picture of the film plan kestrel-zoom.
            { "9_6km", { 3545.0f, 5658.0f, 637.0f }, { 3545.0f, 743.0f, -2805.0f } },
        };

        // The forest by the first lift from 600 m and 2,600 m, 57 degrees down, and half past ten: only by name
        // in OLO_KESTREL_MOUNTAIN_SHOTS. What the haze does to near trees and to far ridges at once.
        const View kNamedViews[] = {
            { "10_Forest600m", { 0.0f, 504.9f, 324.2f }, { 341.0f, 0.0f, -1791.0f }, true },
            { "11_Forest2600m", { 0.0f, 2187.8f, 1404.8f }, { 341.0f, 0.0f, -1791.0f }, true },
            // Along and across the east border of the play area, x = 5000 (#2265): up from the valley, down from a ridge on
            // it, and from 2.5 km over it.
            { "12_EdgeFromTheValley", { 4300.0f, 260.0f, -600.0f }, { 5200.0f, 450.0f, 300.0f } },
            { "13_EdgeFromTheRidge", { 4700.0f, 1230.0f, 2700.0f }, { 5000.0f, 500.0f, 900.0f } },
            { "14_EdgeFrom2500m", { 4500.0f, 3300.0f, 637.0f }, { 4500.0f, 743.0f, -1153.0f } },
        };

        // On the valley floor, out of every other view, on the day of rain.
        constexpr glm::vec2 kRoad{ 363.0f, -1774.0f };
        const View kSealedViews[] = {
            { "12_Road", { -3.0f, 7.0f, -34.0f }, { kRoad.x, 0.0f, kRoad.y }, true },
            { "13_Roof", { -17.0f, 14.0f, -18.0f }, { kRoad.x + 15.0f, 0.0f, kRoad.y + 12.0f }, true },
            { "14_CoachStop", { 0.0f, 38.7f, 45.9f }, { 3605.0f, 0.0f, -2875.0f }, true }, // the valley road, packed snow (#2209)
        };

        // A level strip of asphalt with a ticket office and the car park beside it, in winter both under snow.
        void BuildSealedGround(Scene& scene, EditorAssetManager& assets, bool winter)
        {
            const auto at = [&](f32 x, f32 z)
            {
                const auto height = C::GroundHeight(scene, { kRoad.x + x, kRoad.y + z });
                EXPECT_TRUE(height);
                return glm::vec3(kRoad.x + x, height.value_or(0.0f), kRoad.y + z);
            };
            const std::string buildings = "Assets/Models/Buildings/";
            ASSERT_NO_FATAL_FAILURE(PlaceModel(scene, assets, buildings + (winter ? "TicketOffice/TicketOfficeSnow.gltf" : "TicketOffice/TicketOffice.gltf"), at(15.0f, 12.0f), 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(scene, assets, buildings + (winter ? "Parking/ParkingSnow.gltf" : "Parking/Parking.gltf"), at(-24.0f, 6.0f), 0.0f));
            auto road = scene.CreateEntity("Asphalt");
            auto& transform = road.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(at(0.0f, 0.0f) + glm::vec3(0.0f, 0.1f, 0.0f));
            transform.Scale = { 6.0f, 1.0f, 70.0f };
            road.AddComponent<MeshComponent>(MeshPrimitives::CreateCube()->GetMeshSource());
            auto& material = road.AddComponent<MaterialComponent>().m_Material;
            material.SetBaseColorFactor({ 0.055f, 0.055f, 0.058f, 1.0f });
            material.SetRoughnessFactor(0.9f);
            material.SetMetallicFactor(0.0f);
        }

        struct Hour
        {
            const char* Name;
            u64 Time;
        };
        constexpr Hour kHours[] = { { "Morning", 9 * kHour }, { "HalfPastTen", 10 * kHour + kHour / 2 }, { "Noon", 12 * kHour }, { "Evening", 16 * kHour } };

        void DropForm(TerrainComponent& terrain)
        {
            ASSERT_TRUE(terrain.m_TerrainData && terrain.m_TerrainData->GetForm()) << "the scene's terrain has no form to compare with";
            terrain.m_TerrainData->SetForm(nullptr);
            TArray<Ref<TerrainTile>> tiles;
            terrain.m_Streamer->GetReadyTiles(tiles);
            for (auto& tile : tiles)
                tile->GetTerrainData()->SetForm(nullptr);
            terrain.m_AutoSplatNeedsRebuild = true; // the weights had the form's rock in them, the tiles' too
        }

        TEST(KestrelMountainInGame, OneValleySideAndTheHorizonThroughAClearDay)
        {
            const auto mode = Env::Get("OLO_KESTREL_MOUNTAIN");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_MOUNTAIN=vulkan or gl to capture the mountain";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL mountain look"));

            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            const auto start = ProjectDirectory() / "Assets/Scenes/KestrelStart.olo";
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(Env::Get("OLO_KESTREL_MOUNTAIN_SCENE").value_or(start.string())));
            // The HUD's scripts do not run here, so its canvases would only show placeholders.
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);

            scene->PinGameContent();
            scene->PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });

            // November by default: snow on the heights, bare ground below. 70 is the middle of January.
            u64 day = 6;
            if (const auto wanted = Env::Get("OLO_KESTREL_MOUNTAIN_DAY"))
                day = std::stoull(*wanted);
            std::set<std::string, std::less<>> shots;
            if (const auto wanted = Env::Get("OLO_KESTREL_MOUNTAIN_SHOTS"); wanted && !wanted->empty())
            {
                std::istringstream list(*wanted);
                for (std::string shot; std::getline(list, shot, ',');)
                    shots.insert(shot);
            }
            auto missing = shots;
            const auto nameOf = [](const View& view, const Hour& hour, std::string_view stage)
            { return std::string(view.Name) + "_" + hour.Name + "_" + std::string(stage); };
            const auto isWanted = [&](const View& view, const Hour& hour, std::string_view stage)
            {
                const bool onlyByName = std::string_view(hour.Name) == "HalfPastTen" ||
                                        std::ranges::any_of(kNamedViews, [&view](const View& named)
                                                            { return std::string_view(named.Name) == view.Name; });
                return (shots.empty() && !onlyByName) || shots.contains(nameOf(view, hour, stage));
            };
            // Time passes undrawn: these steps are outside a device frame, where Vulkan drops every upload and
            // dispatch. The trees near the camera and half of the snow map were missing for it.
            const auto advance = [&scene](u64 to)
            {
                scene->SetRenderingEnabled(false);
                AdvanceTo(*scene, to, 0);
                scene->SetRenderingEnabled(true);
            };
            std::string season = day == 6 ? "" : "_Day" + std::to_string(day);
            for (u64 passed = 1; passed <= day; ++passed)
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, passed * kDay, 0));

            scene->SetGridVisible(false);
            scene->SetWorldAxisHelperVisible(false);
            scene->SetLightGizmosVisible(false);
            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            // What the runtime does when it opens a scene: its own render settings, then the
            // project's quality tier.
            SceneTransition::ApplySceneRenderSettings(*scene);
            scene->SetRenderingEnabled(true);
            if (const auto wanted = Env::Get("OLO_KESTREL_MOUNTAIN_PATH"); wanted && !wanted->empty())
            {
                const auto path = TryParseRenderingPath(*wanted);
                ASSERT_TRUE(path) << *wanted;
                Renderer3D::GetRendererSettings().Path = *path;
                Renderer3D::ApplyRendererSettings();
                season += "_" + *wanted;
            }
            std::cout << "[Mountain] preset=" << QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset)
                      << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << " day=" << day << '\n';

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto terrains = scene->GetAllEntitiesWith<TerrainComponent>();
            ASSERT_NE(terrains.begin(), terrains.end());
            Entity ground{ *terrains.begin(), scene.Raw() };
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/mountain";

            const auto shade = Renderer3D::GetRendererSettings().MountainShade;
            EXPECT_NE(shade, MountainShadeQuality::Off);
            // A day for each change that cannot be taken back; the shade is switched within one.
            const std::vector<std::vector<std::string_view>> days{ { "Form", "NoShade" }, { "Rain" }, { "Snowfall" }, { "Overcast" }, { "Bare" }, { "NoForm" } };
            for (sizet later = 0; later < days.size(); ++later)
            {
                // The day's weather is written, not waited for.
                if (later > 0)
                    ASSERT_NO_FATAL_FAILURE(advance((day + later) * kDay));
                const bool rain = days[later].front() == "Rain";
                if (rain)
                    ASSERT_NO_FATAL_FAILURE(BuildSealedGround(*scene, *device.Assets, day != 6));
                const bool falls = rain || days[later].front() == "Snowfall";
                const bool overcast = falls || days[later].front() == "Overcast";
                auto& today = Weather::Find(*scene)->Today;
                today.PrecipitationStartHour = 0;
                today.PrecipitationHours = 24;
                today.Station.TemperatureC = rain ? 14.0f : -6.0f;
                today.Summit.TemperatureC = rain ? 8.0f : -12.0f;
                for (auto* sky : { &today.Station, &today.Summit })
                {
                    sky->PrecipitationMm = falls ? 24.0f : 0.0f;
                    sky->CloudFraction = overcast ? 0.95f : 0.05f;
                }
                if (days[later].front() == "Bare")
                    Renderer3D::GetSnowSettings().Surface.Enabled = false; // the simulation's snow (#2165), on ground and trees
                if (days[later].front() == "NoForm")
                    ASSERT_NO_FATAL_FAILURE(DropForm(ground.GetComponent<TerrainComponent>()));
                for (const Hour& hour : kHours)
                {
                    const auto isWantedNow = [&](const View& view)
                    { return std::ranges::any_of(days[later], [&](std::string_view stage)
                                                 { return isWanted(view, hour, stage); }); };
                    if (std::ranges::none_of(kViews, isWantedNow) && std::ranges::none_of(kGameViews, isWantedNow) && std::ranges::none_of(kNamedViews, isWantedNow) &&
                        !(rain && std::ranges::any_of(kSealedViews, isWantedNow)))
                        continue;
                    const u64 time = (day + later) * kDay + hour.Time;
                    ASSERT_NO_FATAL_FAILURE(advance(time));
                    std::cout << "[Mountain] " << days[later].front() << ' ' << hour.Name << '\n';
                    // The shown sun follows a time jump at a capped pace, and the weather blends in.
                    for (int i = 0; i < 12; ++i)
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             {
                            WinterLook::Present(*scene, 1.0f); // the game's frame hook, which needs an Application
                            scene->OnUpdateRuntime(Timestep{ 1.0f }); }));
                    for (const std::string_view stage : days[later])
                    {
                        Renderer3D::GetRendererSettings().MountainShade = stage == "NoShade" ? MountainShadeQuality::Off : shade;
                        std::vector<View> views(std::begin(kViews), std::end(kViews));
                        views.insert(views.end(), std::begin(kNamedViews), std::end(kNamedViews));
                        // Asked for by name, a game view comes in the other stages too.
                        if (!shots.empty() || (stage != "NoShade" && stage != "Bare" && stage != "NoForm"))
                            views.insert(views.end(), std::begin(kGameViews), std::end(kGameViews));
                        if (rain)
                            views.insert(views.end(), std::begin(kSealedViews), std::end(kSealedViews));
                        for (const View& view : views)
                        {
                            if (!isWanted(view, hour, stage))
                                continue;
                            missing.erase(nameOf(view, hour, stage));
                            glm::vec3 target = view.Target;
                            if (const auto aim = C::GroundHeight(*scene, glm::vec2(target.x, target.z)); aim && target.y < 1.0f)
                                target.y = *aim;
                            glm::vec3 eye = view.EyeFromTarget ? target + view.Eye : view.Eye;
                            const auto floor = C::GroundHeight(*scene, glm::vec2(eye.x, eye.z));
                            ASSERT_TRUE(floor) << view.Name;
                            eye.y = std::max(eye.y, *floor + kClearance);
                            for (int i = 0; i < kWarmupFrames; ++i)
                            {
                                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                                     {
                                    auto& transform = camera.GetComponent<TransformComponent>();
                                    transform.Translation = scene->AbsoluteToRebased(eye);
                                    transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
                                    if (rain)
                                        GuestCrowd::Present(*scene, 1.0f / 60.0f, true); // builds the valley road
                                    WinterLook::Present(*scene, 1.0f / 60.0f);
                                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                            }
                            const auto file = directory / (std::string(view.Name) + "_" + hour.Name + "_" + std::string(stage) + season +
                                                           (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
                            const auto pixels = CaptureUIComposite(file);
                            ASSERT_FALSE(pixels.empty()) << view.Name;
                            const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                            std::cout << "[Mountain] " << file.string() << " mean_luminance=" << luminance << '\n';
                            EXPECT_GT(luminance, 12.0) << view.Name << " is black";
                            EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
                        }
                    }
                }
            }
            for (const std::string& shot : missing)
                ADD_FAILURE() << "OLO_KESTREL_MOUNTAIN_SHOTS names no picture of this test: " << shot;
            Renderer3D::GetRendererSettings().MountainShade = shade;
            Renderer3D::GetSnowSettings().Surface.Enabled = true;
        }
    } // namespace
} // namespace Kestrel::Tests
