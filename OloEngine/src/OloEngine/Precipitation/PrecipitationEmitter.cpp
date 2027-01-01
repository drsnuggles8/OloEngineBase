#include "OloEnginePCH.h"
#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Precipitation/PrecipitationVeil.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace OloEngine
{
    namespace
    {
        // A particle lives up to this many times its layer's lifetime.
        constexpr f32 kLongestLife = 1.2f;

        bool HasOwnFallSpeed(const PrecipitationSettings& settings)
        {
            return (settings.Type == PrecipitationType::Snow || settings.Type == PrecipitationType::Sleet) &&
                   std::isfinite(settings.SnowFallSpeed) && settings.SnowFallSpeed > 0.0f;
        }

        // How many times larger than authored the flakes of a snowfall of this strength are.
        f32 FlakeGrowth(const PrecipitationSettings& settings, f32 intensity)
        {
            const bool flakes = settings.Type == PrecipitationType::Snow || settings.Type == PrecipitationType::Sleet;
            if (!flakes || !std::isfinite(settings.StormFlakeSize))
                return 1.0f;
            return glm::mix(1.0f, std::max(settings.StormFlakeSize, 0.1f), PrecipitationVeil::StormShare(intensity));
        }

        // Particles a second for one layer.
        f32 LayerRate(const PrecipitationSettings& settings, f32 intensity, PrecipitationLayer layer)
        {
            const bool nearField = layer == PrecipitationLayer::NearField;
            const f32 rate = PrecipitationEmitter::CalculateEmissionRate(settings.BaseEmissionRate, intensity) * (nearField ? 0.4f : 0.6f);
            if (!HasOwnFallSpeed(settings))
                return rate;
            // As dense as without it: a layer is as high as its spawn volume and the way its particles fall.
            auto free = settings;
            free.SnowFallSpeed = 0.0f;
            const f32 spawned = 2.0f * (nearField ? settings.NearFieldExtent.y : settings.FarFieldExtent.y);
            const f32 life = nearField ? settings.NearFieldLifetime : settings.FarFieldLifetime;
            const auto height = [&](const PrecipitationSettings& with)
            { return std::max(spawned - PrecipitationEmitter::SteadyVelocity(with, glm::vec3(0.0f), 0.0f).y * life, 1.0f); };
            return rate * std::min(height(settings) / height(free), 1.0f);
        }
    } // namespace

    FastRandom<PCG32Algorithm> PrecipitationEmitter::s_Rng;

    void PrecipitationEmitter::Seed(u32 seed)
    {
        OLO_PROFILE_FUNCTION();

        s_Rng = FastRandom<PCG32Algorithm>(seed);
    }

    f32 PrecipitationEmitter::CalculateEmissionRate(u32 baseRate, f32 intensity)
    {
        OLO_PROFILE_FUNCTION();

        // Quadratic scaling for perceptual linearity
        f32 clampedIntensity = std::clamp(intensity, 0.0f, 1.0f);
        return static_cast<f32>(baseRate) * clampedIntensity * clampedIntensity;
    }

    std::pair<glm::vec3, glm::vec3> PrecipitationEmitter::ComputeSpawnVolume(
        const glm::vec3& cameraPos,
        const glm::vec3& extent,
        const glm::vec3& windDir,
        f32 windSpeed)
    {
        OLO_PROFILE_FUNCTION();

        // Shift spawn volume upwind so particles drift into view
        // Bias magnitude scales with wind speed (capped to half-extent)
        f32 biasMagnitude = std::min(windSpeed * 0.5f, extent.x * 0.5f);
        glm::vec3 windBias = -windDir * biasMagnitude;

        // Center the volume around camera with upwind offset
        // Offset Y upward so snow falls from above
        glm::vec3 center = cameraPos + windBias;
        center.y += extent.y * 0.5f; // Top of volume above camera

        glm::vec3 aabbMin = center - extent;
        glm::vec3 aabbMax = center + extent;

        return { aabbMin, aabbMax };
    }

    std::vector<GPUParticle> PrecipitationEmitter::GenerateParticles(
        const glm::vec3& cameraPos,
        const glm::vec3& lastCameraPos,
        const PrecipitationSettings& settings,
        f32 intensity,
        PrecipitationLayer layer,
        const glm::vec3& windDir,
        f32 windSpeed,
        f32 dt)
    {
        OLO_PROFILE_FUNCTION();

        if (intensity <= 0.001f || dt <= 0.0f)
        {
            return {};
        }

        // Calculate emission count for this frame
        f32 effectiveRate = LayerRate(settings, intensity, layer);
        f32 particlesToEmitF = effectiveRate * dt;

        // Fractional accumulation: use probabilistic rounding
        u32 particlesToEmit = static_cast<u32>(particlesToEmitF);
        if (f32 fractional = particlesToEmitF - static_cast<f32>(particlesToEmit); s_Rng.GetFloat32() < fractional)
        {
            ++particlesToEmit;
        }

        if (particlesToEmit == 0)
        {
            return {};
        }

        // Cap per-frame emission to avoid overflow
        particlesToEmit = std::min(particlesToEmit, 4096u);

        // Velocity-compensated spawning: offset to counteract camera motion
        return Spawn(particlesToEmit, cameraPos, cameraPos - lastCameraPos, settings, layer, windDir, windSpeed, FlakeGrowth(settings, intensity));
    }

    f32 PrecipitationEmitter::Pull(const PrecipitationSettings& settings)
    {
        return HasOwnFallSpeed(settings) ? settings.SnowFallSpeed * (settings.DragCoefficient + settings.WindInfluence) : 9.81f * settings.GravityScale;
    }

    glm::vec3 PrecipitationEmitter::SteadyVelocity(const PrecipitationSettings& settings, const glm::vec3& windDir, f32 windSpeed)
    {
        const f32 resistance = settings.DragCoefficient + settings.WindInfluence;
        const f32 limit = std::isfinite(settings.WindDriftLimit) ? std::max(settings.WindDriftLimit, 0.0f) : 0.0f;
        const f32 carried = limit > 0.0f ? windSpeed * limit / (limit + std::abs(windSpeed)) : windSpeed;
        const glm::vec3 push = settings.WindInfluence * carried * windDir - glm::vec3(0.0f, Pull(settings), 0.0f);
        // Without anything to slow it, it goes on as it was let go.
        return resistance > 1e-3f ? push / resistance : glm::vec3(0.0f, -settings.NearFieldSpeedMax * settings.GravityScale, 0.0f);
    }

    std::pair<glm::vec3, glm::vec3> PrecipitationEmitter::ComputeOccupiedVolume(const glm::vec3& cameraPos, const PrecipitationSettings& settings,
                                                                                PrecipitationLayer layer, const glm::vec3& windDir, f32 windSpeed)
    {
        const bool nearField = layer == PrecipitationLayer::NearField;
        auto [boxMin, boxMax] = ComputeSpawnVolume(cameraPos, nearField ? settings.NearFieldExtent : settings.FarFieldExtent, windDir, windSpeed);
        const glm::vec3 way = SteadyVelocity(settings, windDir, windSpeed) * (nearField ? settings.NearFieldLifetime : settings.FarFieldLifetime) * kLongestLife;
        // Gusts and turbulence carry some of them further.
        const glm::vec3 stray = 0.25f * glm::abs(way) + 5.0f;
        return { boxMin + glm::min(way, 0.0f) - stray, boxMax + glm::max(way, 0.0f) + stray };
    }

    std::vector<GPUParticle> PrecipitationEmitter::GenerateStanding(const glm::vec3& cameraPos, const PrecipitationSettings& settings, f32 intensity,
                                                                    PrecipitationLayer layer, const glm::vec3& windDir, f32 windSpeed)
    {
        const bool nearField = layer == PrecipitationLayer::NearField;
        const f32 lifetime = nearField ? settings.NearFieldLifetime : settings.FarFieldLifetime;
        const u32 most = nearField ? settings.MaxParticlesNearField : settings.MaxParticlesFarField;
        const f32 falling = intensity > 0.001f ? LayerRate(settings, intensity, layer) * std::max(lifetime, 0.0f) : 0.0f;
        auto particles = Spawn(static_cast<u32>(std::min(falling, static_cast<f32>(most))), cameraPos, glm::vec3(0.0f), settings, layer, windDir, windSpeed, FlakeGrowth(settings, intensity));
        const glm::vec3 velocity = SteadyVelocity(settings, windDir, windSpeed);
        for (auto& particle : particles)
        {
            const f32 age = particle.PositionLifetime.w * s_Rng.GetFloat32InRange(0.0f, 0.99f);
            particle.PositionLifetime += glm::vec4(velocity * age, -age);
            particle.VelocityMaxLifetime = glm::vec4(velocity, particle.VelocityMaxLifetime.w);
        }
        return particles;
    }

    std::vector<GPUParticle> PrecipitationEmitter::Spawn(u32 count, const glm::vec3& cameraPos, const glm::vec3& cameraDelta,
                                                         const PrecipitationSettings& settings, PrecipitationLayer layer,
                                                         const glm::vec3& windDir, f32 windSpeed, f32 growth)
    {
        // Select layer-specific parameters
        const glm::vec3& extent = (layer == PrecipitationLayer::NearField)
                                      ? settings.NearFieldExtent
                                      : settings.FarFieldExtent;
        f32 particleSize = (layer == PrecipitationLayer::NearField)
                               ? settings.NearFieldParticleSize
                               : settings.FarFieldParticleSize;
        f32 sizeVariance = (layer == PrecipitationLayer::NearField)
                               ? settings.NearFieldSizeVariance
                               : 0.01f; // Far-field: less variance
        f32 speedMin = (layer == PrecipitationLayer::NearField)
                           ? settings.NearFieldSpeedMin
                           : settings.FarFieldSpeedMin;
        f32 speedMax = (layer == PrecipitationLayer::NearField)
                           ? settings.NearFieldSpeedMax
                           : settings.FarFieldSpeedMax;
        f32 lifetime = (layer == PrecipitationLayer::NearField)
                           ? settings.NearFieldLifetime
                           : settings.FarFieldLifetime;
        f32 alphaMultiplier = (layer == PrecipitationLayer::NearField)
                                  ? 1.0f
                                  : settings.FarFieldAlphaMultiplier;

        // Compute spawn volume
        auto [aabbMin, aabbMax] = ComputeSpawnVolume(cameraPos, extent, windDir, windSpeed);

        // Type-dependent velocity jitter parameters
        f32 horizontalJitter = 0.2f;
        f32 rotationRange = 2.0f * std::numbers::pi_v<f32>;

        switch (settings.Type)
        {
            case PrecipitationType::Snow:
                horizontalJitter = 0.2f;                        // Snow drifts
                rotationRange = 2.0f * std::numbers::pi_v<f32>; // Full spin
                break;
            case PrecipitationType::Rain:
                horizontalJitter = 0.05f; // Rain falls mostly straight
                rotationRange = 0.0f;     // Raindrops don't spin
                break;
            case PrecipitationType::Hail:
                horizontalJitter = 0.03f; // Hail falls very straight
                rotationRange = 1.0f;     // Slight tumble
                break;
            case PrecipitationType::Sleet:
                horizontalJitter = 0.12f;                // In between
                rotationRange = std::numbers::pi_v<f32>; // Some rotation
                break;
        }

        std::vector<GPUParticle> particles(count);

        for (u32 i = 0; i < count; ++i)
        {
            // Random position within AABB
            f32 px = s_Rng.GetFloat32InRange(aabbMin.x, aabbMax.x);
            f32 py = s_Rng.GetFloat32InRange(aabbMin.y, aabbMax.y);
            f32 pz = s_Rng.GetFloat32InRange(aabbMin.z, aabbMax.z);

            // Height-stratified density: bias toward mid-height using triangle distribution
            // For snow/sleet: more at 40-60% height; for rain/hail: more uniform (top-biased)
            f32 heightRange = aabbMax.y - aabbMin.y;
            f32 heightT = (heightRange > 1e-6f) ? (py - aabbMin.y) / heightRange : 0.5f;
            if (settings.Type == PrecipitationType::Snow || settings.Type == PrecipitationType::Sleet)
            {
                f32 stratified = 1.0f - std::abs(heightT * 2.0f - 1.0f);
                stratified = stratified * stratified;
                if (s_Rng.GetFloat32() > (0.3f + 0.7f * stratified))
                {
                    py = s_Rng.GetFloat32InRange(
                        aabbMin.y + (aabbMax.y - aabbMin.y) * 0.3f,
                        aabbMin.y + (aabbMax.y - aabbMin.y) * 0.7f);
                }
            }
            else
            {
                // Rain/hail: bias toward top of volume (spawn high, fall fast)
                if (s_Rng.GetFloat32() > 0.4f)
                {
                    py = s_Rng.GetFloat32InRange(
                        aabbMin.y + (aabbMax.y - aabbMin.y) * 0.6f,
                        aabbMax.y);
                }
            }

            // Compensate for camera motion — spread particles along motion vector
            f32 motionT = s_Rng.GetFloat32();
            glm::vec3 pos = glm::vec3(px, py, pz) - cameraDelta * motionT;

            // Downward velocity with type-dependent jitter
            f32 fallSpeed = s_Rng.GetFloat32InRange(speedMin, speedMax) * settings.GravityScale;
            glm::vec3 vel(
                s_Rng.GetFloat32InRange(-horizontalJitter, horizontalJitter),
                -fallSpeed,
                s_Rng.GetFloat32InRange(-horizontalJitter, horizontalJitter));

            // Lifetime with slight variance
            f32 lt = lifetime * s_Rng.GetFloat32InRange(0.8f, kLongestLife);

            // Size with variance
            f32 size = particleSize + s_Rng.GetFloat32InRange(-sizeVariance, sizeVariance);
            size = std::max(size * growth, 0.005f);

            // Color with alpha variance
            glm::vec4 color = settings.ParticleColor;
            color.a *= alphaMultiplier;
            color.a *= s_Rng.GetFloat32InRange(1.0f - settings.ColorVariance, 1.0f);

            // Rotation (type-dependent range)
            f32 rotation = (rotationRange > 0.001f)
                               ? s_Rng.GetFloat32InRange(0.0f, rotationRange)
                               : 0.0f;

            auto& p = particles[i];
            p.PositionLifetime = glm::vec4(pos, lt);
            p.VelocityMaxLifetime = glm::vec4(vel, lt);
            p.Color = color;
            p.InitialColor = color;
            p.InitialVelocitySize = glm::vec4(vel, size);
            p.Misc = glm::vec4(size, rotation, 1.0f, -1.0f); // alive=1, entityID=-1 (world particle)
        }

        return particles;
    }
} // namespace OloEngine
