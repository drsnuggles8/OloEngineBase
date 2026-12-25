#include "OloEnginePCH.h"
#include "ParticleSystem.h"
#include "OloEngine/Particle/GPUParticleData.h"
#include "OloEngine/Math/Math.h"
#include "OloEngine/Renderer/RenderCommand.h"
#include "OloEngine/Task/Task.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace OloEngine
{
    ParticleSystem::ParticleSystem(u32 maxParticles)
        : m_Pool(maxParticles)
    {
        m_TrailData.Resize(maxParticles, TrailModule.MaxTrailPoints);
    }

    ParticleSystem::ParticleSystem(const ParticleSystem& other)
        : m_Pool(other.m_Pool), m_TrailData(other.m_TrailData), m_PendingTriggers(other.m_PendingTriggers), m_SortedIndices(other.m_SortedIndices), m_SortDistances(other.m_SortDistances), m_JoltScene(other.m_JoltScene), m_EmitterPosition(other.m_EmitterPosition), m_BoundingSphere(other.m_BoundingSphere), m_ParentVelocity(other.m_ParentVelocity), m_Time(other.m_Time), m_LODSpawnRateMultiplier(other.m_LODSpawnRateMultiplier), m_HasWarmedUp(other.m_HasWarmedUp), Playing(other.Playing), Looping(other.Looping), Duration(other.Duration), PlaybackSpeed(other.PlaybackSpeed), WarmUpTime(other.WarmUpTime), SimulationSpace(other.SimulationSpace), BlendMode(other.BlendMode), RenderMode(other.RenderMode), DepthSortEnabled(other.DepthSortEnabled), UseGPU(other.UseGPU), WindInfluence(other.WindInfluence), GPUNoiseStrength(other.GPUNoiseStrength), GPUNoiseFrequency(other.GPUNoiseFrequency), GPUGroundCollision(other.GPUGroundCollision), GPUGroundY(other.GPUGroundY), GPUCollisionBounce(other.GPUCollisionBounce), GPUCollisionFriction(other.GPUCollisionFriction), SoftParticlesEnabled(other.SoftParticlesEnabled), SoftParticleDistance(other.SoftParticleDistance), VelocityInheritance(other.VelocityInheritance), LODDistance1(other.LODDistance1), LODMaxDistance(other.LODMaxDistance), Emitter(other.Emitter), ColorModule(other.ColorModule), SizeModule(other.SizeModule), VelocityModule(other.VelocityModule), RotationModule(other.RotationModule), GravityModule(other.GravityModule), DragModule(other.DragModule), NoiseModule(other.NoiseModule), CollisionModule(other.CollisionModule), ForceFields(other.ForceFields), TrailModule(other.TrailModule), SubEmitterModule(other.SubEmitterModule), TextureSheetModule(other.TextureSheetModule), m_Random(other.m_Random), m_RandomSeeded(other.m_RandomSeeded)
    {
    }

    ParticleSystem& ParticleSystem::operator=(const ParticleSystem& other)
    {
        if (this == &other)
        {
            return *this;
        }

        // The GPU system does not survive an assignment, so its last emit
        // request must not either — reporting the previous system's request
        // is the stale-diagnostic failure this field exists to avoid (#1171).
        // BELOW the self-assignment guard on purpose: `a = a` leaves every
        // other member alone, so clearing this one there would make a no-op
        // assignment destroy a live diagnostic.
        m_LastGpuEmitRequest = 0;

        // Copy all public settings
        Playing = other.Playing;
        Looping = other.Looping;
        Duration = other.Duration;
        PlaybackSpeed = other.PlaybackSpeed;
        WarmUpTime = other.WarmUpTime;
        SimulationSpace = other.SimulationSpace;
        BlendMode = other.BlendMode;
        RenderMode = other.RenderMode;
        DepthSortEnabled = other.DepthSortEnabled;
        UseGPU = other.UseGPU;
        WindInfluence = other.WindInfluence;
        GPUNoiseStrength = other.GPUNoiseStrength;
        GPUNoiseFrequency = other.GPUNoiseFrequency;
        GPUGroundCollision = other.GPUGroundCollision;
        GPUGroundY = other.GPUGroundY;
        GPUCollisionBounce = other.GPUCollisionBounce;
        GPUCollisionFriction = other.GPUCollisionFriction;
        SoftParticlesEnabled = other.SoftParticlesEnabled;
        SoftParticleDistance = other.SoftParticleDistance;
        VelocityInheritance = other.VelocityInheritance;
        LODDistance1 = other.LODDistance1;
        LODMaxDistance = other.LODMaxDistance;
        Emitter = other.Emitter;
        ColorModule = other.ColorModule;
        SizeModule = other.SizeModule;
        VelocityModule = other.VelocityModule;
        RotationModule = other.RotationModule;
        GravityModule = other.GravityModule;
        DragModule = other.DragModule;
        NoiseModule = other.NoiseModule;
        CollisionModule = other.CollisionModule;
        ForceFields = other.ForceFields;
        TrailModule = other.TrailModule;
        SubEmitterModule = other.SubEmitterModule;
        TextureSheetModule = other.TextureSheetModule;

        // Copy private state
        m_Pool = other.m_Pool;
        m_TrailData = other.m_TrailData;
        m_PendingTriggers = other.m_PendingTriggers;
        m_SortedIndices = other.m_SortedIndices;
        m_SortDistances = other.m_SortDistances;
        m_JoltScene = other.m_JoltScene;
        m_EmitterPosition = other.m_EmitterPosition;
        m_BoundingSphere = other.m_BoundingSphere;
        m_ParentVelocity = other.m_ParentVelocity;
        m_Time = other.m_Time;
        m_LODSpawnRateMultiplier = other.m_LODSpawnRateMultiplier;
        m_HasWarmedUp = other.m_HasWarmedUp;
        m_Random = other.m_Random;
        m_RandomSeeded = other.m_RandomSeeded;

        // GPU system is not copied — it will be lazily initialized on next Update
        m_GPUSystem.Reset();

        return *this;
    }

    bool ParticleSystem::HasSameSettings(const ParticleSystem& other) const
    {
        // Mirrors the "public settings" block of the copy assignment above,
        // minus `Playing` (see the declaration). Keep the two in step: a setting
        // missing here is one the editor cannot undo.
        return Looping == other.Looping && Math::BitwiseEqual(Duration, other.Duration) &&
               Math::BitwiseEqual(PlaybackSpeed, other.PlaybackSpeed) &&
               Math::BitwiseEqual(WarmUpTime, other.WarmUpTime) && SimulationSpace == other.SimulationSpace &&
               BlendMode == other.BlendMode && RenderMode == other.RenderMode &&
               DepthSortEnabled == other.DepthSortEnabled && UseGPU == other.UseGPU &&
               Math::BitwiseEqual(WindInfluence, other.WindInfluence) &&
               Math::BitwiseEqual(GPUNoiseStrength, other.GPUNoiseStrength) &&
               Math::BitwiseEqual(GPUNoiseFrequency, other.GPUNoiseFrequency) &&
               GPUGroundCollision == other.GPUGroundCollision && Math::BitwiseEqual(GPUGroundY, other.GPUGroundY) &&
               Math::BitwiseEqual(GPUCollisionBounce, other.GPUCollisionBounce) &&
               Math::BitwiseEqual(GPUCollisionFriction, other.GPUCollisionFriction) &&
               SoftParticlesEnabled == other.SoftParticlesEnabled &&
               Math::BitwiseEqual(SoftParticleDistance, other.SoftParticleDistance) &&
               Math::BitwiseEqual(VelocityInheritance, other.VelocityInheritance) &&
               Math::BitwiseEqual(LODDistance1, other.LODDistance1) &&
               Math::BitwiseEqual(LODMaxDistance, other.LODMaxDistance) && Emitter.HasSameSettings(other.Emitter) &&
               ColorModule == other.ColorModule && SizeModule == other.SizeModule &&
               VelocityModule == other.VelocityModule && RotationModule == other.RotationModule &&
               GravityModule == other.GravityModule && DragModule == other.DragModule &&
               NoiseModule == other.NoiseModule && CollisionModule == other.CollisionModule &&
               ForceFields == other.ForceFields && TrailModule == other.TrailModule &&
               SubEmitterModule == other.SubEmitterModule && TextureSheetModule == other.TextureSheetModule &&
               GetMaxParticles() == other.GetMaxParticles();
    }

    ParticleSystem::ParticleSystem(ParticleSystem&& other) noexcept
        : m_Pool(std::move(other.m_Pool)), m_TrailData(std::move(other.m_TrailData)), m_GPUSystem(std::move(other.m_GPUSystem)), m_PendingTriggers(std::move(other.m_PendingTriggers)), m_SortedIndices(std::move(other.m_SortedIndices)), m_SortDistances(std::move(other.m_SortDistances)), m_JoltScene(other.m_JoltScene), m_EmitterPosition(other.m_EmitterPosition), m_BoundingSphere(other.m_BoundingSphere), m_ParentVelocity(other.m_ParentVelocity), m_Time(other.m_Time), m_LODSpawnRateMultiplier(other.m_LODSpawnRateMultiplier), m_HasWarmedUp(other.m_HasWarmedUp), Playing(other.Playing), Looping(other.Looping), Duration(other.Duration), PlaybackSpeed(other.PlaybackSpeed), WarmUpTime(other.WarmUpTime), SimulationSpace(other.SimulationSpace), BlendMode(other.BlendMode), RenderMode(other.RenderMode), DepthSortEnabled(other.DepthSortEnabled), UseGPU(other.UseGPU), WindInfluence(other.WindInfluence), GPUNoiseStrength(other.GPUNoiseStrength), GPUNoiseFrequency(other.GPUNoiseFrequency), GPUGroundCollision(other.GPUGroundCollision), GPUGroundY(other.GPUGroundY), GPUCollisionBounce(other.GPUCollisionBounce), GPUCollisionFriction(other.GPUCollisionFriction), SoftParticlesEnabled(other.SoftParticlesEnabled), SoftParticleDistance(other.SoftParticleDistance), VelocityInheritance(other.VelocityInheritance), LODDistance1(other.LODDistance1), LODMaxDistance(other.LODMaxDistance), Emitter(std::move(other.Emitter)), ColorModule(other.ColorModule), SizeModule(other.SizeModule), VelocityModule(other.VelocityModule), RotationModule(other.RotationModule), GravityModule(other.GravityModule), DragModule(other.DragModule), NoiseModule(other.NoiseModule), CollisionModule(other.CollisionModule), ForceFields(std::move(other.ForceFields)), TrailModule(other.TrailModule), SubEmitterModule(std::move(other.SubEmitterModule)), TextureSheetModule(other.TextureSheetModule), m_Random(other.m_Random), m_RandomSeeded(other.m_RandomSeeded)
    {
    }

    ParticleSystem& ParticleSystem::operator=(ParticleSystem&& other) noexcept
    {
        if (this == &other)
        {
            return *this;
        }

        // The GPU system does not survive an assignment, so its last emit
        // request must not either — reporting the previous system's request
        // is the stale-diagnostic failure this field exists to avoid (#1171).
        // BELOW the self-assignment guard on purpose: `a = a` leaves every
        // other member alone, so clearing this one there would make a no-op
        // assignment destroy a live diagnostic.
        m_LastGpuEmitRequest = 0;

        Playing = other.Playing;
        Looping = other.Looping;
        Duration = other.Duration;
        PlaybackSpeed = other.PlaybackSpeed;
        WarmUpTime = other.WarmUpTime;
        SimulationSpace = other.SimulationSpace;
        BlendMode = other.BlendMode;
        RenderMode = other.RenderMode;
        DepthSortEnabled = other.DepthSortEnabled;
        UseGPU = other.UseGPU;
        WindInfluence = other.WindInfluence;
        GPUNoiseStrength = other.GPUNoiseStrength;
        GPUNoiseFrequency = other.GPUNoiseFrequency;
        GPUGroundCollision = other.GPUGroundCollision;
        GPUGroundY = other.GPUGroundY;
        GPUCollisionBounce = other.GPUCollisionBounce;
        GPUCollisionFriction = other.GPUCollisionFriction;
        SoftParticlesEnabled = other.SoftParticlesEnabled;
        SoftParticleDistance = other.SoftParticleDistance;
        VelocityInheritance = other.VelocityInheritance;
        LODDistance1 = other.LODDistance1;
        LODMaxDistance = other.LODMaxDistance;
        Emitter = std::move(other.Emitter);
        ColorModule = other.ColorModule;
        SizeModule = other.SizeModule;
        VelocityModule = other.VelocityModule;
        RotationModule = other.RotationModule;
        GravityModule = other.GravityModule;
        DragModule = other.DragModule;
        NoiseModule = other.NoiseModule;
        CollisionModule = other.CollisionModule;
        ForceFields = std::move(other.ForceFields);
        TrailModule = other.TrailModule;
        SubEmitterModule = std::move(other.SubEmitterModule);
        TextureSheetModule = other.TextureSheetModule;

        m_Pool = std::move(other.m_Pool);
        m_TrailData = std::move(other.m_TrailData);
        m_GPUSystem = std::move(other.m_GPUSystem);
        m_PendingTriggers = std::move(other.m_PendingTriggers);
        m_SortedIndices = std::move(other.m_SortedIndices);
        m_SortDistances = std::move(other.m_SortDistances);
        m_JoltScene = other.m_JoltScene;
        m_EmitterPosition = other.m_EmitterPosition;
        m_BoundingSphere = other.m_BoundingSphere;
        m_ParentVelocity = other.m_ParentVelocity;
        m_Time = other.m_Time;
        m_LODSpawnRateMultiplier = other.m_LODSpawnRateMultiplier;
        m_HasWarmedUp = other.m_HasWarmedUp;
        m_Random = other.m_Random;
        m_RandomSeeded = other.m_RandomSeeded;

        return *this;
    }

    void ParticleSystem::SetMaxParticles(u32 maxParticles)
    {
        OLO_PROFILE_FUNCTION();

        m_Pool.Resize(maxParticles);
        m_TrailData.Resize(maxParticles, TrailModule.MaxTrailPoints);
    }

    void ParticleSystem::Rebase(const glm::vec3& shift)
    {
        OLO_PROFILE_FUNCTION();

        m_EmitterPosition += shift;
        m_BoundingSphere.Center += shift;
        if (SimulationSpace == ParticleSpace::Local)
            return;

        for (u32 i = 0; i < m_Pool.GetAliveCount(); ++i)
        {
            m_Pool.m_Positions[i] += shift;
            m_Pool.m_PrevPositions[i] += shift; // or the first frame's motion vectors carry the shift
        }
        m_TrailData.Rebase(shift);

        // The authored world-space shapes that act on those positions.
        for (auto& field : ForceFields)
            field.Position += shift;
        CollisionModule.PlaneOffset += glm::dot(CollisionModule.PlaneNormal, shift);
        GPUGroundY += shift.y;
    }

    void ParticleSystem::UpdateLOD(const glm::vec3& cameraPosition, const glm::vec3& emitterPosition)
    {
        OLO_PROFILE_FUNCTION();

        f32 dist = glm::length(cameraPosition - emitterPosition);
        if (dist >= LODMaxDistance)
        {
            m_LODSpawnRateMultiplier = 0.0f;
        }
        else if (dist <= LODDistance1 || LODMaxDistance <= LODDistance1)
        {
            m_LODSpawnRateMultiplier = 1.0f;
        }
        else
        {
            // Smooth linear falloff between LODDistance1 (full rate) and LODMaxDistance (zero)
            m_LODSpawnRateMultiplier = (LODMaxDistance - dist) / (LODMaxDistance - LODDistance1);
        }
    }

    void ParticleSystem::Update(f32 dt, const glm::vec3& emitterPosition, const glm::vec3& parentVelocity, const glm::quat& emitterRotation,
                                const glm::vec3& emitterMirror)
    {
        OLO_PROFILE_FUNCTION();

        // After Playing flips to false (non-looping system reached Duration),
        // we still need to tick existing alive particles down to expiration —
        // otherwise the last cohort of an explosion freezes mid-fade. Bail
        // only when there's truly nothing left to update.
        if (!Playing && m_Pool.GetAliveCount() == 0)
        {
            return;
        }

        // Warm-up: pre-simulate iteratively to avoid stack overflow risk
        if (!m_HasWarmedUp && WarmUpTime > 0.0f)
        {
            m_HasWarmedUp = true;
            constexpr f32 warmUpStep = 1.0f / 60.0f;
            f32 remaining = WarmUpTime;
            while (remaining > 0.0f)
            {
                f32 step = std::min(remaining, warmUpStep);
                UpdateInternal(step, emitterPosition, parentVelocity, emitterRotation, emitterMirror);
                remaining -= step;
            }
            return;
        }
        m_HasWarmedUp = true;

        UpdateInternal(dt, emitterPosition, parentVelocity, emitterRotation, emitterMirror);
    }

    void ParticleSystem::UpdateInternal(f32 dt, const glm::vec3& emitterPosition, const glm::vec3& parentVelocity, const glm::quat& emitterRotation,
                                        const glm::vec3& emitterMirror)
    {
        OLO_PROFILE_FUNCTION();

        f32 scaledDt = dt * PlaybackSpeed;
        m_Time += scaledDt;
        m_EmitterPosition = emitterPosition;
        m_ParentVelocity = parentVelocity;

        // Recompute bounding sphere: center at emitter, conservative radius based
        // on emitter properties to avoid an O(N) velocity scan every frame.
        {
            f32 maxSpeed = Emitter.InitialSpeed + Emitter.SpeedVariance;
            f32 velocityExpansion = maxSpeed * Duration;
            f32 radius = std::max(LODMaxDistance + velocityExpansion, LODMaxDistance * 1.5f);
            m_BoundingSphere = BoundingSphere(emitterPosition, radius);
        }

        // Check duration. Once a non-looping system has emitted its full
        // budget we stop emission, but we deliberately do NOT return — the
        // alive particles still need their lifetime ticked down so the
        // pool drains to empty instead of freezing.
        bool emissionAllowed = Playing;
        if (!Looping && m_Time >= Duration)
        {
            Playing = false;
            emissionAllowed = false;
        }

        if (Looping && m_Time >= Duration)
        {
            m_Time -= Duration;
            Emitter.Reset();
        }

        // GPU path: emit on CPU, simulate on GPU. Pass emissionAllowed so
        // the GPU branch respects the same Playing/Looping/Duration gate
        // as the CPU branch — without it, a non-looping system would keep
        // spawning particles past its Duration.
        //
        // UseGPU is an AUTHORED flag, so it can arrive on a process with no
        // graphics device at all (OloServer, functional tests) — where the
        // lazy GPUParticleSystem init below would call through null loader
        // pointers and crash. ADR 0011 amendment (86): the server is
        // renderer-free and authored content cannot override that; demote to
        // the CPU simulation instead, once, loudly.
        if (UseGPU)
        {
            if (RenderCommand::IsDeviceAvailable())
            {
                UpdateGPU(scaledDt, emitterPosition, emitterRotation, emitterMirror, emissionAllowed);
                m_PendingTriggers.Reset();
                return;
            }
            static bool s_WarnedNoDevice = false;
            if (!s_WarnedNoDevice)
            {
                s_WarnedNoDevice = true;
                OLO_CORE_WARN("ParticleSystem: UseGPU authored but no graphics device is available "
                              "(headless / OloServer) — simulating on the CPU instead");
            }
        }

        // CPU path — continued below
        // Determine emission position based on simulation space
        glm::vec3 emitPos = (SimulationSpace == ParticleSpace::Local) ? glm::vec3(0.0f) : emitterPosition;

        // Clear pending sub-emitter triggers from previous frame
        m_PendingTriggers.Reset();

        // 1. Emit new particles (with LOD rate multiplier passed as parameter)
        // Skip emission when the system has stopped playing (e.g. a non-
        // looping system that exceeded its Duration); the rest of the
        // function still runs so existing particles tick down.
        u32 prevAlive = m_Pool.GetAliveCount();
        if (emissionAllowed)
        {
            Emitter.Update(scaledDt, m_Pool, emitPos, m_LODSpawnRateMultiplier, emitterRotation, emitterMirror, m_Random);
        }
        u32 newAlive = m_Pool.GetAliveCount();

        // Apply velocity inheritance: add parent entity velocity to newly spawned particles
        if (std::abs(VelocityInheritance) > 1e-6f && newAlive > prevAlive)
        {
            glm::vec3 inherited = m_ParentVelocity * VelocityInheritance;
            for (u32 i = prevAlive; i < newAlive; ++i)
            {
                m_Pool.m_Velocities[i] += inherited;
                m_Pool.m_InitialVelocities[i] += inherited;
            }
        }

        // Fire OnBirth sub-emitter triggers for newly spawned particles
        if (SubEmitterModule.Enabled && newAlive > prevAlive)
        {
            for (const auto& entry : SubEmitterModule.Entries)
            {
                if (entry.Trigger == SubEmitterEvent::OnBirth)
                {
                    for (u32 i = prevAlive; i < newAlive; ++i)
                    {
                        SubEmitterTriggerInfo trigger;
                        trigger.Position = m_Pool.m_Positions[i];
                        trigger.Velocity = entry.InheritVelocity ? m_Pool.m_Velocities[i] * entry.InheritVelocityScale : glm::vec3(0.0f);
                        trigger.Event = SubEmitterEvent::OnBirth;
                        trigger.ChildSystemIndex = entry.ChildSystemIndex;
                        trigger.EmitCount = entry.EmitCount;
                        m_PendingTriggers.Add(trigger);
                    }
                }
            }
        }

        // Initialize trails for newly spawned particles
        if (TrailModule.Enabled)
        {
            for (u32 i = prevAlive; i < newAlive; ++i)
            {
                m_TrailData.ClearTrail(i);
            }
        }

        // 2. Apply modules — independent modules run concurrently with the velocity chain
        // Color, Size, and Rotation only write m_Colors/m_Sizes/m_Rotations respectively,
        // so they are safe to run in parallel with the velocity chain (Gravity→Drag→Noise→Velocity).
        // Snapshot prev rotation & size before integration so renderers can reconstruct
        // the previous-frame billboard quad basis / mesh model matrix for RT3 velocity.
        // Newly-emitted particles already have m_PrevRotations / m_PrevSizes seeded to
        // their spawn values in ParticleEmitter, matching the m_PrevPositions contract.
        {
            u32 snapshotCount = m_Pool.GetAliveCount();
            for (u32 i = 0; i < snapshotCount; ++i)
            {
                m_Pool.m_PrevRotations[i] = m_Pool.m_Rotations[i];
                m_Pool.m_PrevSizes[i] = m_Pool.m_Sizes[i];
            }
        }
        bool useParallelModules = m_Pool.GetAliveCount() >= 256 && (ColorModule.Enabled || SizeModule.Enabled || RotationModule.Enabled);

        Tasks::TTask<void> colorTask;
        Tasks::TTask<void> sizeTask;
        Tasks::TTask<void> rotationTask;

        if (useParallelModules)
        {
            if (ColorModule.Enabled)
                colorTask = Tasks::Launch("ColorModule", [this]()
                                          { ColorModule.Apply(m_Pool); });
            if (SizeModule.Enabled)
                sizeTask = Tasks::Launch("SizeModule", [this]()
                                         { SizeModule.Apply(m_Pool); });
            if (RotationModule.Enabled)
                rotationTask = Tasks::Launch("RotModule", [this, scaledDt]()
                                             { RotationModule.Apply(scaledDt, m_Pool); });
        }

        // Velocity chain (must be sequential — all write m_Velocities)
        GravityModule.Apply(scaledDt, m_Pool);
        DragModule.Apply(scaledDt, m_Pool);
        NoiseModule.Apply(scaledDt, m_Time, m_Pool);
        VelocityModule.Apply(scaledDt, m_Pool);

        if (useParallelModules)
        {
            // Wait for independent modules to finish before proceeding
            if (colorTask.IsValid())
                colorTask.Wait();
            if (sizeTask.IsValid())
                sizeTask.Wait();
            if (rotationTask.IsValid())
                rotationTask.Wait();
        }
        else
        {
            // Single-threaded fallback for small particle counts
            RotationModule.Apply(scaledDt, m_Pool);
            ColorModule.Apply(m_Pool);
            SizeModule.Apply(m_Pool);
        }

        // 3. Apply collision, force-field, trail and sub-emitter modules
        for (const auto& forceField : ForceFields)
        {
            forceField.Apply(scaledDt, m_Pool);
        }

        const ParticleSwapObserver trailObserver{ &m_TrailData, [](void* context, u32 a, u32 b)
                                                  { static_cast<ParticleTrailData*>(context)->SwapParticles(a, b); } };

        // Collision: use raycasts if Jolt scene available and mode is SceneRaycast
        m_CollisionEvents.Reset();
        if (CollisionModule.Enabled)
        {
            auto* eventsPtr = SubEmitterModule.Enabled ? &m_CollisionEvents : nullptr;
            if (CollisionModule.Mode == CollisionMode::SceneRaycast && m_JoltScene)
            {
                CollisionModule.ApplyWithRaycasts(scaledDt, m_Pool, m_JoltScene, eventsPtr, trailObserver);
            }
            else
            {
                CollisionModule.Apply(scaledDt, m_Pool, eventsPtr, trailObserver);
            }

            // Fire OnCollision sub-emitter triggers
            if (SubEmitterModule.Enabled && !m_CollisionEvents.IsEmpty())
            {
                for (const auto& entry : SubEmitterModule.Entries)
                {
                    if (entry.Trigger == SubEmitterEvent::OnCollision)
                    {
                        for (const auto& event : m_CollisionEvents)
                        {
                            SubEmitterTriggerInfo trigger;
                            trigger.Position = event.Position;
                            trigger.Velocity = entry.InheritVelocity ? event.Velocity * entry.InheritVelocityScale : glm::vec3(0.0f);
                            trigger.Event = SubEmitterEvent::OnCollision;
                            trigger.ChildSystemIndex = entry.ChildSystemIndex;
                            trigger.EmitCount = entry.EmitCount;
                            m_PendingTriggers.Add(trigger);
                        }
                    }
                }
            }
        }

        // 4. Integrate positions
        //    Snapshot previous positions first so renderers can emit accurate
        //    per-particle motion vectors (scene FB RT3) for TAA reprojection.
        //    Newly-emitted particles already have m_PrevPositions seeded to
        //    their spawn position in ParticleEmitter, so their first rendered
        //    frame shows zero per-particle motion.
        u32 count = m_Pool.GetAliveCount();
        for (u32 i = 0; i < count; ++i)
        {
            m_Pool.m_PrevPositions[i] = m_Pool.m_Positions[i];
            m_Pool.m_Positions[i] += m_Pool.m_Velocities[i] * scaledDt;
        }

        // 5. Record trail points after position integration
        if (TrailModule.Enabled)
        {
            count = m_Pool.GetAliveCount();
            for (u32 i = 0; i < count; ++i)
            {
                m_TrailData.RecordPoint(i, m_Pool.m_Positions[i], m_Pool.m_Sizes[i], m_Pool.m_Colors[i], TrailModule.MinVertexDistance);
            }
            m_TrailData.AgePoints(scaledDt, TrailModule.TrailLifetime);
        }

        // 6. Collect death triggers before killing expired particles
        if (SubEmitterModule.Enabled)
        {
            count = m_Pool.GetAliveCount();
            for (u32 i = 0; i < count; ++i)
            {
                if (m_Pool.m_Lifetimes[i] - scaledDt <= 0.0f)
                {
                    for (const auto& entry : SubEmitterModule.Entries)
                    {
                        if (entry.Trigger == SubEmitterEvent::OnDeath)
                        {
                            SubEmitterTriggerInfo trigger;
                            trigger.Position = m_Pool.m_Positions[i];
                            trigger.Velocity = entry.InheritVelocity ? m_Pool.m_Velocities[i] * entry.InheritVelocityScale : glm::vec3(0.0f);
                            trigger.Event = SubEmitterEvent::OnDeath;
                            trigger.ChildSystemIndex = entry.ChildSystemIndex;
                            trigger.EmitCount = entry.EmitCount;
                            m_PendingTriggers.Add(trigger);
                        }
                    }
                }
            }
        }

        // Kill expired particles while keeping trail data in sync.
        m_Pool.UpdateLifetimes(scaledDt, trailObserver);

        // 7. Spawn particles from sub-emitter triggers
        ProcessSubEmitterTriggers();
    }

    void ParticleSystem::ProcessSubEmitterTriggers()
    {
        OLO_PROFILE_FUNCTION();

        if (!SubEmitterModule.Enabled || m_PendingTriggers.IsEmpty())
        {
            return;
        }

        // Triggers with ChildSystemIndex >= 0 are handled by Scene (emitted into child systems).
        // A trigger with ChildSystemIndex == -1 emits into this system's own pool. That is the
        // default of every SubEmitterEntry and the only form content can author today (nothing
        // populates ParticleSystemComponent::ChildSystems), so it is not a legacy path.
        auto& rng = m_Random;

        for (const auto& trigger : m_PendingTriggers)
        {
            // Skip triggers destined for child systems — Scene will process them
            if (trigger.ChildSystemIndex >= 0)
            {
                continue;
            }

            u32 firstSlot = m_Pool.GetAliveCount();
            u32 emitted = m_Pool.Emit(trigger.EmitCount);

            for (u32 i = 0; i < emitted; ++i)
            {
                u32 idx = firstSlot + i;
                m_Pool.m_Positions[idx] = trigger.Position;
                m_Pool.m_PrevPositions[idx] = trigger.Position;

                // Random direction + inherited velocity
                glm::vec3 randomVec(
                    rng.GetFloat32InRange(-1.0f, 1.0f),
                    rng.GetFloat32InRange(-1.0f, 1.0f),
                    rng.GetFloat32InRange(-1.0f, 1.0f));
                f32 randomLen = glm::length(randomVec);
                glm::vec3 dir = (randomLen > 0.0001f) ? randomVec / randomLen : glm::vec3(0.0f, 1.0f, 0.0f);
                f32 speed = Emitter.InitialSpeed + rng.GetFloat32InRange(-Emitter.SpeedVariance, Emitter.SpeedVariance);
                glm::vec3 velocity = dir * std::max(speed, 0.0f) + trigger.Velocity;
                m_Pool.m_Velocities[idx] = velocity;
                m_Pool.m_InitialVelocities[idx] = velocity;

                m_Pool.m_Colors[idx] = Emitter.InitialColor;
                m_Pool.m_InitialColors[idx] = Emitter.InitialColor;

                f32 size = Emitter.InitialSize + rng.GetFloat32InRange(-Emitter.SizeVariance, Emitter.SizeVariance);
                m_Pool.m_Sizes[idx] = size;
                m_Pool.m_InitialSizes[idx] = size;
                m_Pool.m_PrevSizes[idx] = size;
                m_Pool.m_Rotations[idx] = Emitter.InitialRotation + rng.GetFloat32InRange(-Emitter.RotationVariance, Emitter.RotationVariance);
                m_Pool.m_PrevRotations[idx] = m_Pool.m_Rotations[idx];

                f32 lifetime = rng.GetFloat32InRange(Emitter.LifetimeMin, Emitter.LifetimeMax);
                m_Pool.m_Lifetimes[idx] = lifetime;
                m_Pool.m_MaxLifetimes[idx] = lifetime;

                if (TrailModule.Enabled)
                {
                    m_TrailData.ClearTrail(idx);
                }
            }
        }
    }

    void ParticleSystem::SortByDepth(const glm::vec3& cameraPosition)
    {
        OLO_PROFILE_FUNCTION();

        u32 count = m_Pool.GetAliveCount();
        if (m_SortedIndices.Num() != count)
        {
            m_SortedIndices.SetNum(count, EAllowShrinking::No);
            std::iota(m_SortedIndices.begin(), m_SortedIndices.end(), 0u);
        }

        // Precompute squared distances to avoid recomputing in inner loop
        m_SortDistances.SetNum(count, EAllowShrinking::No);
        for (u32 i = 0; i < count; ++i)
        {
            glm::vec3 diff = m_Pool.m_Positions[i] - cameraPosition;
            m_SortDistances[i] = glm::dot(diff, diff);
        }

        // Insertion sort: O(n) for nearly-sorted data (particles move little between frames)
        for (u32 i = 1; i < count; ++i)
        {
            u32 key = m_SortedIndices[i];
            f32 keyDist = m_SortDistances[key];
            u32 j = i;
            while (j > 0 && m_SortDistances[m_SortedIndices[j - 1]] < keyDist) // Back-to-front
            {
                m_SortedIndices[j] = m_SortedIndices[j - 1];
                --j;
            }
            m_SortedIndices[j] = key;
        }
    }

    void ParticleSystem::UpdateGPU(f32 scaledDt, const glm::vec3& emitterPosition, const glm::quat& emitterRotation, const glm::vec3& emitterMirror,
                                   bool emissionAllowed)
    {
        OLO_PROFILE_FUNCTION();

        // Lazy-initialize GPU system
        if (!m_GPUSystem)
        {
            m_GPUSystem.Reset(new GPUParticleSystem(m_Pool.GetMaxParticles()));
        }

        // Use a temporary CPU pool to emit particles through the existing emitter
        // We reuse the main pool but snapshot the alive count to detect new particles.
        // Skip emission when the system has stopped playing — the GPU pipeline
        // still simulates/compacts alive particles below so the pool drains.
        glm::vec3 emitPos = (SimulationSpace == ParticleSpace::Local) ? glm::vec3(0.0f) : emitterPosition;
        u32 prevAlive = m_Pool.GetAliveCount();
        if (emissionAllowed)
        {
            Emitter.Update(scaledDt, m_Pool, emitPos, m_LODSpawnRateMultiplier, emitterRotation, emitterMirror, m_Random);
        }
        u32 newAlive = m_Pool.GetAliveCount();

        // Convert newly emitted CPU particles to GPU format and upload
        u32 newCount = newAlive - prevAlive;
        m_LastGpuEmitRequest = newCount; // #1171 diagnostics
        if (newCount > 0)
        {
            std::vector<GPUParticle> gpuParticles(newCount);
            for (u32 i = 0; i < newCount; ++i)
            {
                u32 idx = prevAlive + i;
                auto& gp = gpuParticles[i];
                gp.PositionLifetime = glm::vec4(m_Pool.m_Positions[idx], m_Pool.m_Lifetimes[idx]);
                gp.VelocityMaxLifetime = glm::vec4(m_Pool.m_Velocities[idx], m_Pool.m_MaxLifetimes[idx]);
                gp.Color = m_Pool.m_Colors[idx];
                gp.InitialColor = m_Pool.m_InitialColors[idx];
                gp.InitialVelocitySize = glm::vec4(m_Pool.m_InitialVelocities[idx], m_Pool.m_Sizes[idx]);
                gp.Misc = glm::vec4(m_Pool.m_InitialSizes[idx], m_Pool.m_Rotations[idx], 1.0f, 0.0f);
            }
            m_GPUSystem->EmitParticles(gpuParticles);

            // Clear CPU pool — GPU owns all alive particles; the CPU pool is only
            // used as a staging area for the emitter each frame.
            m_Pool.Resize(m_Pool.GetMaxParticles());
        }

        // Fill simulation params from current module settings
        GPUSimParams params;
        params.DeltaTime = scaledDt;
        params.Gravity = GravityModule.Gravity;
        params.DragCoefficient = DragModule.DragCoefficient;
        params.MaxParticles = m_GPUSystem->GetMaxParticles();
        params.EnableGravity = GravityModule.Enabled ? 1 : 0;
        params.EnableDrag = DragModule.Enabled ? 1 : 0;

        // Wind field influence
        params.EnableWind = (WindInfluence > 0.001f) ? 1 : 0;
        params.WindInfluence = WindInfluence;

        // Per-particle noise turbulence
        params.EnableNoise = (GPUNoiseStrength > 0.001f) ? 1 : 0;
        params.NoiseStrength = GPUNoiseStrength;
        params.NoiseFrequency = GPUNoiseFrequency;

        // Ground collision
        params.EnableGroundCollision = GPUGroundCollision ? 1 : 0;
        params.GroundY = GPUGroundY;
        params.CollisionBounce = GPUCollisionBounce;
        params.CollisionFriction = GPUCollisionFriction;

        // Dispatch GPU pipeline: simulate → compact → build indirect draw
        m_GPUSystem->Simulate(params);
        m_GPUSystem->Compact();
        m_GPUSystem->PrepareIndirectDraw();
    }

    void ParticleSystem::Reset()
    {
        OLO_PROFILE_FUNCTION();

        // Diagnostics are state too: a stale emit request read after a reset
        // says the emitter asked for particles it never asked for (#1171).
        m_LastGpuEmitRequest = 0;
        m_Time = 0.0f;
        m_HasWarmedUp = false;
        m_Pool.Resize(m_Pool.GetMaxParticles());
        m_TrailData.Resize(m_Pool.GetMaxParticles(), TrailModule.MaxTrailPoints);
        m_PendingTriggers.Reset();
        Emitter.Reset();
        Playing = true;

        // Re-initialize GPU system if in GPU mode
        if (m_GPUSystem)
        {
            m_GPUSystem->Init(m_Pool.GetMaxParticles());
        }
    }
} // namespace OloEngine
