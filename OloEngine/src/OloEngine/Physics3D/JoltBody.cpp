#include "OloEnginePCH.h"
#include "JoltBody.h"
#include "JoltScene.h"
#include "JoltShapes.h"
#include "JoltLayerInterface.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Scene/Components.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/TransformedShape.h>

namespace OloEngine
{

    JoltBody::JoltBody(Entity entity, JoltScene* scene)
        : m_Entity(entity), m_Scene(scene), m_BodyID(JPH::BodyID())
    {
        OLO_CORE_ASSERT(entity, "JoltBody requires a valid entity");
        OLO_CORE_ASSERT(scene, "JoltBody requires a valid JoltScene");

        if (entity.HasComponent<Rigidbody3DComponent>())
        {
            CreateJoltBody();
        }
    }

    JoltBody::~JoltBody()
    {
        DestroyJoltBody();
    }

    void JoltBody::CollectPrimitiveColliderGizmos(TArray<PrimitiveColliderGizmo>& out) const
    {
        out.Reset();
        if (!IsValid())
            return;
        const JPH::TransformedShape body = m_Scene->GetBodyInterface().GetTransformedShape(m_BodyID);
        if (!body.mShape)
            return;

        // Let Jolt traverse decorated and compound shapes so their center of
        // mass offsets, rotations, and native scales are carried consistently.
        JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> leaves;
        body.CollectTransformedShapes(body.GetWorldSpaceBounds(), leaves);
        for (const auto& leaf : leaves.mHits)
        {
            const glm::vec3 center = JoltUtils::FromJoltRVec3(leaf.GetWorldTransform().GetTranslation());
            const glm::quat rotation = JoltUtils::FromJoltQuat(leaf.mShapeRotation);
            const glm::vec3 scale = glm::abs(JoltUtils::FromJoltVector(leaf.GetShapeScale()));
            const JPH::Shape& shape = *leaf.mShape;
            using Kind = PrimitiveColliderGizmo::Kind;
            switch (shape.GetSubType())
            {
                case JPH::EShapeSubType::Box:
                {
                    const auto& box = static_cast<const JPH::BoxShape&>(shape);
                    out.Add({ Kind::Box, center, rotation, scale * JoltUtils::FromJoltVector(box.GetHalfExtent()) });
                    break;
                }
                case JPH::EShapeSubType::Sphere:
                {
                    const auto& sphere = static_cast<const JPH::SphereShape&>(shape);
                    out.Add({ Kind::Sphere, center, rotation, { scale.x * sphere.GetRadius(), 0.0f, 0.0f } });
                    break;
                }
                case JPH::EShapeSubType::Capsule:
                {
                    const auto& capsule = static_cast<const JPH::CapsuleShape&>(shape);
                    out.Add({ Kind::Capsule, center, rotation, { scale.x * capsule.GetRadius(), scale.y * capsule.GetHalfHeightOfCylinder(), 0.0f } });
                    break;
                }
                default:
                    break;
            }
        }
    }

    bool JoltBody::IsStatic() const
    {
        if (m_BodyID.IsInvalid())
            return true;

        auto& bodyInterface = GetBodyInterface();
        return bodyInterface.GetMotionType(m_BodyID) == JPH::EMotionType::Static;
    }

    bool JoltBody::IsDynamic() const
    {
        if (m_BodyID.IsInvalid())
            return false;

        auto& bodyInterface = GetBodyInterface();
        return bodyInterface.GetMotionType(m_BodyID) == JPH::EMotionType::Dynamic;
    }

    bool JoltBody::IsKinematic() const
    {
        if (m_BodyID.IsInvalid())
            return false;

        auto& bodyInterface = GetBodyInterface();
        return bodyInterface.GetMotionType(m_BodyID) == JPH::EMotionType::Kinematic;
    }

