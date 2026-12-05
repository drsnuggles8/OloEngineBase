#pragma once

// The named resource channels of the gameplay schedule (issue #453).
//
// A system declares what it reads and writes against these names, and
// SystemScheduler derives the execution order from the declarations. They live in
// a header so that a native game module (issue #1731) declares its systems against
// the SAME constants the engine's systems use: the derived edges connect exact
// string matches only, so a retyped literal would drop its edges with no error.
//
// A game module names its own channels with its module prefix ("Kestrel.Probe")
// and keeps them in its own header; only engine-wide channels belong here.

#include <string_view>

namespace OloEngine
{
    // Named resource channels for the gameplay schedule below — constants, not
    // ad-hoc string literals at each declaration site, so a channel can never
    // silently fork into two spellings (the derived edges only connect EXACT
    // matches; a typo'd channel would just drop its edges without any error).
    namespace GameplayChannel
    {
        // Component-space TransformComponent data (Translation/Rotation/Scale).
        inline constexpr std::string_view kLocalTransforms = "LocalTransforms";
        // Parent-composed world matrices published by PropagateWorldTransforms.
        // No in-schedule reader today — rendering and external queries consume
        // it after the tick — but writers/readers declared against it keep the
        // compose pass ordered after every local-transform mover (WAR edges).
        inline constexpr std::string_view kWorldTransforms = "WorldTransforms";
        // The skeleton POSE: Skeleton::m_LocalTransforms / m_GlobalTransforms /
        // m_FinalBoneMatrices, which both animation systems write in place (their
        // IK, spring-bone, noise and foot-IK post passes run inside them). Before
        // issue #1533 nothing inside the tick read the pose, so the writes went
        // undeclared; now PropagateTransforms composes BoneAttachmentComponent
        // children against it and PhysicsKick drives skeleton-attached cloth from
        // it, and both must see THIS tick's pose. Every system that writes the
        // pose declares Writes(kSkeletonPose) — a writer that does not is a reader
        // racing it the day either is marked Parallelizable.
        inline constexpr std::string_view kSkeletonPose = "SkeletonPose";
        // Morph-target weights sampled by the animation systems.
        inline constexpr std::string_view kMorphWeights = "MorphWeights";
        // Pending per-entity root-motion deltas extracted by the animation
        // systems (AnimationStateComponent / AnimationGraphComponent runtime
        // fields), consumed by RootMotionApply — which turns them into character-
        // controller displacement or TransformComponent writes BEFORE PhysicsKick
        // integrates controller velocity (issue #631).
        inline constexpr std::string_view kRootMotion = "RootMotion";
        // The per-entity clip lists (AnimationStateComponent::m_AvailableClips):
        // written by the live-retargeting bake, sampled by both animation
        // systems (issue #631).
        inline constexpr std::string_view kAnimationClips = "AnimationClips";
        // AnimationGraphComponent::Parameters (+ stride-warped state playback
        // rates): written by the locomotion controller, consumed by the graph
        // evaluation (issue #631).
        inline constexpr std::string_view kAnimationParams = "AnimationParams";
        // The rebuilt SceneSpatialIndex.
        inline constexpr std::string_view kSpatialIndex = "SpatialIndex";
        // AI sight-sensing results.
        inline constexpr std::string_view kPerception = "Perception";
        // Per-agent flocking steering forces (BoidComponent::m_SteeringForce):
        // written by the worker-side BoidSteering solve, consumed by the
        // game-thread BoidMovement integrator (issue #731). A channel of its
        // own — NOT kLocalTransforms — is what lets the expensive half be
        // marked Parallelizable while the transform write stays pinned.
        inline constexpr std::string_view kBoidSteering = "BoidSteering";
        // The in-flight physics world step: written by PhysicsKick (launching the
        // task), consumed by PhysicsFence (joining it). Any system declaring
        // NEITHER this channel NOR a physics-touched channel may sit between them
        // — the physics shadow.
        inline constexpr std::string_view kPhysicsInFlight = "PhysicsInFlight";
        // Forces/impulses queued on Jolt bodies BEFORE the step (fluid coupling
        // today; queue-before-step contract, see JoltBody::AddForce). Written by
        // Fluid, consumed by PhysicsKick whose step integrates them.
        inline constexpr std::string_view kBodyForces = "BodyForces";
        // The scene-level atmosphere settings WeatherSystem::ApplyBlended
        // rewrites every tick (WindSettings / FogSettings / Precipitation).
        // Declared so a reader that needs THIS tick's wind — SailSystem — has a
        // real RAW edge to it rather than inheriting the order from the
        // registration tie-break, which would silently become a race the day
        // either system is marked Parallelizable (issue #899).
        inline constexpr std::string_view kWeather = "AtmosphereSettings";
    } // namespace GameplayChannel
} // namespace OloEngine
