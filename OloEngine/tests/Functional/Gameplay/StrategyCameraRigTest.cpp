#include "OloEnginePCH.h"

// OLO_TEST_LAYER: Functional
//
// The strategy camera (#2205) on KESTREL's real mountain, and through a scene's frame: its rules
// over ground given by a formula, and what the player's hands mean, are Gameplay/StrategyCameraTest.cpp.
#include "Functional/FunctionalTest.h"
#include "Rendering/PropertyTests/RendererAttachedTest.h"
#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"
#include "OloEngine/Gameplay/Strategy/StrategyCameraRig.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Physics3D/SceneQueries.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "TestPaths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <glm/gtc/quaternion.hpp>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace OloEngine::Functional
{
    namespace
    {
        [[nodiscard]] StrategyCameraWorld WorldOf(JoltScene& physics, const StrategyCameraRig& rig)
        {
            StrategyCameraWorld world;
            world.Ground = [&physics, &rig](const glm::vec2 xz, const f32 radius)
            { return QueryStrategyGround(physics, xz, radius, rig.GetSettings().GroundBottom, rig.GetSettings().GroundTop); };
            world.Ray = [&physics](const glm::vec3 origin, const glm::vec3 direction)
            { return QueryStrategyRay(physics, origin, direction); };
            return world;
        }
    } // namespace

    class StrategyCameraRigTest : public FunctionalTest
    {
      protected:
        void BuildScene() override
        {
            // The terrain KESTREL ships (KestrelStart.olo, #1732): the real
            // GLO-30 valley, 10 x 10 km, relief to 1444 m above the entity.
            // An absolute path resolves as it is, without the project.
            auto mountain = GetScene().CreateEntity("Mountain");
            mountain.GetComponent<TransformComponent>().Translation = { -5000.0f, 0.0f, -5000.0f };
            auto& terrain = mountain.AddComponent<TerrainComponent>();
            terrain.m_HeightmapPath = (std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject" / "Assets" /
                                       "Terrain" / "SliceValley" / "SliceValley_Height.png")
                                          .generic_string();
            terrain.m_WorldSizeX = 10000.0f;
            terrain.m_WorldSizeZ = 10000.0f;
            terrain.m_HeightScale = 1500.0f;
            EnablePhysics3D();
        }
    };

    TEST_F(StrategyCameraRigTest, SweepsFromTwentyMetresToMassifWithNearPlaneAboveTerrain)
    {
        auto* physics = GetScene().GetPhysicsScene();
        ASSERT_NE(physics, nullptr);
        constexpr f32 dt = 1.0f / 60.0f;
        constexpr f32 nearClip = 0.5f;
        constexpr f32 halfHeight = 0.2071068f; // near * tan(vertical FOV/2) for 45 degrees
        constexpr f32 halfWidth = halfHeight * 16.0f / 9.0f;
        StrategyCameraLens lens;
        lens.NearRadius = glm::length(glm::vec3(halfWidth, halfHeight, nearClip));
        const StrategyCameraSettings settings{ { -4990.0f, -4990.0f }, { 4990.0f, 4990.0f } };
        StrategyCameraRig rig;
        const auto initialHeight = QueryStrategyGround(*physics, { 0.0f, 0.0f }, 0.0f, settings.GroundBottom, settings.GroundTop);
        ASSERT_TRUE(initialHeight.has_value());
        // Placed under the ground, so the first frame has to bring it out.
        rig.LookFrom(settings, { 0.0f, *initialHeight - 30.0f, 0.0f }, 0.0f, glm::radians(55.0f), 20.0f);
        const auto world = WorldOf(*physics, rig);
        unsigned onMountain = 0;
        f32 minClearance = std::numeric_limits<f32>::max();
        const std::array<glm::vec3, 5> nearPoints{
            glm::vec3{ 0.0f, 0.0f, -nearClip },
            glm::vec3{ -halfWidth, -halfHeight, -nearClip },
            glm::vec3{ -halfWidth, halfHeight, -nearClip },
            glm::vec3{ halfWidth, -halfHeight, -nearClip },
            glm::vec3{ halfWidth, halfHeight, -nearClip }
        };

        for (int frame = 0; frame < 360; ++frame)
        {
            StrategyCameraIntent intent;
            intent.PanRate = frame < 280 ? glm::vec2(0.2f, 0.2f) : glm::vec2(0.0f);
            intent.TurnRate = 0.48f;
            intent.ZoomRate = frame >= 90 && frame < 280 ? 2.5f : 0.0f;
            const auto pose = rig.Step(dt, intent, lens, world);
            const glm::quat rotation(pose.Rotation);
            for (const auto& local : nearPoints)
            {
                const glm::vec3 point = pose.Position + rotation * local;
                SceneQueryHit hit;
                if (!physics->CastRay(RayCastInfo({ point.x, 2000.0f, point.z }, { 0.0f, -1.0f, 0.0f }, 2100.0f), hit))
                    continue;
                ++onMountain;
                minClearance = std::min(minClearance, point.y - hit.m_Position.y);
            }
        }

        EXPECT_GT(onMountain, 600u);
        EXPECT_GT(minClearance, 0.5f);
        EXPECT_GT(rig.GetDistance(), 0.5f * settings.MaxDistance);
        RecordProperty("near_plane_points_over_terrain", std::to_string(onMountain));
        RecordProperty("minimum_near_plane_clearance_m", std::to_string(minClearance));
    }

    // The rules of Gameplay/StrategyCameraTest.cpp, over the ground the player sees.
    TEST_F(StrategyCameraRigTest, ThePlaceUnderThePointerStaysThereOnTheRealMountain)
    {
        auto* physics = GetScene().GetPhysicsScene();
        ASSERT_NE(physics, nullptr);
        const StrategyCameraSettings settings{ { -4990.0f, -4990.0f }, { 4990.0f, 4990.0f } };
        const StrategyCameraLens lens;
        const glm::vec2 pointer{ 0.3f, 0.6f };
        f64 worst = 0.0;
        for (const f32 distance : { 60.0f, 500.0f, 3'000.0f })
        {
            for (const glm::vec2 at : { glm::vec2(362.0f, -1936.0f), glm::vec2(1'500.0f, 800.0f), glm::vec2(-2'200.0f, -600.0f) })
            {
                StrategyCameraRig rig;
                const auto height = QueryStrategyGround(*physics, at, 0.0f, settings.GroundBottom, settings.GroundTop);
                ASSERT_TRUE(height);
                rig.LookFrom(settings, { at.x, *height, at.y }, 0.7f, 1.0f, distance);
                const auto world = WorldOf(*physics, rig);
                const auto measure = [&](const glm::dvec3& held)
                {
                    const glm::dvec2 off = StrategyCameraRig::Project(rig.GetPose(), lens, held) - glm::dvec2(pointer);
                    worst = std::max(worst, glm::length(off * glm::dvec2(3'840.0, 2'160.0)));
                };
                (void)rig.Step(1.0f / 60.0f, { .Pointer = pointer, .Gesture = StrategyCameraGesture::Turn }, lens, world);
                ASSERT_TRUE(rig.GetAnchor());
                const glm::dvec3 held = *rig.GetAnchor();
                for (u32 i = 0; i < 90; ++i)
                {
                    StrategyCameraIntent intent{ .Pointer = pointer, .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.02f, i < 45 ? -0.01f : 0.008f } };
                    intent.WheelZoom = i % 9 == 0 ? (i < 45 ? -0.22f : 0.22f) : 0.0f;
                    (void)rig.Step(1.0f / 60.0f, intent, lens, world);
                    measure(held);
                }
            }
        }
        EXPECT_LT(worst, 2.0);
        RecordProperty("worst_pixels_at_4k", std::to_string(worst));
    }

    TEST_F(StrategyCameraRigTest, FocusAndClearanceFollowARebase)
    {
        auto* physics = GetScene().GetPhysicsScene();
        ASSERT_NE(physics, nullptr);
        const StrategyCameraSettings settings{ { -4990.0f, -4990.0f }, { 4990.0f, 4990.0f } };
        const auto initialHeight = QueryStrategyGround(*physics, { 12.0f, 32.0f }, 0.0f, settings.GroundBottom, settings.GroundTop);
        ASSERT_TRUE(initialHeight.has_value());
        StrategyCameraRig rig;
        rig.LookFrom(settings, { 12.0f, *initialHeight - 30.0f, 32.0f }, 0.3f, glm::radians(55.0f), 20.0f);
        rig.FollowOrigin(GetScene().GetWorldOrigin());
        constexpr f32 dt = 1.0f / 60.0f;
        const StrategyCameraLens lens;
        // In the middle of a turn, so the held place has to move along too.
        const StrategyCameraIntent turn{ .Pointer = { 0.4f, 0.6f }, .Gesture = StrategyCameraGesture::Turn, .Turn = { 0.02f, 0.01f } };
        (void)rig.Step(dt, turn, lens, WorldOf(*physics, rig));
        StrategyCameraRig unshifted = rig;
        const auto withoutRebase = unshifted.Step(dt, turn, lens, WorldOf(*physics, unshifted));

        constexpr glm::vec3 shift{ -3072.0f, 128.0f, 1024.0f };
        GetScene().RebaseOrigin(shift);
        rig.FollowOrigin(GetScene().GetWorldOrigin());
        // Sampling the same origin on another frame must not apply a second shift.
        rig.FollowOrigin(GetScene().GetWorldOrigin());
        const auto withRebase = rig.Step(dt, turn, lens, WorldOf(*physics, rig));

        EXPECT_LT(glm::length(withRebase.Position - (withoutRebase.Position + shift)), 0.02f);
        EXPECT_LT(glm::length(withRebase.Rotation - withoutRebase.Rotation), 0.001f);
        EXPECT_FLOAT_EQ(rig.GetSettings().MinFocus.x, -4990.0f + shift.x);
        EXPECT_FLOAT_EQ(rig.GetSettings().MaxFocus.y, 4990.0f + shift.z);
        EXPECT_FLOAT_EQ(rig.GetSettings().GroundBottom, -100.0f + shift.y);
        EXPECT_FLOAT_EQ(rig.GetSettings().GroundTop, 2000.0f + shift.y);
    }

    class StrategyCameraGroundProbeTest : public FunctionalTest
    {
      protected:
        void BuildScene() override
        {
            auto floor = GetScene().CreateEntity("Floor near the ground search ceiling");
            floor.GetComponent<TransformComponent>().Translation.y = 9.0f;
            auto& collider = floor.AddComponent<BoxCollider3DComponent>();
            collider.m_HalfExtents = { 30.0f, 0.5f, 30.0f };
            floor.AddComponent<Rigidbody3DComponent>().m_Type = BodyType3D::Static;
            EnablePhysics3D();
        }
    };

    TEST_F(StrategyCameraGroundProbeTest, WideNearPlaneDoesNotStartIntersectingGround)
    {
        auto* physics = GetScene().GetPhysicsScene();
        ASSERT_NE(physics, nullptr);
        constexpr f32 floorTop = 9.5f;
        constexpr f32 radius = 6.55f;
        const auto contact = QueryStrategyGround(*physics, glm::vec2(0.0f), radius, 0.0f, 10.0f);
        ASSERT_TRUE(contact.has_value());
        EXPECT_NEAR(*contact, floorTop + radius, 0.02f);
    }

    // The driver between the player's hands and the scene's camera entity.
    class StrategyCameraDriverTest : public FunctionalTest
    {
      protected:
        static constexpr StrategyCameraSettings kLimits{ { -900.0f, -900.0f }, { 900.0f, 900.0f }, 20.0f, 2'000.0f, -50.0f, 400.0f };

        void SetUp() override
        {
            SyntheticInput::Reset();
            FunctionalTest::SetUp();
        }
        void TearDown() override
        {
            // Hands and wheel are the process's.
            SyntheticInput::Reset();
            Input::Update();
            Input::DiscardPendingKeyPresses();
            FunctionalTest::TearDown();
        }

        void BuildScene() override
        {
            auto floor = GetScene().CreateEntity("Floor");
            floor.GetComponent<TransformComponent>().Translation.y = -1.0f;
            floor.AddComponent<BoxCollider3DComponent>().m_HalfExtents = { 1'000.0f, 1.0f, 1'000.0f };
            floor.AddComponent<Rigidbody3DComponent>().m_Type = BodyType3D::Static;
            auto camera = GetScene().CreateEntity("Camera");
            auto& component = camera.AddComponent<CameraComponent>();
            component.Primary = true;
            component.Camera.SetPerspective(glm::radians(45.0f), 0.5f, 5'000.0f);
            m_Camera = camera.GetUUID();
            EnablePhysics3D();
            GetScene().OnViewportResize(1'920, 1'080);
        }

        [[nodiscard]] const TransformComponent& Eye()
        {
            return GetScene().TryGetEntityWithUUID(m_Camera)->GetComponent<TransformComponent>();
        }
        // One displayed frame of a fast monitor over the 60 Hz simulation.
        void Frame()
        {
            Input::Update();
            GetScene().OnUpdateRuntimeFixed(1.0f / 240.0f, 1.0f / 60.0f);
        }

        UUID m_Camera;
    };

    TEST_F(StrategyCameraDriverTest, MovesOnEveryDisplayedFrameNotOnlyOnSimulationSteps)
    {
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(GetScene(), m_Camera, kLimits, glm::vec3(0.0f), 0.0f, 1.0f, 200.0f));
        auto* driver = StrategyCameraDriver::Find(GetScene());
        ASSERT_NE(driver, nullptr);
        driver->Allow(/*keyboard=*/true, /*pointerOnWorld=*/true, /*wheel=*/true);
        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        Frame();
        const glm::vec3 start = Eye().Translation;
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
        Frame();
        // Three of four frames run no simulation step; the camera turns on each of them.
        for (u32 frame = 1; frame <= 12; ++frame)
        {
            const f32 before = Eye().GetRotationEuler().y;
            SyntheticInput::SetMousePosition({ 960.0f + 12.0f * static_cast<f32>(frame), 540.0f });
            Frame();
            EXPECT_LT(Eye().GetRotationEuler().y, before - 1e-4f) << "frame " << frame;
        }
        EXPECT_EQ(driver->GetGesture(), StrategyCameraGesture::Turn);
        EXPECT_TRUE(driver->IsTurning());
        // For everybody else the pointer rests where the button went down: a preview stays there.
        EXPECT_TRUE(Input::IsPointerHeld());
        EXPECT_NEAR(Input::GetMousePosition().x, 960.0f, 0.5f);
        EXPECT_NEAR(Input::GetUnheldMousePosition().x, 1'104.0f, 0.5f);
        EXPECT_NEAR(glm::length(Eye().Translation), 200.0f, 0.5f) << "round the place in the middle of the view";
        EXPECT_GT(glm::length(Eye().Translation - start), 10.0f);
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, false);
        Frame();
        EXPECT_EQ(driver->GetGesture(), StrategyCameraGesture::None);
        EXPECT_FALSE(Input::IsPointerHeld());

        // The scene ends in the middle of a turn: the pointer is given back.
        SyntheticInput::SetMouseButton(Mouse::ButtonRight, true);
        Frame();
        SyntheticInput::SetMousePosition({ 1'300.0f, 540.0f });
        Frame();
        EXPECT_TRUE(Input::IsPointerHeld());
        GetScene().SetViewDriver(nullptr);
        EXPECT_FALSE(Input::IsPointerHeld());
    }

    TEST_F(StrategyCameraDriverTest, APanelMayHaveTheZoomKeysAndLeaveItTheOthers)
    {
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(GetScene(), m_Camera, kLimits, glm::vec3(0.0f), 0.0f, 1.0f, 200.0f));
        auto* driver = StrategyCameraDriver::Find(GetScene());
        ASSERT_NE(driver, nullptr);
        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        const auto moved = [&](KeyCode key, bool zoomKeys)
        {
            driver->Allow(true, true, true, zoomKeys);
            Frame();
            const glm::vec3 before = Eye().Translation;
            SyntheticInput::SetKey(key, true);
            for (u32 frame = 0; frame < 12; ++frame)
                Frame();
            SyntheticInput::SetKey(key, false);
            const f32 way = glm::distance(before, Eye().Translation);
            for (u32 frame = 0; frame < 480; ++frame) // to rest
                Frame();
            return way;
        };
        EXPECT_LT(moved(Key::PageDown, false), 1e-3f);
        EXPECT_GT(moved(Key::D, false), 0.1f) << "the other keys stay the camera's";
        EXPECT_GT(moved(Key::PageDown, true), 0.1f) << "control";
    }

    // Something else shows the scene and is moved by the same hands.
    TEST_F(StrategyCameraDriverTest, LentItStandsStillAndSaysWhatTheHandsAskForUntilItIsTakenBack)
    {
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(GetScene(), m_Camera, kLimits, glm::vec3(0.0f), 0.0f, 1.0f, 200.0f));
        auto* driver = StrategyCameraDriver::Find(GetScene());
        ASSERT_NE(driver, nullptr);
        driver->Allow(true, true, true);
        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        Frame();
        const glm::vec3 stood = Eye().Translation;
        driver->Lend();
        EXPECT_TRUE(driver->IsLent());
        SyntheticInput::SetKey(Key::D, true);
        Frame();
        EXPECT_GT(driver->GetIntent().PanRate.x, 0.5f);
        EXPECT_LT(glm::distance(Eye().Translation, stood), 1e-4f);

        // It looks from elsewhere now, and the key that is still down moves it at once.
        ASSERT_FALSE(driver->TakeBack(glm::vec3(0.0f), 0.0f, 1.0f, -1.0f));
        EXPECT_TRUE(driver->IsLent());
        ASSERT_TRUE(driver->TakeBack({ 100.0f, 0.0f, 50.0f }, 0.5f, 0.8f, 120.0f));
        EXPECT_FALSE(driver->IsLent());
        for (u32 frame = 0; frame < 48; ++frame)
            Frame();
        EXPECT_GT(glm::distance(Eye().Translation, stood), 20.0f);
        const glm::vec3 moving = Eye().Translation;
        Frame();
        EXPECT_GT(glm::distance(Eye().Translation, moving), 1e-3f);
        SyntheticInput::SetKey(Key::D, false);
        for (u32 frame = 0; frame < 480; ++frame)
            Frame();

        // A pointer at rest at the screen's edge means nothing meanwhile; otherwise it moves the camera.
        const auto edge = [&]
        {
            SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
            Frame();
            SyntheticInput::SetMousePosition({ 1'919.0f, 540.0f });
            f32 most = 0.0f;
            for (u32 frame = 0; frame < 240; ++frame)
            {
                Frame();
                most = std::max(most, std::abs(driver->GetIntent().PanRate.x));
            }
            return most;
        };
        EXPECT_GT(edge(), 0.0f) << "the control";
        driver->Lend();
        EXPECT_EQ(edge(), 0.0f);
        // Looking somewhere ends the loan.
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(GetScene(), m_Camera, kLimits, glm::vec3(0.0f), 0.0f, 1.0f, 200.0f));
        EXPECT_FALSE(driver->IsLent());
    }

    TEST_F(StrategyCameraDriverTest, APauseLetsGoAndTheRuntimesEndDropsIt)
    {
        ASSERT_TRUE(StrategyCameraDriver::LookFrom(GetScene(), m_Camera, kLimits, glm::vec3(0.0f), 0.0f, 1.0f, 200.0f));
        auto* driver = StrategyCameraDriver::Find(GetScene());
        ASSERT_NE(driver, nullptr);
        driver->Allow(true, true, true);
        SyntheticInput::SetMousePosition({ 960.0f, 540.0f });
        Frame();
        SyntheticInput::SetMouseButton(Mouse::ButtonMiddle, true);
        Frame();
        ASSERT_EQ(driver->GetGesture(), StrategyCameraGesture::Grab);
        GetScene().SetPaused(true);
        const glm::vec3 paused = Eye().Translation;
        SyntheticInput::SetMousePosition({ 1'400.0f, 700.0f });
        Frame();
        EXPECT_EQ(driver->GetGesture(), StrategyCameraGesture::None);
        EXPECT_LT(glm::length(Eye().Translation - paused), 1e-4f);
        GetScene().SetPaused(false);
        Frame();
        EXPECT_EQ(driver->GetGesture(), StrategyCameraGesture::None) << "the button is still down from before";
        EnableLua(); // the runtime's end needs the script engine, which another suite may not have started
        GetScene().OnRuntimeStop();
        EXPECT_EQ(StrategyCameraDriver::Find(GetScene()), nullptr);
    }

    TEST_F(StrategyCameraDriverTest, RefusesWhatItCannotMove)
    {
        const auto look = [&](const UUID camera, const StrategyCameraSettings& settings, const f32 distance)
        { return StrategyCameraDriver::LookFrom(GetScene(), camera, settings, glm::vec3(0.0f), 0.0f, 1.0f, distance); };
        EXPECT_FALSE(look(m_Camera, kLimits, 0.0f));
        EXPECT_FALSE(look(m_Camera, kLimits, std::numeric_limits<f32>::quiet_NaN()));
        auto upsideDown = kLimits;
        std::swap(upsideDown.GroundBottom, upsideDown.GroundTop);
        EXPECT_FALSE(look(m_Camera, upsideDown, 100.0f));
        EXPECT_FALSE(look(UUID(12345), kLimits, 100.0f));
        EXPECT_FALSE(look(GetScene().CreateEntity("No camera").GetUUID(), kLimits, 100.0f));
        auto parent = GetScene().CreateEntity("Parent");
        auto child = GetScene().CreateEntity("Child");
        child.AddComponent<CameraComponent>().Camera.SetPerspective(1.0f, 0.5f, 100.0f);
        child.SetParent(parent);
        EXPECT_FALSE(look(child.GetUUID(), kLimits, 100.0f));
        EXPECT_EQ(StrategyCameraDriver::Find(GetScene()), nullptr) << "a refusal makes nothing";
        EXPECT_TRUE(look(m_Camera, kLimits, 100.0f));
    }

    class StrategyCameraRenderedRayTest : public Tests::RendererAttachedTest
    {
      protected:
        [[nodiscard]] bool RunsInVulkanProcess() const override
        {
            return true;
        }

        void BuildScene() override
        {
            auto camera = GetScene().CreateEntity("Primary camera");
            camera.GetComponent<TransformComponent>().Translation = { 80.0f, 20.0f, 60.0f };
            auto& component = camera.AddComponent<CameraComponent>();
            component.Primary = true;
            component.Camera.SetPerspective(glm::radians(45.0f), 0.5f, 1000.0f);
            m_Camera = camera.GetUUID();
            EnableRendering(320, 180);
        }

        UUID m_Camera;
    };

    TEST_F(StrategyCameraRenderedRayTest, KeepsTheLastDisplayedRayAcrossARebase)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        RunFrames(1);
        constexpr glm::vec2 uv{ 0.33f, 0.66f };
        glm::vec3 beforeOrigin, beforeDirection;
        ASSERT_TRUE(GetScene().RenderedCameraScreenToWorldRay(uv, beforeOrigin, beforeDirection));
        constexpr glm::vec3 shift{ -1024.0f, 32.0f, 512.0f };
        GetScene().RebaseOrigin(shift);
        glm::vec3 afterOrigin, afterDirection;
        // Query between the rebase and the next rendered frame, as a script does.
        ASSERT_TRUE(GetScene().RenderedCameraScreenToWorldRay(uv, afterOrigin, afterDirection));
        EXPECT_LT(glm::length(afterOrigin - (beforeOrigin + shift)), 0.001f);
        EXPECT_LT(glm::length(afterDirection - beforeDirection), 0.0001f);
    }

    // A driver's camera is drawn where it was put in this frame. A camera a script moves on the
    // simulation step is drawn between its last two steps.
    TEST_F(StrategyCameraRenderedRayTest, DrawsADriversCameraWhereItIsNow)
    {
        OLO_ENSURE_GPU_OR_SKIP();
        class Mover final : public SceneViewDriver
        {
          public:
            explicit Mover(const UUID camera) : m_Camera(camera) {}
            void StepView(Scene& scene, f32) override
            {
                scene.TryGetEntityWithUUID(m_Camera)->GetComponent<TransformComponent>().Translation.x += 1.0f;
            }
            [[nodiscard]] UUID GetCamera() const override
            {
                return m_Camera;
            }

          private:
            UUID m_Camera;
        };
        GetScene().SetViewDriver(std::make_unique<Mover>(m_Camera));
        for (u32 frame = 0; frame < 8; ++frame)
        {
            RunInFrame([&]
                       { GetScene().OnUpdateRuntimeFixed(1.0f / 144.0f, 1.0f / 60.0f); });
            glm::vec3 origin, direction;
            ASSERT_TRUE(GetScene().RenderedCameraScreenToWorldRay({ 0.5f, 0.5f }, origin, direction));
            const f32 now = GetScene().TryGetEntityWithUUID(m_Camera)->GetComponent<TransformComponent>().Translation.x;
            EXPECT_NEAR(now, 81.0f + static_cast<f32>(frame), 1e-3f);
            EXPECT_NEAR(origin.x, now, 0.01f) << "frame " << frame;
        }
        GetScene().SetViewDriver(nullptr);
    }
} // namespace OloEngine::Functional
