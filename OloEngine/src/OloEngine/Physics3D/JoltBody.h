#pragma once

#include "Physics3DTypes.h"
#include "JoltUtils.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Pose.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Core/Reference.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLockInterface.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>

namespace OloEngine
{

    class JoltScene; // Forward declaration

    struct PrimitiveColliderGizmo
    {
        enum class Kind
        {
            Box,
            Sphere,
            Capsule
        };

        Kind Type;
        glm::vec3 Center;
        glm::quat Rotation;
        // Box half extents, or radius (X) and cylinder half height (Y).
        glm::vec3 Dimensions;
    };

    class JoltBody : public RefCounted
    {
      public:
        JoltBody(Entity entity, JoltScene* scene);
        ~JoltBody();

        // Entity access
        Entity GetEntity() const
        {
            return m_Entity;
        }
        UUID GetEntityID() const
        {
            return m_Entity.GetUUID();
        }

        // Jolt body access
        JPH::BodyID GetBodyID() const
        {
            return m_BodyID;
        }
        [[nodiscard]] bool IsValid() const
        {
            return !m_BodyID.IsInvalid();
        }

        // Body type
        bool IsStatic() const;
        bool IsDynamic() const;
        bool IsKinematic() const;
        void SetBodyType(EBodyType bodyType);
        EBodyType GetBodyType() const;

        // Whether SetBodyType(Dynamic/Kinematic) is legal on this body. Jolt
        // allocates MotionProperties at CREATION time only, so a body created
        // Static has none and switching its motion type would assert. The
        // allocation is requested by BodyCreationSettings::mAllowDynamicOrKinematic,
        // which CreateBodySettings sets for structural pieces (issue #786).
        // A caller that needs a static body to start moving must check this and
        // rebuild the body if it returns false — the flag depends on what
        // components existed when the body was built.
        [[nodiscard]] bool CanBecomeDynamic() const;

        // Collision properties
        void SetCollisionLayer(u32 layerID);
        u32 GetCollisionLayer() const;

        // Route this body onto the dedicated Jolt DEBRIS object layer
        // (ObjectLayers::DEBRIS == 4). Debris collides with static + moving
        // geometry but NOT with the player: ObjectLayerPairFilter does not pair
        // CHARACTER with DEBRIS, and the character controller drives its update
        // through that filter (GetDefaultLayerFilter(CHARACTER)), so it never even
        // queries debris bodies (the controller's ignore-mask, keyed on the
        // unrelated CollisionLayers::Debris == 7, is a redundant second guard).
        // This is a RAW Jolt object-layer write — distinct from SetCollisionLayer,
        // which maps a CollisionLayers/PhysicsLayerManager id and never reaches the
        // built-in DEBRIS layer. Runtime-only; not reflected into the component.
        void SetToDebrisLayer();

        void SetTrigger(bool isTrigger);
        bool IsTrigger() const;

        // Transform. The position is the body's ORIGIN: the entity's Translation, and
        // what SetPosition writes. The centre of mass is a different point as soon as a
        // collider has an offset or the shape is a hull or a compound.
        glm::vec3 GetPosition() const;
        void SetPosition(const glm::vec3& position);
        glm::vec3 GetCenterOfMassPosition() const;

        glm::quat GetRotation() const;
        void SetRotation(const glm::quat& rotation);

        void SetTransform(const glm::vec3& position, const glm::quat& rotation);

        // For kinematic bodies
        void MoveKinematic(const glm::vec3& targetPosition, const glm::quat& targetRotation, f32 deltaTime);
        void Rotate(const glm::vec3& rotationTimesDeltaTime);

        // Mass properties (for dynamic bodies)
        f32 GetMass() const;
        void SetMass(f32 mass);

        // Drag properties
        void SetLinearDrag(f32 linearDrag);
        f32 GetLinearDrag() const;

        void SetAngularDrag(f32 angularDrag);
        f32 GetAngularDrag() const;

        // Velocity (for dynamic and kinematic bodies)
        glm::vec3 GetLinearVelocity() const;
        void SetLinearVelocity(const glm::vec3& velocity);

        glm::vec3 GetAngularVelocity() const;
        void SetAngularVelocity(const glm::vec3& velocity);

        // Velocity limits
        f32 GetMaxLinearVelocity() const;
        void SetMaxLinearVelocity(f32 maxVelocity);

        f32 GetMaxAngularVelocity() const;
        void SetMaxAngularVelocity(f32 maxVelocity);

        // Gravity (for dynamic bodies)
        bool GetGravityEnabled() const;
        void SetGravityEnabled(bool enabled);