    void JoltBody::SetBodyType(EBodyType bodyType)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::EMotionType motionType = JoltUtils::ToJoltMotionType(bodyType);
        bodyInterface.SetMotionType(m_BodyID, motionType, JPH::EActivation::Activate);

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_Type = static_cast<BodyType3D>(bodyType);
        }
    }

    EBodyType JoltBody::GetBodyType() const
    {
        if (m_BodyID.IsInvalid())
            return EBodyType::Static;

        auto& bodyInterface = GetBodyInterface();
        return JoltUtils::FromJoltMotionType(bodyInterface.GetMotionType(m_BodyID));
    }

    void JoltBody::SetCollisionLayer(u32 layerID)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::ObjectLayer objectLayer = JoltLayerInterface::GetObjectLayerForCollider(layerID, GetBodyType(), IsTrigger());
        bodyInterface.SetObjectLayer(m_BodyID, objectLayer);

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_LayerID = layerID;
        }
    }

    void JoltBody::SetToDebrisLayer()
    {
        if (m_BodyID.IsInvalid())
            return;

        // Raw object-layer write to the built-in DEBRIS layer. We intentionally
        // do NOT go through GetObjectLayerForCollider (SetCollisionLayer) — that
        // path maps a PhysicsLayerManager user id and can never yield
        // ObjectLayers::DEBRIS. Not written back into Rigidbody3DComponent
        // (debris bodies are runtime-only and never re-created from the
        // component), so the component's m_LayerID stays whatever it was.
        GetBodyInterface().SetObjectLayer(m_BodyID, ObjectLayers::DEBRIS);
    }

    bool JoltBody::CanBecomeDynamic() const
    {
        if (m_BodyID.IsInvalid())
            return false;
        if (GetBodyType() != EBodyType::Static)
            return true;

        const auto& bodyLockInterface = GetBodyLockInterface();
        JPH::BodyLockRead lock(bodyLockInterface, m_BodyID);
        return lock.Succeeded() && lock.GetBody().CanBeKinematicOrDynamic();
    }

    u32 JoltBody::GetCollisionLayer() const
    {
        if (m_BodyID.IsInvalid())
            return 0;

        // Get layer ID from component since it's the authoritative source
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            const auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            return component.m_LayerID;
        }
        return 0;
    }

    void JoltBody::SetTrigger(bool isTrigger)
    {
        if (m_BodyID.IsInvalid())
            return;

        // Update component first
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_IsTrigger = isTrigger;
        }

        // Update the Jolt body's object layer to reflect the trigger state
        // This ensures collision filters and contact callbacks see the updated trigger state
        auto& bodyInterface = GetBodyInterface();
        JPH::ObjectLayer objectLayer = JoltLayerInterface::GetObjectLayerForCollider(GetCollisionLayer(), GetBodyType(), isTrigger);
        bodyInterface.SetObjectLayer(m_BodyID, objectLayer);

        // Note: Jolt doesn't provide a direct way to change mIsSensor on existing bodies.
        // The object layer change handles most collision filtering cases. For full sensor
        // behavior update, body recreation would be needed, but that's expensive and
        // rarely necessary since object layers control collision detection.
    }

    bool JoltBody::IsTrigger() const
    {
        if (m_BodyID.IsInvalid())
            return false;

        // Get trigger state from component since Jolt doesn't provide direct access
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            const auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            return component.m_IsTrigger;
        }
        return false;
    }

    glm::vec3 JoltBody::GetPosition() const
    {
        if (m_BodyID.IsInvalid())
            return glm::vec3(0.0f);

        auto& bodyInterface = GetBodyInterface();
        JPH::RVec3 position = bodyInterface.GetPosition(m_BodyID);
        return JoltUtils::FromJoltRVec3(position);
    }

    glm::vec3 JoltBody::GetCenterOfMassPosition() const
    {
        if (m_BodyID.IsInvalid())
            return glm::vec3(0.0f);

        auto& bodyInterface = GetBodyInterface();
        JPH::RVec3 position = bodyInterface.GetCenterOfMassPosition(m_BodyID);
        return JoltUtils::FromJoltRVec3(position);
    }

    void JoltBody::SetPosition(const glm::vec3& position)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::RVec3 joltPosition = JoltUtils::ToJoltRVec3(position);
        bodyInterface.SetPosition(m_BodyID, joltPosition, JPH::EActivation::DontActivate);
    }

    glm::quat JoltBody::GetRotation() const
    {
        if (m_BodyID.IsInvalid())
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

        auto& bodyInterface = GetBodyInterface();
        JPH::Quat rotation = bodyInterface.GetRotation(m_BodyID);
        return JoltUtils::FromJoltQuat(rotation);
    }

    void JoltBody::SetRotation(const glm::quat& rotation)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Quat joltRotation = JoltUtils::ToJoltQuat(rotation);
        bodyInterface.SetRotation(m_BodyID, joltRotation, JPH::EActivation::DontActivate);
    }

    void JoltBody::SetTransform(const glm::vec3& position, const glm::quat& rotation)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::RVec3 joltPosition = JoltUtils::ToJoltRVec3(position);
        JPH::Quat joltRotation = JoltUtils::ToJoltQuat(rotation);
        bodyInterface.SetPositionAndRotation(m_BodyID, joltPosition, joltRotation, JPH::EActivation::DontActivate);
    }

    void JoltBody::MoveKinematic(const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime)
    {
        if (m_BodyID.IsInvalid() || !IsKinematic())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::RVec3 joltPosition = JoltUtils::ToJoltRVec3(targetPosition);
        JPH::Quat joltRotation = JoltUtils::ToJoltQuat(targetRotation);
        bodyInterface.MoveKinematic(m_BodyID, joltPosition, joltRotation, deltaTime);
    }

    void JoltBody::Rotate(const glm::vec3& rotationTimesDeltaTime)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltRotation = JoltUtils::ToJoltVector(rotationTimesDeltaTime);

        // Get current rotation and apply delta
        JPH::Quat currentRotation = bodyInterface.GetRotation(m_BodyID);

        // Guard against zero-length rotation vectors to prevent undefined behavior
        f32 rotationLengthSq = joltRotation.LengthSq();
        constexpr f32 EPSILON = 1e-6f;

        JPH::Quat newRotation;
        if (rotationLengthSq < EPSILON * EPSILON)
        {
            // Skip rotation for near-zero vectors (use identity delta quaternion)
            newRotation = currentRotation;
        }
        else
        {
            // Safe to normalize and create rotation quaternion
            JPH::Quat deltaRotation = JPH::Quat::sRotation(joltRotation.Normalized(), joltRotation.Length());
            newRotation = deltaRotation * currentRotation;
        }

        bodyInterface.SetRotation(m_BodyID, newRotation, JPH::EActivation::Activate);
    }

    f32 JoltBody::GetMass() const
    {
        if (m_BodyID.IsInvalid())
            return 0.0f;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockRead lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            const JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                const f32 invMass = motionProperties->GetInverseMass();
                // Guard the reciprocal: a zero inverse mass (static/kinematic
                // body) or a non-finite value would yield inf/nan. Use
                // std::fpclassify rather than a direct float compare to keep
                // static analysis quiet (cpp:S6004 et al.) — FP_ZERO matches
                // both +0 and -0.
                if (std::isfinite(invMass) && std::fpclassify(invMass) != FP_ZERO)
                {
                    return 1.0f / invMass;
                }
            }
        }
        return 0.0f;
    }

    void JoltBody::SetMass(f32 mass)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        // Guard the reciprocal: a zero/negative/non-finite mass (e.g. from a
        // C#/Lua SetMass(0) call, which bypasses the editor's soft DragFloat
        // range) would yield an inf/nan inverse mass and NaN-propagate the
        // solver island.
        if (!std::isfinite(mass) || mass <= 0.0f)
            return;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            JPH::Body& body = lock.GetBody();
            JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                motionProperties->SetInverseMass(1.0f / mass);
            }
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_Mass = mass;
        }
    }

    void JoltBody::SetLinearDrag(f32 linearDrag)
    {
        if (m_BodyID.IsInvalid())
            return;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            JPH::Body& body = lock.GetBody();
            JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                motionProperties->SetLinearDamping(linearDrag);
            }
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_LinearDrag = linearDrag;
        }
    }

    f32 JoltBody::GetLinearDrag() const
    {
        if (m_BodyID.IsInvalid())
            return 0.0f;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockRead lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            const JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                return motionProperties->GetLinearDamping();
            }
        }
        return 0.0f;
    }

    void JoltBody::SetAngularDrag(f32 angularDrag)
    {
        if (m_BodyID.IsInvalid())
            return;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            JPH::Body& body = lock.GetBody();
            JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                motionProperties->SetAngularDamping(angularDrag);
            }
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_AngularDrag = angularDrag;
        }
    }

    f32 JoltBody::GetAngularDrag() const
    {
        if (m_BodyID.IsInvalid())
            return 0.0f;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockRead lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            const JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                return motionProperties->GetAngularDamping();
            }
        }
        return 0.0f;
    }

    glm::vec3 JoltBody::GetLinearVelocity() const
    {
        if (m_BodyID.IsInvalid())
            return glm::vec3(0.0f);

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 velocity = bodyInterface.GetLinearVelocity(m_BodyID);
        return JoltUtils::FromJoltVector(velocity);
    }

    void JoltBody::SetLinearVelocity(const glm::vec3& velocity)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltVelocity = JoltUtils::ToJoltVector(velocity);
        bodyInterface.SetLinearVelocity(m_BodyID, joltVelocity);
    }

    glm::vec3 JoltBody::GetAngularVelocity() const
    {
        if (m_BodyID.IsInvalid())
            return glm::vec3(0.0f);

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 velocity = bodyInterface.GetAngularVelocity(m_BodyID);
        return JoltUtils::FromJoltVector(velocity);
    }

    void JoltBody::SetAngularVelocity(const glm::vec3& velocity)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltVelocity = JoltUtils::ToJoltVector(velocity);
        bodyInterface.SetAngularVelocity(m_BodyID, joltVelocity);
    }

    f32 JoltBody::GetMaxLinearVelocity() const
    {
        if (m_BodyID.IsInvalid())
            return 0.0f;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockRead lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            const JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                return motionProperties->GetMaxLinearVelocity();
            }
        }
        return 0.0f;
    }

    void JoltBody::SetMaxLinearVelocity(f32 maxVelocity)
    {
        if (m_BodyID.IsInvalid())
            return;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            JPH::Body& body = lock.GetBody();
            JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                motionProperties->SetMaxLinearVelocity(maxVelocity);
            }
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_MaxLinearVelocity = maxVelocity;
        }
    }

    f32 JoltBody::GetMaxAngularVelocity() const
    {
        if (m_BodyID.IsInvalid())
            return 0.0f;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockRead lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            const JPH::Body& body = lock.GetBody();
            const JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                return motionProperties->GetMaxAngularVelocity();
            }
        }
        return 0.0f;
    }

    void JoltBody::SetMaxAngularVelocity(f32 maxVelocity)
    {
        if (m_BodyID.IsInvalid())
            return;

        const auto& bodyLockInterface = GetBodyLockInterface();
        if (JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID); lock.Succeeded())
        {
            JPH::Body& body = lock.GetBody();
            JPH::MotionProperties* motionProperties = body.GetMotionProperties();
            if (motionProperties)
            {
                motionProperties->SetMaxAngularVelocity(maxVelocity);
            }
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_MaxAngularVelocity = maxVelocity;
        }
    }

    bool JoltBody::GetGravityEnabled() const
    {
        return m_GravityEnabled;
    }

    void JoltBody::SetGravityEnabled(bool enabled)
    {
        if (m_BodyID.IsInvalid())
            return;

        m_GravityEnabled = enabled;
        auto& bodyInterface = GetBodyInterface();
        bodyInterface.SetGravityFactor(m_BodyID, enabled ? 1.0f : 0.0f);

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_DisableGravity = !enabled;
        }
    }

    void JoltBody::AddForce(const glm::vec3& force, EForceMode forceMode, bool forceWake)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltForce = JoltUtils::ToJoltVector(force);

        switch (forceMode)
        {
            case EForceMode::Force:
                bodyInterface.AddForce(m_BodyID, joltForce);
                break;
            case EForceMode::Impulse:
                bodyInterface.AddImpulse(m_BodyID, joltForce);
                break;
            case EForceMode::VelocityChange:
                // For velocity change, we need to convert to impulse
                {
                    f32 mass = GetMass();
                    bodyInterface.AddImpulse(m_BodyID, joltForce * mass);
                }
                break;
            case EForceMode::Acceleration:
                // For acceleration, we need to convert to force
                {
                    f32 mass = GetMass();
                    bodyInterface.AddForce(m_BodyID, joltForce * mass);
                }
                break;
        }

        if (forceWake)
        {
            Activate();
        }
    }

    void JoltBody::AddForce(const glm::vec3& force, const glm::vec3& location, EForceMode forceMode, bool forceWake)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltForce = JoltUtils::ToJoltVector(force);
        JPH::RVec3 joltLocation = JoltUtils::ToJoltRVec3(location);

        switch (forceMode)
        {
            case EForceMode::Force:
                bodyInterface.AddForce(m_BodyID, joltForce, joltLocation);
                break;
            case EForceMode::Impulse:
                bodyInterface.AddImpulse(m_BodyID, joltForce, joltLocation);
                break;
            case EForceMode::VelocityChange:
                // For velocity change, we need to convert to impulse
                {
                    f32 mass = GetMass();
                    bodyInterface.AddImpulse(m_BodyID, joltForce * mass, joltLocation);
                }
                break;
            case EForceMode::Acceleration:
                // For acceleration, we need to convert to force
                {
                    f32 mass = GetMass();
                    bodyInterface.AddForce(m_BodyID, joltForce * mass, joltLocation);
                }
                break;
        }

        if (forceWake)
        {
            Activate();
        }
    }

    void JoltBody::AddTorque(const glm::vec3& torque, bool forceWake)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltTorque = JoltUtils::ToJoltVector(torque);
        bodyInterface.AddTorque(m_BodyID, joltTorque);

        if (forceWake)
        {
            Activate();
        }
    }

    void JoltBody::AddAngularImpulse(const glm::vec3& angularImpulse, bool forceWake)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::Vec3 joltAngularImpulse = JoltUtils::ToJoltVector(angularImpulse);
        bodyInterface.AddAngularImpulse(m_BodyID, joltAngularImpulse);

        if (forceWake)
        {
            Activate();
        }
    }

    void JoltBody::AddRadialImpulse(const glm::vec3& origin, f32 radius, f32 strength, EFalloffMode falloff, bool velocityChange)
    {
        if (m_BodyID.IsInvalid() || !IsDynamic())
            return;

        glm::vec3 bodyPosition = GetCenterOfMassPosition();
        glm::vec3 direction = bodyPosition - origin;
        f32 distance = glm::length(direction);

        if (distance > radius || distance < 0.001f)
            return;

        direction = glm::normalize(direction);

        f32 impulse = strength;
        if (falloff == EFalloffMode::Linear)
        {
            impulse *= (1.0f - (distance / radius));
        }

        if (velocityChange)
        {
            AddForce(direction * impulse, EForceMode::VelocityChange, true);
        }
        else
        {
            AddForce(direction * impulse, EForceMode::Impulse, true);
        }
    }

    bool JoltBody::IsSleeping() const
    {
        if (m_BodyID.IsInvalid())
            return true;

        auto& bodyInterface = GetBodyInterface();
        return !bodyInterface.IsActive(m_BodyID);
    }

    void JoltBody::SetSleepState(bool sleep)
    {
        if (m_BodyID.IsInvalid())
            return;

        if (sleep)
        {
            Deactivate();
        }
        else
        {
            Activate();
        }
    }

    void JoltBody::SetCollisionDetectionMode(ECollisionDetectionType collisionDetection)
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        JPH::EMotionQuality motionQuality = JoltUtils::ToJoltMotionQuality(collisionDetection);
        bodyInterface.SetMotionQuality(m_BodyID, motionQuality);
    }

    ECollisionDetectionType JoltBody::GetCollisionDetectionMode() const
    {
        if (m_BodyID.IsInvalid())
            return ECollisionDetectionType::Discrete;

        auto& bodyInterface = GetBodyInterface();
        JPH::EMotionQuality motionQuality = bodyInterface.GetMotionQuality(m_BodyID);

        switch (motionQuality)
        {
            case JPH::EMotionQuality::Discrete:
                return ECollisionDetectionType::Discrete;
            case JPH::EMotionQuality::LinearCast:
                return ECollisionDetectionType::Continuous;
            default:
                return ECollisionDetectionType::Discrete;
        }
    }

    void JoltBody::SetAxisLock(EActorAxis axis, bool locked, bool forceWake)
    {
        if (locked)
        {
            m_LockedAxes = static_cast<EActorAxis>(std::to_underlying(m_LockedAxes) | std::to_underlying(axis));
        }
        else
        {
            m_LockedAxes = static_cast<EActorAxis>(std::to_underlying(m_LockedAxes) & ~std::to_underlying(axis));
        }

        // Update component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_LockedAxes = m_LockedAxes;
        }

        OnAxisLockUpdated(forceWake);
    }

    bool JoltBody::IsAxisLocked(EActorAxis axis) const
    {
        return (std::to_underlying(m_LockedAxes) & std::to_underlying(axis)) != 0;
    }

    EActorAxis JoltBody::GetLockedAxes() const
    {
        return m_LockedAxes;
    }

    void JoltBody::OnAxisLockUpdated(bool forceWake)
    {
        if (m_BodyID.IsInvalid())
            return;

        // Recreate the axis lock constraint with new settings
        DestroyAxisLockConstraint();

        if (m_LockedAxes != EActorAxis::None && !IsStatic())
        {
            const auto& bodyLockInterface = GetBodyLockInterface();
            JPH::BodyLockWrite lock(bodyLockInterface, m_BodyID);
            if (lock.Succeeded())
            {
                JPH::Body& body = lock.GetBody();
                CreateAxisLockConstraint(body);
            }
        }

        if (forceWake)
        {
            Activate();
        }
    }

    void JoltBody::CreateAxisLockConstraint(JPH::Body& body)
    {
        if (m_AxisLockConstraint != nullptr)
            return; // Already created

        JPH::SixDOFConstraintSettings constraintSettings;
        constraintSettings.mPosition1 = constraintSettings.mPosition2 = body.GetCenterOfMassPosition();

        // Lock translation axes
        if ((m_LockedAxes & EActorAxis::TranslationX) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::TranslationX);

        if ((m_LockedAxes & EActorAxis::TranslationY) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::TranslationY);

        if ((m_LockedAxes & EActorAxis::TranslationZ) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::TranslationZ);

        // Lock rotation axes
        if ((m_LockedAxes & EActorAxis::RotationX) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::RotationX);

        if ((m_LockedAxes & EActorAxis::RotationY) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::RotationY);

        if ((m_LockedAxes & EActorAxis::RotationZ) != EActorAxis::None)
            constraintSettings.MakeFixedAxis(JPH::SixDOFConstraintSettings::RotationZ);

        // Create the constraint between the body and a fixed point in world space
        m_AxisLockConstraint = static_cast<JPH::SixDOFConstraint*>(constraintSettings.Create(JPH::Body::sFixedToWorld, body));

        // Add the constraint to the physics system
        m_Scene->GetJoltSystem().AddConstraint(m_AxisLockConstraint);
    }

    void JoltBody::DestroyAxisLockConstraint()
    {
        if (m_AxisLockConstraint != nullptr)
        {
            m_Scene->GetJoltSystem().RemoveConstraint(m_AxisLockConstraint);
            m_AxisLockConstraint = nullptr;
        }
    }

    void JoltBody::SetShape(JPH::RefConst<JPH::Shape> shape)
    {
        if (m_BodyID.IsInvalid() || !shape)
            return;

        auto& bodyInterface = GetBodyInterface();
        bodyInterface.SetShape(m_BodyID, shape.GetPtr(), true, JPH::EActivation::Activate);
    }

    JPH::RefConst<JPH::Shape> JoltBody::GetShape() const
    {
        if (m_BodyID.IsInvalid())
            return nullptr;

        const auto& bodyInterface = GetBodyInterface();
        JPH::RefConst<JPH::Shape> constShape = bodyInterface.GetShape(m_BodyID);
        return constShape;
    }

    void JoltBody::Activate()
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        bodyInterface.ActivateBody(m_BodyID);
    }

    void JoltBody::Deactivate()
    {
        if (m_BodyID.IsInvalid())
            return;

        auto& bodyInterface = GetBodyInterface();
        bodyInterface.DeactivateBody(m_BodyID);
    }

    bool JoltBody::IsActive() const
    {
        if (m_BodyID.IsInvalid())
            return false;

        auto& bodyInterface = GetBodyInterface();
        return bodyInterface.IsActive(m_BodyID);
    }

    void JoltBody::RebuildShapeForCurrentScale()
    {
        if (m_BodyID.IsInvalid())
            return;
        const glm::vec3 scale = m_Entity.GetScene()->ComputeWorldTRS(m_Entity).Scale;
        if (JPH::Ref<JPH::Shape> shape = CreateShapeForBody())
        {
            const JPH::RefConst<JPH::Shape> previous = GetShape();
            const JPH::Vec3 previousCenterOfMass = previous ? previous->GetCenterOfMass() : JPH::Vec3::sZero();
            // SetShape recomputes the mass properties from the new shape's
            // density, which drops the authored mass CreateBodySettings applied.
            // Scale the new shape's mass properties to the authored mass, so the
            // inertia follows the new shape and the mass stays authored. Every
            // body with motion properties keeps it, a kinematic one included:
            // a carried body is kinematic while carried and dynamic again on
            // release, and would otherwise come back with the density's mass.
            SetShape(shape);
            m_ShapeScale = scale;
            if (m_Entity.HasComponent<Rigidbody3DComponent>())
            {
                const f32 mass = m_Entity.GetComponent<Rigidbody3DComponent>().m_Mass;
                if (std::isfinite(mass) && mass > 0.0f)
                {
                    if (JPH::BodyLockWrite lock(GetBodyLockInterface(), m_BodyID); lock.Succeeded())
                    {
                        JPH::Body& body = lock.GetBody();
                        if (JPH::MotionProperties* motion = body.GetMotionProperties())
                        {
                            JPH::MassProperties massProperties = body.GetShape()->GetMassProperties();
                            massProperties.ScaleToMass(mass);
                            motion->SetMassProperties(motion->GetAllowedDOFs(), massProperties);
                        }
                    }
                }
            }
            // Jolt does not move a constraint's anchor when a shape change moves
            // the body's centre of mass; the axis lock's anchor is relative to it.
            if (m_AxisLockConstraint != nullptr)
                m_AxisLockConstraint->NotifyShapeChanged(m_BodyID, shape->GetCenterOfMass() - previousCenterOfMass);
        }
    }

    JPH::Ref<JPH::Shape> JoltBody::CreateShapeForBody() const
    {
        JPH::Ref<JPH::Shape> shape = JoltShapes::CreateShapeForEntity(m_Entity);
        if (!shape)
        {
            OLO_CORE_ERROR("Failed to create shape for entity {0}", (u64)m_Entity.GetUUID());
        }
        return shape;
    }

    JPH::BodyCreationSettings JoltBody::CreateBodySettings(const WorldPose& pose, const Rigidbody3DComponent& rigidBodyComponent, JPH::Ref<JPH::Shape> shape) const
    {
        // Convert body type
        EBodyType bodyType = static_cast<EBodyType>(rigidBodyComponent.m_Type);
        JPH::EMotionType motionType = JoltUtils::ToJoltMotionType(bodyType);

        // Get object layer using the physics layer system
        JPH::ObjectLayer objectLayer = JoltLayerInterface::GetObjectLayerForCollider(rigidBodyComponent.m_LayerID, bodyType, rigidBodyComponent.m_IsTrigger);

        // Create body creation settings
        JPH::BodyCreationSettings bodySettings(
            shape,
            JoltUtils::ToJoltVector(pose.Position),
            JoltUtils::ToJoltQuat(pose.Rotation),
            motionType,
            objectLayer);

        // Set additional properties
        bodySettings.mIsSensor = rigidBodyComponent.m_IsTrigger;
        bodySettings.mGravityFactor = rigidBodyComponent.m_DisableGravity ? 0.0f : 1.0f;
        bodySettings.mLinearDamping = rigidBodyComponent.m_LinearDrag;
        bodySettings.mAngularDamping = rigidBodyComponent.m_AngularDrag;
        bodySettings.mUserData = static_cast<u64>(m_Entity.GetUUID());

        // Apply material properties from collider components
        ApplyMaterialProperties(bodySettings);

        // A structural piece (issue #786) is authored Static so it holds the
        // building up, and is switched to Dynamic the instant the support solver
        // condemns it. Jolt allocates MotionProperties at CREATION time only, and
        // a Static body has none — SetMotionType(Dynamic) on one asserts. So a
        // piece that opts into collapse pays for the ability up front. Scoped to
        // exactly those entities: every other static body in the scene keeps its
        // current, cheaper layout.
        const bool allowLaterMotion = motionType != JPH::EMotionType::Dynamic && m_Entity && m_Entity.HasComponent<StructuralNodeComponent>();
        bodySettings.mAllowDynamicOrKinematic = allowLaterMotion;

        // Honour the authored mass — on a Dynamic body, and on a Static piece that
        // is going to BECOME one, where otherwise the mass properties come from
        // the shape's density and a heavy block falls as if it were made of the
        // default material.
        //
        // The finiteness guard covers both: CalculateInertia with a zero or NaN
        // mass is a Jolt assert, and nothing validates m_Mass on the way in. An
        // invalid value is an authoring error, so it is reported rather than
        // silently substituted, and the body falls back to shape-derived mass so
        // it still simulates.
        if (motionType == JPH::EMotionType::Dynamic || allowLaterMotion)
        {
            if (std::isfinite(rigidBodyComponent.m_Mass) && rigidBodyComponent.m_Mass > 0.0f)
            {
                bodySettings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                bodySettings.mMassPropertiesOverride.mMass = rigidBodyComponent.m_Mass;
            }
            else if (motionType == JPH::EMotionType::Dynamic)
            {
                OLO_CORE_WARN("Rigidbody3D on entity {} is Dynamic with a non-positive or non-finite mass ({}); "
                              "falling back to shape-derived mass properties",
                              static_cast<u64>(m_Entity.GetUUID()), rigidBodyComponent.m_Mass);
            }
        }

        return bodySettings;
    }

    void JoltBody::SetupCreatedBody(JPH::BodyID bodyID, const Rigidbody3DComponent& rigidBodyComponent)
    {
        // Convert body type to determine motion type
        EBodyType bodyType = static_cast<EBodyType>(rigidBodyComponent.m_Type);
        JPH::EMotionType motionType = JoltUtils::ToJoltMotionType(bodyType);

        // Set initial velocities
        if (motionType != JPH::EMotionType::Static)
        {
            SetLinearVelocity(rigidBodyComponent.m_InitialLinearVelocity);
            SetAngularVelocity(rigidBodyComponent.m_InitialAngularVelocity);
            SetMaxLinearVelocity(rigidBodyComponent.m_MaxLinearVelocity);
            SetMaxAngularVelocity(rigidBodyComponent.m_MaxAngularVelocity);
        }

        // Store BodyID token in component for easy access
        // Note: We need to get a mutable reference to modify the component
        auto& mutableRigidBodyComponent = m_Entity.GetComponent<Rigidbody3DComponent>();
        mutableRigidBodyComponent.m_RuntimeBodyToken = static_cast<std::uint64_t>(bodyID.GetIndexAndSequenceNumber());

        // Cache initial state
        m_GravityEnabled = !rigidBodyComponent.m_DisableGravity;
        m_LockedAxes = rigidBodyComponent.m_LockedAxes;

        // Create axis lock constraint if needed
        if (m_LockedAxes != EActorAxis::None && motionType != JPH::EMotionType::Static)
        {
            const auto& bodyLockInterface = GetBodyLockInterface();
            JPH::BodyLockWrite lock(bodyLockInterface, bodyID);
            if (lock.Succeeded())
            {
                JPH::Body& body = lock.GetBody();
                CreateAxisLockConstraint(body);
            }
        }
    }

    void JoltBody::CreateJoltBody()
    {
        if (!m_BodyID.IsInvalid())
            return; // Already created

        const auto& rigidBodyComponent = m_Entity.GetComponent<Rigidbody3DComponent>();
        const auto pose = m_Entity.GetScene()->ComputeWorldTRS(m_Entity);
        // A non-finite parent frame has no world pose. Jolt would place the
        // body at NaN and poison every broadphase query that touches it.
        if (!Math::IsFinite(pose.Position) || !Math::IsFinite(glm::vec4(pose.Rotation.x, pose.Rotation.y, pose.Rotation.z, pose.Rotation.w)))
        {
            OLO_CORE_ERROR("Not creating a Jolt body for entity {0}: its world pose is not finite", (u64)m_Entity.GetUUID());
            return;
        }

        // Create shape for the entity
        JPH::Ref<JPH::Shape> shape = CreateShapeForBody();
        if (!shape)
        {
            return; // Error already logged in CreateShapeForBody
        }

        m_ShapeScale = pose.Scale;

        // Create body creation settings
        JPH::BodyCreationSettings bodySettings = CreateBodySettings(pose, rigidBodyComponent, shape);

        // Create the body
        m_BodyID = m_Scene->GetBodyInterface().CreateAndAddBody(bodySettings, JPH::EActivation::Activate);

        if (m_BodyID.IsInvalid())
        {
            OLO_CORE_ERROR("Failed to create Jolt body for entity {0}", (u64)m_Entity.GetUUID());
            return;
        }

        // Setup the created body with initial state and constraints
        SetupCreatedBody(m_BodyID, rigidBodyComponent);

        OLO_CORE_TRACE("Created Jolt body for entity {0}, BodyID: {1}", (u64)m_Entity.GetUUID(), m_BodyID.GetIndex());
    }

    void JoltBody::DestroyJoltBody()
    {
        if (m_BodyID.IsInvalid())
            return;

        // Destroy axis lock constraint first
        DestroyAxisLockConstraint();

        auto& bodyInterface = m_Scene->GetBodyInterface();
        bodyInterface.RemoveBody(m_BodyID);
        bodyInterface.DestroyBody(m_BodyID);

        // Clear runtime body reference in component
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();
            component.m_RuntimeBodyToken = 0;
        }

        m_BodyID = JPH::BodyID();
        OLO_CORE_TRACE("Destroyed Jolt body for entity {0}", (u64)m_Entity.GetUUID());
    }

    void JoltBody::UpdateBodyFromComponents()
    {
        if (m_BodyID.IsInvalid())
            return;

        // Update properties from components
        if (m_Entity.HasComponent<Rigidbody3DComponent>())
        {
            const auto& component = m_Entity.GetComponent<Rigidbody3DComponent>();

            SetMass(component.m_Mass);
            SetLinearDrag(component.m_LinearDrag);
            SetAngularDrag(component.m_AngularDrag);
            SetGravityEnabled(!component.m_DisableGravity);
            SetTrigger(component.m_IsTrigger);
            SetMaxLinearVelocity(component.m_MaxLinearVelocity);
            SetMaxAngularVelocity(component.m_MaxAngularVelocity);
        }

        // Update shape if colliders changed
        JPH::Ref<JPH::Shape> newShape = JoltShapes::CreateShapeForEntity(m_Entity);
        if (newShape)
        {
            SetShape(newShape);
        }
    }

    JPH::BodyInterface& JoltBody::GetBodyInterface()
    {
        return m_Scene->GetBodyInterface();
    }

    const JPH::BodyInterface& JoltBody::GetBodyInterface() const
    {
        return m_Scene->GetBodyInterface();
    }

    const JPH::BodyLockInterface& JoltBody::GetBodyLockInterface() const
    {
        return m_Scene->GetBodyLockInterface();
    }

    void JoltBody::ApplyMaterialProperties(JPH::BodyCreationSettings& bodySettings) const
    {
        // Helper to extract material properties from first available collider component
        // Returns {friction, restitution} pair, with fallback defaults if no collider found
        auto extractMaterialProperties = [this]() -> std::pair<f32, f32>
        {
            // Check collider components in priority order: Box > Sphere > Capsule > Mesh > ConvexMesh > TriangleMesh

            // Template helper to check component and extract material if present
            auto tryExtractMaterial = [this]<typename ColliderType>() -> std::optional<std::pair<f32, f32>>
            {
                if (m_Entity.HasComponent<ColliderType>())
                {
                    const auto& collider = m_Entity.GetComponent<ColliderType>();
                    return std::make_pair(
                        collider.m_Material.GetStaticFriction(),
                        collider.m_Material.GetRestitution());
                }
                return std::nullopt;
            };

            // Try each collider type in priority order
            if (auto material = tryExtractMaterial.template operator()<BoxCollider3DComponent>())
                return *material;
            if (auto material = tryExtractMaterial.template operator()<SphereCollider3DComponent>())
                return *material;
            if (auto material = tryExtractMaterial.template operator()<CapsuleCollider3DComponent>())
                return *material;
            if (auto material = tryExtractMaterial.template operator()<MeshCollider3DComponent>())
                return *material;
            if (auto material = tryExtractMaterial.template operator()<ConvexMeshCollider3DComponent>())
                return *material;
            if (auto material = tryExtractMaterial.template operator()<TriangleMeshCollider3DComponent>())
                return *material;

            // Fallback defaults if no collider component found
            return { 0.5f, 0.0f }; // {friction, restitution}
        };

        // Extract material properties and apply to body settings
        auto [friction, restitution] = extractMaterialProperties();
        bodySettings.mFriction = friction;
        bodySettings.mRestitution = restitution;
    }

} // namespace OloEngine
