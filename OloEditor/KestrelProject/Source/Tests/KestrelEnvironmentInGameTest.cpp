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

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Weather/KestrelWeather.h"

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

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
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
        constexpr int kWarmupFrames = 90; // sky bake, terrain pages, clouds and foliage settle

        // A 44 degree slope of the valley with level ground at its foot, facing the winter sun.
        constexpr glm::vec2 kCragSite{ 498.0f, -1602.0f };
        // The edge of the start clearing.
        constexpr glm::vec2 kStand{ 322.0f, -1790.0f };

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
                    if (glm::length(down) < 1.1f)
                        continue;
                    const glm::vec3 normal = glm::normalize(glm::vec3(down.x, 1.0f, down.y));
                    const f32 facing = glm::dot(normal, toSun);
                    if (facing > best && lit(groundAt({ x, z }), toSun))
                    {
                        best = facing;
                        sunnyRock = { x, z };
                    }
                    const f32 shown = glm::dot(normal, shownSun);
                    if (shown > 0.1f && shown < grazing && lit(groundAt({ x, z }), shownSun))
                    {
                        grazing = shown;
                        backlitRock = { x, z };
                    }
                }
            }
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
            const std::vector<View> views{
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
            }
        }
    } // namespace
} // namespace Kestrel::Tests
