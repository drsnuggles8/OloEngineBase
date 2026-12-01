#include "OloEnginePCH.h"
#include "ParticleEmitter.h"

#include "OloEngine/Algo/Sort.h"

namespace OloEngine
{
    u32 ParticleEmitter::Update(f32 dt, ParticlePool& pool, const glm::vec3& emitterPosition, f32 rateMultiplier, const glm::quat& emitterRotation,
                                const glm::vec3& emitterMirror, FastRandomPCG& rng)
    {
        OLO_PROFILE_FUNCTION();

        u32 totalEmitted = 0;
        f32 prevLoopTime = m_LoopTime;
        m_LoopTime += dt;

        // Rate-based emission (apply LOD multiplier without mutating public RateOverTime)
        m_EmitAccumulator += RateOverTime * rateMultiplier * dt;
        u32 rateCount = static_cast<u32>(m_EmitAccumulator);
        m_EmitAccumulator -= static_cast<f32>(rateCount);

        if (rateCount > 0)
        {
            u32 firstSlot = pool.GetAliveCount();
            u32 emitted = pool.Emit(rateCount);
            for (u32 i = 0; i < emitted; ++i)
            {
                InitializeParticle(firstSlot + i, pool, emitterPosition, emitterRotation, emitterMirror, rng);
            }
            totalEmitted += emitted;
        }

        // Burst emission
        for (u32 b = m_NextBurstIndex; b < static_cast<u32>(Bursts.Num()); ++b)
        {
            const auto& burst = Bursts[b];
            if (burst.Time >= prevLoopTime && burst.Time < m_LoopTime)
            {
                if (rng.GetFloat32InRange(0.0f, 1.0f) <= burst.Probability)
                {
                    u32 firstSlot = pool.GetAliveCount();
                    u32 emitted = pool.Emit(burst.Count);
                    for (u32 i = 0; i < emitted; ++i)
                    {
                        InitializeParticle(firstSlot + i, pool, emitterPosition, emitterRotation, emitterMirror, rng);
                    }
                    totalEmitted += emitted;
                }
                m_NextBurstIndex = b + 1;
            }
        }

        return totalEmitted;
    }

    void ParticleEmitter::Reset()
    {
        OLO_PROFILE_FUNCTION();

        m_EmitAccumulator = 0.0f;
        m_LoopTime = 0.0f;
        m_NextBurstIndex = 0;
        // Sort bursts by time so the forward-iteration in Update() works correctly
        Algo::Sort(Bursts,
                   [](const BurstEntry& a, const BurstEntry& b)
                   { return a.Time < b.Time; });
    }

    void ParticleEmitter::InitializeParticle(u32 index, ParticlePool& pool, const glm::vec3& emitterPosition, const glm::quat& emitterRotation,
                                             const glm::vec3& emitterMirror, FastRandomPCG& rng) const
    {
        // Use combined sampler to ensure mesh shapes pick position+direction from the same triangle
        auto emission = SampleEmissionCombined(Shape, rng);
        pool.m_Positions[index] = emitterPosition + emitterRotation * (emitterMirror * emission.Position);
        // Seed prev position to spawn position so the first rendered frame
        // emits zero per-particle motion vector (avoids popping into view
        // with stale motion data left over from whichever particle
        // previously occupied this slot).
        pool.m_PrevPositions[index] = pool.m_Positions[index];

        // Apply the entity's rotation, and its mirror, so emission shapes
        // orient with the entity as it is drawn.
        glm::vec3 dir = emitterRotation * (emitterMirror * emission.Direction);
        f32 speed = InitialSpeed + rng.GetFloat32InRange(-SpeedVariance, SpeedVariance);
        glm::vec3 velocity = dir * std::max(speed, 0.0f);
        pool.m_Velocities[index] = velocity;
        pool.m_InitialVelocities[index] = velocity;

        pool.m_Colors[index] = InitialColor;
        pool.m_InitialColors[index] = InitialColor;

        f32 size = std::max(InitialSize + rng.GetFloat32InRange(-SizeVariance, SizeVariance), 0.0f);
        pool.m_Sizes[index] = size;
        pool.m_InitialSizes[index] = size;
        pool.m_PrevSizes[index] = size;

        pool.m_Rotations[index] = InitialRotation + rng.GetFloat32InRange(-RotationVariance, RotationVariance);
        pool.m_PrevRotations[index] = pool.m_Rotations[index];

        f32 lifetime = rng.GetFloat32InRange(std::min(LifetimeMin, LifetimeMax), std::max(LifetimeMin, LifetimeMax));
        pool.m_Lifetimes[index] = lifetime;
        pool.m_MaxLifetimes[index] = lifetime;
    }
} // namespace OloEngine