        // Forces and impulses (for dynamic bodies)
        void AddForce(const glm::vec3& force, EForceMode forceMode = EForceMode::Force, bool forceWake = true);
        void AddForce(const glm::vec3& force, const glm::vec3& location, EForceMode forceMode = EForceMode::Force, bool forceWake = true);
        void AddTorque(const glm::vec3& torque, bool forceWake = true);
        // Angular impulse (kg·m²/s about the COM) applied directly — independent
        // of the frame timestep, unlike AddTorque which integrates torque·dt.
        void AddAngularImpulse(const glm::vec3& angularImpulse, bool forceWake = true);
        void AddRadialImpulse(const glm::vec3& origin, f32 radius, f32 strength, EFalloffMode falloff, bool velocityChange);

        // Sleep state
        bool IsSleeping() const;
        void SetSleepState(bool sleep);

        // Collision detection
        void SetCollisionDetectionMode(ECollisionDetectionType collisionDetection);
        ECollisionDetectionType GetCollisionDetectionMode() const;

        // Axis locking
        void SetAxisLock(EActorAxis axis, bool locked, bool forceWake = true);
        bool IsAxisLocked(EActorAxis axis) const;
        EActorAxis GetLockedAxes() const;

        // Shape management. A caller that needs a concrete shape type checks
        // GetShape()->GetSubType(), as FluidSystem does. A lone collider with an
        // offset arrives as a RotatedTranslatedShape around its primitive.
        void SetShape(JPH::RefConst<JPH::Shape> shape);
        JPH::RefConst<JPH::Shape> GetShape() const;
        // The entity's WorldPose scale the current shape was built for, and a
        // rebuild for the scale it has now. A root whose scale changes at runtime,
        // a mirror flip above all, needs both (issue #1831): its split rotation
        // moves with the mirror, and a shape built for the old scale would be
        // rotated where it should be mirrored.
        [[nodiscard]] const glm::vec3& GetShapeScale() const
        {
            return m_ShapeScale;
        }
        // Whether `scale` is a different scale from the one the shape was built
        // for: any sign flip, or a magnitude that moved by more than one part in
        // 1e5. Not bit-exact, because a split scale comes from column lengths
        // that wobble in the last bits as the rotation changes, and a mirrored
        // or carried body would otherwise rebuild its shape on every frame it
        // turns.
        [[nodiscard]] bool ShapeScaleDiffers(const glm::vec3& scale) const
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                if (std::signbit(scale[axis]) != std::signbit(m_ShapeScale[axis]) ||
                    std::abs(scale[axis] - m_ShapeScale[axis]) > 1.0e-5f * std::max(1.0f, std::abs(m_ShapeScale[axis])))
                    return true;
            }
            return false;
        }
        void RebuildShapeForCurrentScale();
        void CollectPrimitiveColliderGizmos(TArray<PrimitiveColliderGizmo>& out) const;

        // Activation
        void Activate();
        void Deactivate();
        bool IsActive() const;

      private:
        // Internal Jolt body management
        void CreateJoltBody();
        void DestroyJoltBody();
        void UpdateBodyFromComponents();

        // Helper methods
        JPH::BodyInterface& GetBodyInterface();
        const JPH::BodyInterface& GetBodyInterface() const;
        const JPH::BodyLockInterface& GetBodyLockInterface() const;

        // Body creation helpers
        JPH::Ref<JPH::Shape> CreateShapeForBody() const;
        // Takes the composed WorldPose (issue #1797): an authored TransformComponent
        // value is parent-local and cannot be passed here (the #1714 bug class).
        JPH::BodyCreationSettings CreateBodySettings(const WorldPose& pose, const Rigidbody3DComponent& rigidBodyComponent, JPH::Ref<JPH::Shape> shape) const;
        void SetupCreatedBody(JPH::BodyID bodyID, const Rigidbody3DComponent& rigidBodyComponent);

        // Material application
        void ApplyMaterialProperties(JPH::BodyCreationSettings& bodySettings) const;

        // Axis locking constraint management
        void CreateAxisLockConstraint(JPH::Body& body);
        void DestroyAxisLockConstraint();
        void OnAxisLockUpdated(bool forceWake);

      private:
        Entity m_Entity;
        JoltScene* m_Scene;
        JPH::BodyID m_BodyID;
        JPH::Ref<JPH::SixDOFConstraint> m_AxisLockConstraint = nullptr;

        // Cached properties
        glm::vec3 m_ShapeScale{ 1.0f };
        EActorAxis m_LockedAxes = EActorAxis::None;
        bool m_GravityEnabled = true;
    };

} // namespace OloEngine
