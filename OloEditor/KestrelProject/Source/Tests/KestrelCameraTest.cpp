// OLO_TEST_LAYER: Functional

// The strategy camera in KESTREL's world (#2205): what the construction records put in its way, and
// that moving it changes nothing the simulation knows. The camera's own rules are the engine's
// (OloEngine/tests/Gameplay/StrategyCameraTest.cpp).

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Presentation/CameraObstacles.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Scene/Components.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    class KestrelCamera : public KestrelSceneTest
    {
      protected:
        KestrelConstructionComponent& Site()
        {
            return m_Scene->CreateEntity("Site").AddComponent<KestrelConstructionComponent>();
        }

        [[nodiscard]] static Construction::Record Building()
        {
            Construction::Record hut;
            hut.Id = 1;
            hut.Kind = Construction::Kind::Building;
            hut.Center = { 100.0f, 503.0f, -200.0f };
            hut.Size = { 12.0f, 6.0f, 8.0f };
            return hut;
        }

        // From (0, 500, 0) to (0, 700, -600), with a tower on the way.
        [[nodiscard]] static Construction::Record Lift()
        {
            Construction::Record lift;
            lift.Id = 2;
            lift.Kind = Construction::Kind::Lift;
            lift.Shape.Points.Add({ 0.0f, 0.0f });
            lift.Shape.Points.Add({ 0.0f, -600.0f });
            lift.Shape.HalfWidth = 3.0f;
            lift.Center = { 0.0f, 500.0f, 0.0f };
            lift.Size = { 6.0f, 0.0f, 600.0f };
            lift.Supports.Add({ 0.0f, 500.0f, 5.0f });
            lift.Supports.Add({ 300.0f, 600.0f, 9.0f });
            lift.Supports.Add({ 600.0f, 700.0f, 6.0f });
            return lift;
        }
    };

    TEST_F(KestrelCamera, BuildingsAndBothStationsAreInItsWayAndNothingElseIs)
    {
        EXPECT_TRUE(CameraObstacles::Collect(*m_Scene).IsEmpty()) << "a scene without a site";
        auto& site = Site();
        site.Records.Add(Building());
        site.Records.Add(Lift());
        auto undone = Building();
        undone.Id = 3;
        undone.Present = false;
        site.Records.Add(undone);
        auto piste = Building();
        piste.Id = 4;
        piste.Kind = Construction::Kind::Trail;
        site.Records.Add(piste);

        const auto obstacles = CameraObstacles::Collect(*m_Scene);
        ASSERT_EQ(obstacles.Num(), 3) << "the hut, the valley station and the top station";
        EXPECT_LT(glm::length(obstacles[0].Center - glm::vec3(100.0f, 503.0f, -200.0f)), 1e-4f);
        EXPECT_LT(glm::length(obstacles[0].HalfSize - glm::vec3(6.0f, 3.0f, 4.0f)), 1e-4f);
        // Each station stands on its ground and reaches over its rope.
        EXPECT_NEAR(obstacles[1].Center.y - obstacles[1].HalfSize.y, 500.0f, 1e-3f);
        EXPECT_GT(obstacles[1].Center.y + obstacles[1].HalfSize.y, 505.0f);
        EXPECT_NEAR(obstacles[2].Center.y - obstacles[2].HalfSize.y, 700.0f, 1e-3f);
        EXPECT_NEAR(obstacles[2].Center.z, -600.0f, 1e-3f);
        EXPECT_LT(obstacles[2].HalfSize.z, 10.0f) << "a station, not the whole line";
    }

    TEST_F(KestrelCamera, TheCameraLearnsOfAChangeOnce)
    {
        auto& site = Site();
        site.Records.Add(Building());
        CameraObstacles::Present(*m_Scene); // no strategy camera in the scene: nothing to do
        auto camera = m_Scene->CreateEntity("Camera");
        camera.AddComponent<CameraComponent>().Camera.SetPerspective(0.8f, 0.5f, 5'000.0f);
        const StrategyCameraSettings limits{ glm::vec2(-100.0f), glm::vec2(100.0f) };
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(*m_Scene, camera.GetUUID(), limits, glm::vec3(0.0f), 0.0f, 1.0f, 100.0f));
        const auto* driver = StrategyCameraDriver::Find(*m_Scene);
        ASSERT_NE(driver, nullptr);
        EXPECT_NE(driver->GetObstacleRevision(), site.Revision);
        CameraObstacles::Present(*m_Scene);
        EXPECT_EQ(driver->GetObstacleRevision(), site.Revision);
        ++site.Revision;
        CameraObstacles::Present(*m_Scene);
        EXPECT_EQ(driver->GetObstacleRevision(), site.Revision);
    }

    // Constitution principle 5: the camera never changes gameplay. One world, once with a camera that
    // flies on every displayed frame of a fast monitor.
    TEST_F(KestrelCamera, FlyingChangesNothingTheSimulationKnows)
    {
        class Flight final : public SceneViewDriver
        {
          public:
            explicit Flight(const UUID camera) : m_Camera(camera) {}
            void StepView(Scene& scene, const f32 frameSeconds) override
            {
                auto& transform = scene.TryGetEntityWithUUID(m_Camera)->GetComponent<TransformComponent>();
                transform.Translation += glm::vec3(300.0f, 20.0f, -150.0f) * frameSeconds;
                transform.SetRotationEuler({ -0.6f, transform.Translation.x * 0.01f, 0.0f });
            }
            [[nodiscard]] UUID GetCamera() const override
            {
                return m_Camera;
            }

          private:
            UUID m_Camera;
        };
        const auto digest = [](const bool flying, const f32 frameSeconds)
        {
            Ref<Scene> scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->CreateEntityWithUUID(UUID(22050000), "World").AddComponent<KestrelSimulationComponent>().WorldSeed = 0xCA11Eull;
            auto camera = scene->CreateEntityWithUUID(UUID(22050001), "Camera");
            camera.AddComponent<CameraComponent>().Primary = true;
            if (flying)
                scene->SetViewDriver(std::make_unique<Flight>(camera.GetUUID()));
            while (scene->GetSimulationTick() < 120)
                scene->OnUpdateRuntimeFixed(Timestep{ frameSeconds }, kStep);
            EXPECT_EQ(scene->GetSimulationTick(), 120u);
            EXPECT_EQ(camera.GetComponent<TransformComponent>().Translation.x > 100.0f, flying);
            return StateDigest::Compute(*scene).ToString();
        };
        EXPECT_EQ(digest(true, 1.0f / 144.0f), digest(false, kStep));
    }
} // namespace Kestrel::Tests
