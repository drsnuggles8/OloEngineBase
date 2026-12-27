// OLO_TEST_LAYER: L6

// The environment look of #2166 as the game shows it, for the owner's judgement: the reference
// spruces and the rock faces in KestrelStart.olo's own valley, at eye height, 25 m, 500 m and 5 km.
// Run in its own process with OLO_KESTREL_ENVIRONMENT=vulkan or gl. Writes PNGs into git-ignored
// OloEditor/assets/tests/visual/environment/.
// OLO_KESTREL_ENVIRONMENT_SHOTS=name,name takes only those views; OLO_KESTREL_ENVIRONMENT_TIMES=1 also prints
// the median GPU time of the frame and of its dearest passes (run it alone on the GPU).
// OLO_KESTREL_ENVIRONMENT_PATH=ForwardPlus or Deferred draws them on that path and says so in the file name.
// OLO_KESTREL_ENVIRONMENT_DAY=25 waits for the first clear noon from that day on, for snow on the ground,
// and OLO_KESTREL_ENVIRONMENT_HOUR=17 takes that hour in place of noon, for a low sun.
// OLO_KESTREL_ENVIRONMENT_TILES=1 fails a view in which snow ends in straight lines at the borders of
// the snowpack's 250 m tiles (#2240): DAY=235 with Backlit_1_340m, DAY=45 with Both_4_5km.
// OLO_KESTREL_ENVIRONMENT_OUTCROPS=0.0025 plants RockOutcrop at that density where the scene has its large
// RockBlocks, and adds the views Outcrop_*; =0 only adds the views, to compare the same places without it.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelMicroclimate.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Asset/AssetManager/EditorAssetManager.h"
#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Debug/GPUPassTimerPool.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainForm.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;

        constexpr u64 kDay = 24 * 3600;
        constexpr u64 kNoon = 12 * 3600;
        constexpr f64 kTileStepLimit = 12.0; // of 255. With flat tiles (#2240) June shows 39 and December 16, spread ones 0 and 7
        constexpr int kWarmupFrames = 90;    // sky bake, terrain pages, clouds and foliage settle

        // A 44 degree slope of the valley with level ground at its foot, facing the winter sun.
        constexpr glm::vec2 kCragSite{ 498.0f, -1602.0f };
        // The edge of the start clearing.
        constexpr glm::vec2 kStand{ 322.0f, -1790.0f };

        // Puts whole rock faces in place of the scene's large blocks and returns where they stand. With `density` 0 the
        // scene stays as it is, and the places are those of a density of 0.0025.
        TArray<FoliagePlacement::Placement> PlantOutcrops(Scene& scene, f32 density)
        {
            TArray<FoliagePlacement::Placement> places;
            for (const auto entity : scene.GetAllEntitiesWith<FoliageComponent, TerrainComponent>())
            {
                Entity owner{ entity, &scene };
                auto& layers = owner.GetComponent<FoliageComponent>().m_Layers;
                const auto& terrain = owner.GetComponent<TerrainComponent>();
                for (i32 i = 0; i < layers.Num(); ++i)
                {
                    const bool first = layers[i].Name == "RockBlocks";
                    if (!first && layers[i].Name != "RockBlocksMirror")
                        continue;
                    FoliageLayer outcrop = layers[i];
                    outcrop.Name = "RockOutcrop";
                    outcrop.MeshPath = "Assets/Models/Rock/Bands/RockOutcrop.gltf";
                    outcrop.NormalMapPath = "Assets/Models/Rock/Bands/RockOutcrop_Normal.jpg";
                    outcrop.Density = first ? (density > 0.0f ? density : 0.0025f) : 0.0f;
                    outcrop.MinSlopeAngle = 42.0f;
                    outcrop.MinScale = 0.8f;
                    outcrop.MaxScale = 1.5f;
                    if (first)
                    {
                        EXPECT_TRUE(terrain.m_Material && terrain.m_Material->HasCPUSplatmaps()) << "without the ground's weights rock stands in meadows";
                        FoliagePlacement::GenerateLayer(outcrop, static_cast<u32>(i), terrain.m_TerrainData->GetHeightData(), terrain.m_TerrainData->GetResolution(),
                                                        FoliagePlacement::SnapshotMasks(terrain.m_Material.get(), terrain.m_TerrainData.get()), terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale, places);
                        const glm::vec3 corner = scene.RebasedToAbsolute(owner.GetComponent<TransformComponent>().Translation);
                        for (auto& place : places)
                            place.m_Row.PositionScale += glm::vec4(corner, 0.0f);
                    }
                    if (density > 0.0f)
                        layers[i] = outcrop;
                }
                if (density > 0.0f)
                    owner.GetComponent<FoliageComponent>().m_NeedsRebuild = true;
            }
            return places;
        }

        struct View
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        // Every frame is counted once: a result arrives a few frames after its frame.
        struct GpuTimes
        {
            u64 LastFrame = 0;
            std::map<std::string, std::vector<f64>> Milliseconds;

            void Take()
            {
                const auto timings = GPUPassTimerPool::GetInstance().GetLastFrameTimings();
                if (timings.FrameNumber <= LastFrame || timings.IsStale() || !timings.Frame.IsValid())
                    return;
                LastFrame = timings.FrameNumber;
                Milliseconds["(frame)"].push_back(timings.Frame.GpuMs);
                for (const auto& pass : timings.Passes)
                {
                    if (pass.IsValid())
                        Milliseconds[pass.Name.ToStdString()].push_back(pass.Sample.GpuMs);
                }
            }

            void Print(const std::string& view)
            {
                std::vector<std::pair<f64, std::string>> medians;
                for (auto& [name, values] : Milliseconds)
                {
                    std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2));
                    medians.emplace_back(values[values.size() / 2], name + " n=" + std::to_string(values.size()));
                }
                std::ranges::sort(medians, std::greater{});
                for (sizet i = 0; i < std::min<sizet>(medians.size(), 24); ++i)
                    std::cout << "[Times] " << view << ' ' << medians[i].first << " ms " << medians[i].second << '\n';
            }
        };

        // How much the brightness of a picture changes, up or down, across the side between two of the
        // snowpack's tiles and across lines through the middles of the same two tiles. Only sides between
        // tiles that differ count, each by its mean over 250 m, so trees and rocks cancel out along it.
        // Snow that ends at a side makes the step there and none in the middles.
        // Only the mean over the sides tells: single ones reach an excess of 66 in a good December picture too.
        struct TileSteps
        {
            f64 AtSides = 0.0;
            f64 AtMiddles = 0.0;
            f64 Excess = 0.0; // of each side over its own middles, 0 for one without, so that none hides another
            i32 Sides = 0;
        };

        TileSteps MeasureTileSteps(const Scene& scene, const std::vector<u8>& pixels, const View& view, const glm::mat4& projection)
        {
            const auto& terrain = *Weather::Find(scene)->Microclimate;
            const glm::mat4 toClip = projection * glm::lookAt(view.Eye, view.Target, glm::vec3(0, 1, 0));
            // The terrain's frame: absolute metres to UV is affine.
            const auto uvAt = [&](glm::vec2 at)
            { return Weather::TerrainUV(terrain, at).value_or(glm::vec2(-1.0f)); };
            constexpr f32 kProbe = 1000.0f;
            const glm::vec2 centre = uvAt(glm::vec2(0.0f));
            const glm::vec2 metresPerUV = kProbe / glm::vec2(uvAt({ kProbe, 0.0f }).x - centre.x, uvAt({ 0.0f, kProbe }).y - centre.y);
            const auto brightness = [&](glm::vec2 uv) -> std::optional<f64>
            {
                const glm::vec2 at = (uv - centre) * metresPerUV;
                const auto height = C::GroundHeight(scene, at);
                if (!height)
                    return std::nullopt;
                const glm::vec3 ground(at.x, *height, at.y);
                const glm::vec4 clip = toClip * glm::vec4(ground, 1.0f);
                if (clip.w <= 1.0f || std::abs(clip.x) > 0.97f * clip.w || std::abs(clip.y) > 0.97f * clip.w)
                    return std::nullopt;
                const glm::vec3 toEye = view.Eye - ground;
                for (f32 t = 0.03f; t < 1.0f; t += 0.03f)
                {
                    const glm::vec3 ray = ground + toEye * t;
                    const auto between = C::GroundHeight(scene, { ray.x, ray.z });
                    if (between && *between > ray.y)
                        return std::nullopt;
                }
                const auto px = static_cast<i32>((clip.x / clip.w * 0.5f + 0.5f) * static_cast<f32>(kCaptureWidth));
                const auto py = static_cast<i32>((0.5f - clip.y / clip.w * 0.5f) * static_cast<f32>(kCaptureHeight));
                f64 sum = 0.0;
                for (i32 y = py - 1; y <= py + 1; ++y)
                    for (i32 x = px - 1; x <= px + 1; ++x)
                    {
                        const u8* pixel = &pixels[(static_cast<sizet>(y) * kCaptureWidth + static_cast<sizet>(x)) * 4];
                        sum += 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
                    }
                return sum / 9.0;
            };
            constexpr i32 kSamples = 12;
            constexpr f32 kTile = 1.0f / static_cast<f32>(Snow::kTiles);
            constexpr f32 kAcross = 0.2f * kTile; // 50 m to either side
            const auto acrossLine = [&](bool alongX, f32 line, i32 tile) -> std::optional<f64>
            {
                f64 step = 0.0;
                i32 seen = 0;
                for (i32 i = 0; i < kSamples; ++i)
                {
                    const f32 along = (static_cast<f32>(tile) + (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kSamples)) * kTile;
                    const f32 middle = line * kTile;
                    const auto a = brightness(alongX ? glm::vec2(along, middle - kAcross) : glm::vec2(middle - kAcross, along));
                    const auto b = brightness(alongX ? glm::vec2(along, middle + kAcross) : glm::vec2(middle + kAcross, along));
                    if (!a || !b)
                        continue;
                    step += *b - *a;
                    ++seen;
                }
                return seen >= kSamples / 2 ? std::optional(step / seen) : std::nullopt;
            };
            // How white a tile is: snow in its trees, and snow enough to cover its ground.
            const auto& field = *Snow::Find(scene);
            const auto white = [&](i32 x, i32 z)
            {
                const auto cell = SnowSurfaceMap::Encode(WinterLook::Look(field.Grid[z * Snow::kTiles + x].Snow, 0, 0));
                return static_cast<i32>(cell.Canopy) + std::min(255, 4 * static_cast<i32>(cell.Depth));
            };
            TileSteps result;
            for (const bool alongX : { false, true })
                for (i32 line = 1; line < Snow::kTiles; ++line)
                    for (i32 tile = 0; tile < Snow::kTiles; ++tile)
                    {
                        const i32 more = alongX ? white(tile, line) - white(tile, line - 1) : white(line, tile) - white(line - 1, tile);
                        if (std::abs(more) < 60)
                            continue;
                        const auto side = acrossLine(alongX, static_cast<f32>(line), tile);
                        const auto before = acrossLine(alongX, static_cast<f32>(line) - 0.5f, tile);
                        const auto after = acrossLine(alongX, static_cast<f32>(line) + 0.5f, tile);
                        if (!side || !before || !after)
                            continue;
                        const f64 atSide = std::abs(*side);
                        const f64 atMiddles = 0.5 * (std::abs(*before) + std::abs(*after));
                        result.AtSides += atSide;
                        result.AtMiddles += atMiddles;
                        result.Excess += std::max(atSide - atMiddles, 0.0);
                        ++result.Sides;
                    }
            if (result.Sides > 0)
            {
                result.AtSides /= result.Sides;
                result.AtMiddles /= result.Sides;
                result.Excess /= result.Sides;
            }
            return result;
        }

        TEST(KestrelEnvironmentInGame, SpruceAndRockInTheStartValley)
        {
            const auto mode = Env::Get("OLO_KESTREL_ENVIRONMENT");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_ENVIRONMENT=vulkan or gl to capture the environment in the start valley";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL environment in the start valley"));

            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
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

            const auto groundAt = [&](glm::vec2 at)
            {
                const auto ground = C::GroundHeight(*scene, at);
                EXPECT_TRUE(ground) << at.x << ", " << at.y;
                return glm::vec3(at.x, ground.value_or(0.0f), at.y);
            };

            // The first clear noon of the campaign's own weather, from day OLO_KESTREL_ENVIRONMENT_DAY on.
            const u64 firstDay = std::stoull(Env::Get("OLO_KESTREL_ENVIRONMENT_DAY").value_or("0"));
            const auto hour = Env::Get("OLO_KESTREL_ENVIRONMENT_HOUR");
            const u64 timeOfDay = hour ? std::stoull(*hour) * 3600 : kNoon;
            bool clear = false;
            for (u64 noon = timeOfDay + firstDay * kDay; noon < (firstDay + 60) * kDay && !clear; noon += kDay)
            {
                if (noon <= Clock::Now(*scene))
                    continue;
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, noon, 0));
                const auto sky = Weather::Sample(*scene, groundAt(kStand));
                ASSERT_TRUE(sky);
                clear = sky->CloudFraction < 0.25f && Climate::Kind(*sky) == Climate::Precipitation::None;
            }
            ASSERT_TRUE(clear) << "no clear noon in the first 60 days";
            // The shown sun follows a time jump at a capped pace, and the weather blends in.
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f });

            // Downhill at the crag's site, then to where the slope meets the level ground.
            const auto downhillAt = [&](glm::vec2 at, f32 reach)
            {
                const f32 dx = groundAt(at + glm::vec2(reach, 0)).y - groundAt(at - glm::vec2(reach, 0)).y;
                const f32 dz = groundAt(at + glm::vec2(0, reach)).y - groundAt(at - glm::vec2(0, reach)).y;
                return -glm::vec2(dx, dz) / (2.0f * reach); // its length is the tangent of the slope
            };
            const glm::vec2 out = glm::normalize(downhillAt(kCragSite, 8.0f));
            glm::vec2 foot = kCragSite;
            for (int i = 0; i < 40 && glm::length(downhillAt(foot, 4.0f)) > 0.45f; ++i)
                foot += out;
            foot -= out * 1.5f;
            const glm::vec2 along{ out.y, -out.x };
            const glm::vec3 crag = groundAt(foot);
            std::cout << "[Environment] crag at " << crag.x << ", " << crag.y << ", " << crag.z << '\n';

            // The steep face the scene's authored sun shines on most squarely, with no mountain between:
            // the same rock on every day and at every hour.
            glm::vec3 toSun(0, 1, 0);
            f32 brightest = 0.0f; // the moon is a directional light too
            for (const auto entity : scene->GetAllEntitiesWith<DirectionalLightComponent>())
            {
                const auto& light = Entity{ entity, scene.Raw() }.GetComponent<DirectionalLightComponent>();
                if (light.m_Intensity <= brightest)
                    continue;
                brightest = light.m_Intensity;
                toSun = -glm::normalize(light.m_Direction);
            }
            const auto lit = [&](glm::vec3 at, glm::vec3 toLight)
            {
                for (f32 reach = 30.0f; reach < 2500.0f; reach *= 1.15f)
                {
                    const glm::vec3 ray = at + toLight * reach;
                    const auto ground = C::GroundHeight(*scene, { ray.x, ray.z });
                    if (ground && *ground > ray.y) // none past the edge of the valley
                        return false;
                }
                return true;
            };
            // Not every steep slope is rock: the terrain's own map says which is (#2173).
            const auto rockAt = [&](glm::vec2 at)
            {
                for (const auto entity : scene->GetAllEntitiesWith<TerrainComponent>())
                {
                    Entity owner{ entity, scene.Raw() };
                    auto& terrain = owner.GetComponent<TerrainComponent>();
                    const auto form = terrain.m_TerrainData ? terrain.m_TerrainData->LoadForm(terrain.m_HeightScale) : nullptr;
                    const glm::vec3 corner = scene->RebasedToAbsolute(owner.GetComponent<TransformComponent>().Translation);
                    if (form)
                        return form->SharesAt((at.x - corner.x) / terrain.m_WorldSizeX, (at.y - corner.z) / terrain.m_WorldSizeZ).x;
                }
                return 0.0f;
            };
            glm::vec2 sunnyRock = kCragSite;
            f32 best = 0.0f;
            // The steep face the sun of the hour only just reaches, from behind.
            TimeOfDaySystem::Apply(*scene);
            glm::vec3 shownSun = toSun;
            for (const auto entity : scene->GetAllEntitiesWith<TimeOfDayComponent>())
                shownSun = Entity{ entity, scene.Raw() }.GetComponent<TimeOfDayComponent>().m_SunDirection;
            glm::vec2 backlitRock = kCragSite;
            f32 grazing = 1.0f;
            for (f32 z = -4000.0f; z <= 4000.0f; z += 50.0f)
            {
                for (f32 x = -4000.0f; x <= 4000.0f; x += 50.0f)
                {
                    const glm::vec2 down = downhillAt({ x, z }, 20.0f);
                    const f32 steep = glm::length(down);
                    if (steep < 0.9f)
                        continue;
                    const glm::vec3 normal = glm::normalize(glm::vec3(down.x, 1.0f, down.y));
                    const f32 facing = glm::dot(normal, toSun);
                    if (facing > best && rockAt({ x, z }) > 0.7f && lit(groundAt({ x, z }), toSun))
                    {
                        best = facing;
                        sunnyRock = { x, z };
                    }
                    const f32 shown = glm::dot(normal, shownSun);
                    if (steep >= 1.1f && shown > 0.1f && shown < grazing && lit(groundAt({ x, z }), shownSun))
                    {
                        grazing = shown;
                        backlitRock = { x, z };
                    }
                }
            }
            ASSERT_GT(best, 0.0f) << "no rock in the sun";
            const glm::vec2 sunnyOut = glm::normalize(downhillAt(sunnyRock, 20.0f));
            const glm::vec3 sunny = groundAt(sunnyRock);
            std::cout << "[Environment] sunny rock at " << sunny.x << ", " << sunny.y << ", " << sunny.z << " facing the sun by " << best << " at a height of " << toSun.y << '\n';

            const glm::vec3 backlit = groundAt(backlitRock);
            const glm::vec3 backlitView = glm::normalize(glm::vec3(-shownSun.x, 0.45f * glm::length(glm::vec2(shownSun.x, shownSun.z)), -shownSun.z));
            std::cout << "[Environment] backlit rock at " << backlit.x << ", " << backlit.y << ", " << backlit.z << " facing the sun by " << grazing << " at a height of " << shownSun.y << '\n';

            const glm::vec3 up(0, 1, 0);
            const glm::vec3 stand = groundAt(kStand);
            const glm::vec3 rockView = glm::normalize(glm::vec3(sunnyOut.x + 0.3f * sunnyOut.y, 0.45f, sunnyOut.y - 0.3f * sunnyOut.x));
            const auto from = [&](glm::vec2 at, f32 above)
            { return groundAt(at) + up * above; };
            std::vector<View> views{
                { "Stand_1_EyeHeight", from(kStand + glm::vec2(9.0f, 7.0f), 1.7f), stand + up * 6.0f },
                { "Stand_2_25m", from(kStand + glm::vec2(24.0f, 16.0f), 1.7f), stand + up * 9.0f },
                { "Crag_1_EyeHeight", from(foot + out * 9.0f + along * 5.0f, 1.7f), crag + up * 3.2f },
                { "Crag_2_25m", from(foot + out * 27.0f + along * 8.0f, 1.7f), crag + up * 5.0f },
                { "Both_3_500m", crag + up * 230.0f + glm::vec3(out.x, 0, out.y) * 440.0f, 0.5f * (crag + stand) },
                { "Both_4_5km", crag + up * 1500.0f + glm::vec3(out.x, 0, out.y) * 4700.0f, crag },
                { "Both_5_2500m", crag + up * 750.0f + glm::vec3(out.x, 0, out.y) * 2380.0f, crag },
                { "Rock_1_Near", from(sunnyRock + sunnyOut * 34.0f + glm::vec2(sunnyOut.y, -sunnyOut.x) * 14.0f, 22.0f), sunny },
                { "Rock_2_150m", sunny + up * 45.0f + glm::vec3(sunnyOut.x, 0, sunnyOut.y) * 140.0f + glm::vec3(sunnyOut.y, 0, -sunnyOut.x) * 40.0f, sunny },
                // Either side of the rock's hand-over from mesh to far picture, 357 to 420 m.
                { "Rock_3_340m", sunny + rockView * 340.0f, sunny },
                { "Rock_4_440m", sunny + rockView * 440.0f, sunny },
                { "Backlit_1_340m", backlit + backlitView * 340.0f, backlit },
                { "Backlit_2_440m", backlit + backlitView * 440.0f, backlit },
                { "StartCamera", FirstDescent::kOverlook, FirstDescent::OverlookTarget() },
            };

            scene->SetGridVisible(false);
            scene->SetWorldAxisHelperVisible(false);
            scene->SetLightGizmosVisible(false);
            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            // What the runtime does when it opens a scene: its own render settings, then the
            // project's quality tier.
            SceneTransition::ApplySceneRenderSettings(*scene);
            const std::string path = Env::Get("OLO_KESTREL_ENVIRONMENT_PATH").value_or("");
            if (!path.empty())
            {
                ASSERT_TRUE(path == "ForwardPlus" || path == "Deferred") << path;
                Renderer3D::GetRendererSettings().Path = path == "Deferred" ? RenderingPath::Deferred : RenderingPath::ForwardPlus;
                Renderer3D::ApplyRendererSettings();
            }
            scene->SetRenderingEnabled(true);
            std::cout << "[Environment] preset=" << QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset)
                      << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << '\n';

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/environment";

            if (const auto outcrops = Env::Get("OLO_KESTREL_ENVIRONMENT_OUTCROPS"))
            {
                // The rock's own places are known once the ground has been drawn.
                for (int i = 0; i < kWarmupFrames; ++i)
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]() { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                const auto places = PlantOutcrops(*scene, std::stof(*outcrops));
                std::cout << "[Environment] " << places.Num() << " outcrops\n";
                // The one the sun shines on most squarely.
                const FoliagePlacement::Placement* shown = nullptr;
                f32 most = -1.0f;
                for (const auto& place : places)
                {
                    const glm::vec3 at(place.m_Row.PositionScale);
                    const f32 turn = place.m_Row.RotationHeight.x;
                    const f32 facing = glm::dot(glm::vec3(-std::sin(turn), 0.0f, std::cos(turn)), shownSun);
                    EXPECT_NEAR(groundAt({ at.x, at.z }).y, at.y, 3.0f) << "an outcrop is not where the ground is";
                    if (facing > most && lit(at, shownSun))
                    {
                        most = facing;
                        shown = &place;
                    }
                }
                ASSERT_TRUE(shown) << "no outcrop in the sun";
                const glm::vec3 at(shown->m_Row.PositionScale);
                const f32 turn = shown->m_Row.RotationHeight.x;
                const glm::vec3 away(-std::sin(turn), 0.0f, std::cos(turn));
                const glm::vec3 beside(away.z, 0.0f, -away.x);
                std::cout << "[Environment] outcrop at " << at.x << ", " << at.y << ", " << at.z << " scale " << shown->m_Row.PositionScale.w << '\n';
                views.push_back({ "Outcrop_1_12m", at + away * 12.0f + beside * 5.0f + up * 3.0f, at + up * 4.0f });
                views.push_back({ "Outcrop_2_50m", at + away * 48.0f + beside * 14.0f + up * 6.0f, at + up * 4.0f });
                views.push_back({ "Outcrop_3_Valley", at + away * 620.0f - beside * 90.0f + up * 90.0f, at });
                views.push_back({ "Outcrop_4_Above", at + away * 14.0f - beside * 12.0f + up * 19.0f, at + up * 5.0f });
            }

            const std::string only = "," + Env::Get("OLO_KESTREL_ENVIRONMENT_SHOTS").value_or("") + ",";
            const bool timed = Env::Get("OLO_KESTREL_ENVIRONMENT_TIMES").value_or("") == "1";
            constexpr int kTimedFrames = 60;
            for (const View& view : views)
            {
                if (only != ",," && !only.contains("," + view.Name + ","))
                    continue;
                GpuTimes times;
                for (int i = 0; i < kWarmupFrames + (timed ? kTimedFrames : 0); ++i)
                {
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(view.Eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                        WinterLook::Present(*scene, 1.0f / 60.0f);
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                    if (timed && i >= kWarmupFrames)
                        times.Take();
                }
                if (timed)
                    times.Print(view.Name);
                const auto file = directory / (view.Name + (path.empty() ? "" : "_" + path) + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
                const auto pixels = CaptureUIComposite(file);
                ASSERT_FALSE(pixels.empty()) << view.Name;
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[Environment] " << file.string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 20.0) << view.Name << " is black";
                EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
                if (Env::Get("OLO_KESTREL_ENVIRONMENT_TILES").value_or("") == "1")
                {
                    const auto steps = MeasureTileSteps(*scene, pixels, view, camera.GetComponent<CameraComponent>().Camera.GetProjection());
                    std::cout << "[Environment] " << view.Name << " brightness step at " << steps.Sides << " tile sides " << steps.AtSides
                              << ", through the tiles' middles " << steps.AtMiddles << ", excess " << steps.Excess << '\n';
                    EXPECT_GE(steps.Sides, 3) << view.Name << " shows too few tiles";
                    EXPECT_LT(steps.Excess, kTileStepLimit) << view.Name << ": snow ends at the borders of the tiles";
                }
            }
        }
    } // namespace
} // namespace Kestrel::Tests
