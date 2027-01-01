#include "OloEnginePCH.h"

#include "OloEngine/Gameplay/Strategy/StrategyCameraDriver.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/UserSettings.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Physics3D/JoltScene.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>

namespace OloEngine
{
    namespace
    {
        // The camera a driver may move: unparented and perspective.
        [[nodiscard]] std::optional<Entity> UsableCamera(Scene& scene, const UUID camera)
        {
            auto entity = scene.TryGetEntityWithUUID(camera);
            if (!entity || !entity->HasComponent<CameraComponent>() || entity->GetParent())
                return std::nullopt;
            if (entity->GetComponent<CameraComponent>().Camera.GetProjectionType() != SceneCamera::ProjectionType::Perspective)
                return std::nullopt;
            return entity;
        }

        [[nodiscard]] f32 Held(const StrategyCameraBindings::Keys& keys)
        {
            return std::ranges::any_of(keys, [](const KeyCode key)
                                       { return Input::IsKeyPressed(key); })
                       ? 1.0f
                       : 0.0f;
        }
    } // namespace

    StrategyCameraDriver::StrategyCameraDriver(const UUID camera) : m_Camera(camera)
    {
        // A button held while the camera arrives (the click that opened the scene) starts nothing.
        m_Controls.Release();
    }

    StrategyCameraDriver::~StrategyCameraDriver()
    {
        LetPointerGo();
    }

    StrategyCameraDriver* StrategyCameraDriver::Find(Scene& scene)
    {
        return dynamic_cast<StrategyCameraDriver*>(scene.GetViewDriver());
    }

    bool StrategyCameraDriver::LookFrom(Scene& scene, const UUID camera, const StrategyCameraSettings& settings, const glm::vec3& focus,
                                        const f32 yaw, const f32 pitch, const f32 distance)
    {
        if (!Math::IsFinite(focus) || !std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(distance) || distance <= 0.0f ||
            !Math::IsFinite(settings.MinFocus) || !Math::IsFinite(settings.MaxFocus) ||
            glm::any(glm::greaterThan(settings.MinFocus, settings.MaxFocus)) ||
            !std::isfinite(settings.MinDistance) || !std::isfinite(settings.MaxDistance) ||
            settings.MinDistance <= 0.0f || settings.MaxDistance < settings.MinDistance ||
            !std::isfinite(settings.GroundTop) || !std::isfinite(settings.GroundBottom) || settings.GroundTop <= settings.GroundBottom ||
            !UsableCamera(scene, camera))
        {
            return false;
        }
        StrategyCameraDriver* driver = Find(scene);
        if (!driver || static_cast<u64>(driver->m_Camera) != static_cast<u64>(camera))
        {
            auto made = std::make_unique<StrategyCameraDriver>(camera);
            driver = made.get();
            scene.SetViewDriver(std::move(made));
        }
        driver->m_Rig.LookFrom(settings, focus, yaw, pitch, distance);
        // A turn or a drag that was going on belongs to the old view.
        driver->m_Controls.Release();
        driver->LetPointerGo();
        driver->m_IsLent = false;
        driver->m_Intent = {};
        return true;
    }

    void StrategyCameraDriver::Lend()
    {
        m_IsLent = true;
        m_Intent = {};
    }

    bool StrategyCameraDriver::TakeBack(const glm::vec3& focus, const f32 yaw, const f32 pitch, const f32 distance)
    {
        if (!Math::IsFinite(focus) || !std::isfinite(yaw) || !std::isfinite(pitch) || !std::isfinite(distance) || distance <= 0.0f)
            return false;
        const StrategyCameraSettings settings = m_Rig.GetSettings();
        m_Rig.LookFrom(settings, focus, yaw, pitch, distance);
        m_IsLent = false;
        m_Intent = {};
        return true;
    }

    void StrategyCameraDriver::Allow(const bool keyboard, const bool pointerOnWorld, const bool wheel, const bool zoomKeys)
    {
        m_Keyboard = keyboard;
        m_ZoomKeys = zoomKeys;
        m_PointerOnWorld = pointerOnWorld;
        m_Wheel = wheel;
    }

    void StrategyCameraDriver::SetObstacles(const std::span<const StrategyCameraObstacle> obstacles, const u64 revision)
    {
        m_ObstacleRevision = revision;
        m_Obstacles.Reset(static_cast<i32>(obstacles.size()));
        for (const auto& obstacle : obstacles)
        {
            if (Math::IsFinite(obstacle.Center) && Math::IsFinite(obstacle.HalfSize))
                m_Obstacles.Add(obstacle);
        }
    }

    void StrategyCameraDriver::HoldPointer(const Scene& scene, const glm::vec2& at)
    {
        if (m_HoldsPointer)
            return;
        m_HoldsPointer = true;
        Input::HoldPointer(at + scene.GetViewportOffset());
    }

    void StrategyCameraDriver::LetPointerGo()
    {
        if (!m_HoldsPointer)
            return;
        m_HoldsPointer = false;
        Input::LetPointerGo();
    }

