// OLO_TEST_LAYER: L6

// The environment look of #2166 as the game shows it, for the owner's judgement: the reference
// spruces and the reference rock face in KestrelStart.olo's own valley, at eye height, 25 m, 500 m and
// 5 km. The crag stands in no scene yet, so the test places it.
// Run in its own process with OLO_KESTREL_ENVIRONMENT=vulkan or gl. Writes PNGs into git-ignored
// OloEditor/assets/tests/visual/environment/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <cmath>
#include <iostream>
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

        void PlaceModel(Scene& scene, EditorAssetManager& assets, const std::string& file, glm::vec3 position, f32 yaw)
        {
            // Imported in memory: the project's registry gets the models once a scene uses them.
            const auto handle = assets.ImportAsset(file);
            ASSERT_NE(static_cast<u64>(handle), 0u) << file;
            const auto model = AssetManager::GetAsset<MeshSource>(handle);
            ASSERT_TRUE(model) << file;
            auto entity = scene.CreateEntity(std::filesystem::path(file).stem().string());
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(position);
            transform.SetRotation(glm::angleAxis(yaw, glm::vec3(0, 1, 0)));
            entity.AddComponent<MeshComponent>(model);
            (void)ModelImporter::EnsureAutoLODGroup(entity);
        }

        TEST(KestrelEnvironmentInGame, SpruceAndCragInTheStartValley)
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

            // The first clear noon of the campaign's own weather.
            bool clear = false;
            for (u64 noon = kNoon; noon < 60 * kDay && !clear; noon += kDay)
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
            const f32 yaw = std::atan2(out.x, out.y);
            const glm::vec2 along{ out.y, -out.x };
            const glm::vec3 crag = groundAt(foot);
            std::cout << "[Environment] crag at " << crag.x << ", " << crag.y << ", " << crag.z << " yaw " << glm::degrees(yaw) << '\n';

            const glm::vec3 up(0, 1, 0);
            const glm::vec3 stand = groundAt(kStand);
            const auto from = [&](glm::vec2 at, f32 above)
            { return groundAt(at) + up * above; };
            const std::vector<View> views{
                { "Stand_1_EyeHeight", from(kStand + glm::vec2(9.0f, 7.0f), 1.7f), stand + up * 6.0f },
                { "Stand_2_25m", from(kStand + glm::vec2(24.0f, 16.0f), 1.7f), stand + up * 9.0f },
                { "Crag_1_EyeHeight", from(foot + out * 9.0f + along * 5.0f, 1.7f), crag + up * 3.2f },
                { "Crag_2_25m", from(foot + out * 27.0f + along * 8.0f, 1.7f), crag + up * 5.0f },
                { "Both_3_500m", crag + up * 230.0f + glm::vec3(out.x, 0, out.y) * 440.0f, 0.5f * (crag + stand) },
                { "Both_4_5km", crag + up * 1500.0f + glm::vec3(out.x, 0, out.y) * 4700.0f, crag },
                { "StartCamera", glm::vec3(362.0f, 570.0f, -1666.0f), glm::vec3(362.0f, 570.0f, -1666.0f) - glm::vec3(0.0f, std::sin(1.0f), std::cos(1.0f)) },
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
            scene->SetRenderingEnabled(true);
            std::cout << "[Environment] preset=" << QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset)
                      << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << '\n';

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/environment";

            const std::string rock = "Assets/Models/Rock/Crag/";
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, rock + "CragWall.gltf", crag, yaw));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, rock + "CragButtress.gltf", groundAt(foot + along * 17.0f), yaw - 0.25f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, rock + "CragOutcrop.gltf", groundAt(foot - along * 20.0f + out * 2.0f), yaw + 0.4f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, rock + "CragBlocks.gltf", groundAt(foot + out * 5.5f + along * 3.0f), yaw));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, rock + "CragBlocks.gltf", groundAt(foot + out * 6.5f - along * 7.0f), yaw + 2.4f));
            for (const View& view : views)
            {
                for (int i = 0; i < kWarmupFrames; ++i)
                {
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(view.Eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                }
                const auto file = directory / (view.Name + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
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