    StrategyCameraSample StrategyCameraDriver::ReadInput(const Scene& scene) const
    {
        StrategyCameraSample sample;
        sample.Pointer = Input::GetUnheldMousePosition() - scene.GetViewportOffset();
        sample.Viewport = { static_cast<f32>(scene.GetViewportWidth()), static_cast<f32>(scene.GetViewportHeight()) };
        const bool inside = sample.Pointer.x >= 0.0f && sample.Pointer.y >= 0.0f && sample.Pointer.x < sample.Viewport.x &&
                            sample.Pointer.y < sample.Viewport.y;
        const bool holding = m_Controls.GetGesture() != StrategyCameraGesture::None;
        sample.TurnButton = Input::IsMouseButtonPressed(m_Bindings.Turn);
        sample.GrabButton = Input::IsMouseButtonPressed(m_Bindings.Grab);
        sample.OverWorld = inside && m_PointerOnWorld;
        sample.WheelTaken = !m_Wheel;
        // In the editor the keys belong to the panel under the pointer.
        sample.Keyboard = m_Keyboard && (inside || holding);
        sample.EdgeMoves = !m_IsLent;
        sample.WheelTotal = Input::GetMouseScrollYTotal();
        sample.Right = Held(m_Bindings.Right) - Held(m_Bindings.Left);
        sample.Forward = Held(m_Bindings.Forward) - Held(m_Bindings.Back);
        sample.TurnRight = Held(m_Bindings.TurnRight) - Held(m_Bindings.TurnLeft);
        sample.ZoomOut = m_ZoomKeys ? Held(m_Bindings.ZoomOut) - Held(m_Bindings.ZoomIn) : 0.0f;
        return sample;
    }

    void StrategyCameraDriver::StepView(Scene& scene, const f32 frameSeconds)
    {
        // A pause, or a camera that is gone, ends what the hand was doing.
        if (scene.IsPaused() || !UsableCamera(scene, m_Camera))
        {
            m_Controls.Release();
            m_IsTurning = false;
            m_Intent = {};
            LetPointerGo();
            return;
        }
        const auto& controls = UserSettings::Get().Controls;
        Step(scene, frameSeconds, ReadInput(scene), { controls.CameraTurnSpeed, controls.InvertCameraTurn, controls.InvertCameraTilt });
    }

    void StrategyCameraDriver::Step(Scene& scene, const f32 frameSeconds, const StrategyCameraSample& sample, const StrategyCameraOptions& options)
    {
        m_Intent = {};
        auto entity = UsableCamera(scene, m_Camera);
        auto* physics = scene.GetPhysicsScene();
        if (!entity || !physics || !std::isfinite(frameSeconds) || frameSeconds <= 0.0f)
            return;
        const SceneCamera& camera = entity->GetComponent<CameraComponent>().Camera;
        StrategyCameraLens lens;
        lens.TanHalfFov = std::tan(camera.GetPerspectiveVerticalFOV() * 0.5f);
        lens.Aspect = camera.GetAspectRatio();
        lens.NearRadius = camera.GetPerspectiveNearClip() * glm::length(glm::vec3(lens.TanHalfFov * lens.Aspect, lens.TanHalfFov, 1.0f));
        if (!std::isfinite(lens.NearRadius) || lens.NearRadius <= 0.0f)
            return;

        const auto intent = m_Controls.Read(sample, options);
        m_Intent = intent;
        m_IsTurning = m_Controls.GetGesture() == StrategyCameraGesture::Turn || std::abs(intent.TurnRate) > 0.0f;
        if (m_Controls.HoldsPointer())
            HoldPointer(scene, m_Controls.GetPressed());
        else
            LetPointerGo();

        const glm::vec3 origin = scene.GetWorldOrigin();
        m_Rig.FollowOrigin(origin);
        if (m_IsLent)
            return;
        m_LocalObstacles.Reset(m_Obstacles.Num());
        for (const auto& obstacle : m_Obstacles)
            m_LocalObstacles.Add({ obstacle.Center - origin, obstacle.HalfSize });
        const auto& settings = m_Rig.GetSettings();
        const StrategyCameraWorld world{ [&](const glm::vec2 xz, const f32 radius)
                                         { return QueryStrategyGround(*physics, xz, radius, settings.GroundBottom, settings.GroundTop); },
                                         [&](const glm::vec3 from, const glm::vec3 direction)
                                         { return QueryStrategyRay(*physics, from, direction); },
                                         std::span<const StrategyCameraObstacle>(m_LocalObstacles.GetData(), static_cast<sizet>(m_LocalObstacles.Num())) };
        const auto& pose = m_Rig.Step(std::min(frameSeconds, 0.1f), intent, lens, world);
        auto& transform = entity->GetComponent<TransformComponent>();
        transform.Translation = pose.Position;
        transform.SetRotationEuler(pose.Rotation);
    }
} // namespace OloEngine
