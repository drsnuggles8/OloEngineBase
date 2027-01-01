#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "OloEngine/Precipitation/PrecipitationEmitter.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Particle/GPUParticleData.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace OloEngine; // NOLINT(google-build-using-namespace)

// =============================================================================
// Emission Rate Calculation
// =============================================================================

TEST(PrecipitationEmitter, EmissionRateAtZeroIntensityIsZero)
{
    f32 rate = PrecipitationEmitter::CalculateEmissionRate(4000, 0.0f);
    EXPECT_FLOAT_EQ(rate, 0.0f);
}

TEST(PrecipitationEmitter, EmissionRateAtFullIntensityEqualsBaseRate)
{
    f32 rate = PrecipitationEmitter::CalculateEmissionRate(4000, 1.0f);
    EXPECT_FLOAT_EQ(rate, 4000.0f);
}

TEST(PrecipitationEmitter, EmissionRateQuadraticAtHalf)
{
    f32 rate = PrecipitationEmitter::CalculateEmissionRate(4000, 0.5f);
    EXPECT_FLOAT_EQ(rate, 1000.0f); // 4000 * 0.25
}

TEST(PrecipitationEmitter, EmissionRateNeverNegative)
{
    for (f32 i = -0.5f; i <= 1.5f; i += 0.1f)
    {
        f32 rate = PrecipitationEmitter::CalculateEmissionRate(4000, i);
        EXPECT_GE(rate, 0.0f);
    }
}

// =============================================================================
// Spawn Volume Computation
// =============================================================================

TEST(PrecipitationEmitter, SpawnVolumeContainsCamera)
{
    glm::vec3 cameraPos(10.0f, 20.0f, 30.0f);
    PrecipitationSettings settings;
    glm::vec3 windDir(1.0f, 0.0f, 0.0f);
    f32 windSpeed = 5.0f;

    auto [aabbMin, aabbMax] = PrecipitationEmitter::ComputeSpawnVolume(
        cameraPos, settings.NearFieldExtent, windDir, windSpeed);

    // Camera should be within the spawn volume (approximately)
    EXPECT_GE(cameraPos.x, aabbMin.x - 5.0f); // some margin for wind bias
    EXPECT_LE(cameraPos.x, aabbMax.x + 5.0f);
    EXPECT_GE(cameraPos.z, aabbMin.z - 5.0f);
    EXPECT_LE(cameraPos.z, aabbMax.z + 5.0f);
}

TEST(PrecipitationEmitter, FarFieldVolumeIsLargerThanNearField)
{
    glm::vec3 cameraPos(0.0f);
    PrecipitationSettings settings;
    glm::vec3 windDir(0.0f, 0.0f, 1.0f);

    auto [nearMin, nearMax] = PrecipitationEmitter::ComputeSpawnVolume(
        cameraPos, settings.NearFieldExtent, windDir, 0.0f);

    auto [farMin, farMax] = PrecipitationEmitter::ComputeSpawnVolume(
        cameraPos, settings.FarFieldExtent, windDir, 0.0f);

    glm::vec3 nearSize = nearMax - nearMin;
    glm::vec3 farSize = farMax - farMin;
    EXPECT_GT(farSize.x, nearSize.x);
    EXPECT_GT(farSize.z, nearSize.z);
}

TEST(PrecipitationEmitter, WindBiasShiftsVolumeUpwind)
{
    glm::vec3 cameraPos(0.0f);
    PrecipitationSettings settings;

    // Wind blowing in +X direction
    glm::vec3 windDir(1.0f, 0.0f, 0.0f);
    f32 windSpeed = 15.0f;

    auto [aabbMin, aabbMax] = PrecipitationEmitter::ComputeSpawnVolume(
        cameraPos, settings.NearFieldExtent, windDir, windSpeed);

    // Volume center should be shifted in -X (upwind) relative to camera
    glm::vec3 center = (aabbMin + aabbMax) * 0.5f;
    EXPECT_LT(center.x, cameraPos.x);
}

// =============================================================================
// Particle Generation Tests
// =============================================================================

TEST(PrecipitationEmitter, GeneratesZeroParticlesAtZeroIntensity)
{
    glm::vec3 cameraPos(0.0f);
    PrecipitationSettings settings;
    settings.Enabled = true;

    auto particles = PrecipitationEmitter::GenerateParticles(
        cameraPos, cameraPos, settings, 0.0f,
        PrecipitationLayer::NearField, glm::vec3(0.0f, 0.0f, 1.0f), 0.0f, 0.016f);

    EXPECT_TRUE(particles.empty());
}

TEST(PrecipitationEmitter, GeneratesParticlesAtFullIntensity)
{
    glm::vec3 cameraPos(0.0f);
    PrecipitationSettings settings;
    settings.Enabled = true;
    settings.BaseEmissionRate = 4000;

    auto particles = PrecipitationEmitter::GenerateParticles(
        cameraPos, cameraPos, settings, 1.0f,
        PrecipitationLayer::NearField, glm::vec3(0.0f, 0.0f, 1.0f), 5.0f, 0.016f);

    // At 4000/s * 40% near-field * 0.016s ~= 25.6 particles, at least a few
    EXPECT_GT(particles.size(), 0u);
}

TEST(PrecipitationEmitter, ParticlesHaveFiniteValues)
{
    glm::vec3 cameraPos(100.0f, 50.0f, 200.0f);
    PrecipitationSettings settings;
    settings.Enabled = true;

    auto particles = PrecipitationEmitter::GenerateParticles(
        cameraPos, cameraPos, settings, 0.8f,
        PrecipitationLayer::NearField, glm::vec3(1.0f, 0.0f, 0.0f), 10.0f, 0.016f);

    ASSERT_FALSE(particles.empty());
    for (const auto& p : particles)
    {
        EXPECT_TRUE(std::isfinite(p.PositionLifetime.x));
        EXPECT_TRUE(std::isfinite(p.PositionLifetime.y));
        EXPECT_TRUE(std::isfinite(p.PositionLifetime.z));
        EXPECT_TRUE(std::isfinite(p.InitialVelocitySize.w)); // size
        EXPECT_GT(p.InitialVelocitySize.w, 0.0f);            // size positive
        EXPECT_TRUE(std::isfinite(p.VelocityMaxLifetime.w)); // max lifetime
        EXPECT_GT(p.VelocityMaxLifetime.w, 0.0f);            // max lifetime positive
    }
}

TEST(PrecipitationEmitter, ParticlesHaveDownwardVelocity)
{
    glm::vec3 cameraPos(0.0f);
    PrecipitationSettings settings;
    settings.Enabled = true;

    auto particles = PrecipitationEmitter::GenerateParticles(
        cameraPos, cameraPos, settings, 0.8f,
        PrecipitationLayer::NearField, glm::vec3(0.0f, 0.0f, 1.0f), 5.0f, 0.016f);

    ASSERT_FALSE(particles.empty());
    for (const auto& p : particles)
    {
        // Snow should fall downward (negative Y velocity)
        EXPECT_LT(p.VelocityMaxLifetime.y, 0.0f);
    }
}

// =============================================================================
// Camera Motion Compensation
// =============================================================================

TEST(PrecipitationEmitter, ParticlesSpawnDespiteCameraMotion)
{
    glm::vec3 prevCameraPos(0.0f, 10.0f, 0.0f);
    glm::vec3 currCameraPos(5.0f, 10.0f, 0.0f); // Moving 5m/frame in X
    PrecipitationSettings settings;
    settings.Enabled = true;
    settings.BaseEmissionRate = 4000;

    auto particles = PrecipitationEmitter::GenerateParticles(
        currCameraPos, prevCameraPos, settings, 1.0f,
        PrecipitationLayer::NearField, glm::vec3(0.0f, 0.0f, 1.0f), 5.0f, 0.016f);

    // Should still generate particles even with camera motion
    EXPECT_GT(particles.size(), 0u);
}

// =============================================================================
// GPUParticle Size
// =============================================================================

TEST(PrecipitationEmitter, GPUParticleSizeIs96Bytes)
{
    // 6 vec4s * 16 bytes = 96 bytes (std430 layout)
    EXPECT_EQ(sizeof(GPUParticle), 96u);
}

// =============================================================================
// Type-Specific Default Settings
// =============================================================================

// PrecipitationDefaults::*DefaultsAreReasonable + RainFallsFasterThanSnow
// retired -- all five pinned specific values returned by GetDefaultsForType
// (e.g. "Snow's GravityScale < 1.5", "Hail's NearFieldSpeedMin > 5"). These
// are design choices in the production code, not invariants -- they fire
// when someone retunes the physics, not when the system breaks. The
// EXPECT_EQ(type, ...) checks were checking that the function returns the
// correct enum branch, which is more contract-like, but those are
// dominated by the AllTypesGenerateValidParticles test further down.
// See docs/testing.md section 4.1.

// =============================================================================
// Type-Specific Particle Generation
// =============================================================================

// RainParticlesFallFasterThanSnow retired -- relative-ordering check
// against design-choice defaults. The emitter math contract is exercised
// by GeneratesParticlesAtFullIntensity + ParticlesHaveDownwardVelocity
// (which IS an invariant: gravity points -Y). See docs/testing.md
// section 4.1.

TEST(PrecipitationEmitter, AllTypesGenerateValidParticles)
{
    glm::vec3 cameraPos(0.0f, 50.0f, 0.0f);
    const PrecipitationType types[] = {
        PrecipitationType::Snow,
        PrecipitationType::Rain,
        PrecipitationType::Hail,
        PrecipitationType::Sleet
    };

    for (auto type : types)
    {
        auto settings = PrecipitationSettings::GetDefaultsForType(type);
        settings.Enabled = true;

        auto particles = PrecipitationEmitter::GenerateParticles(
            cameraPos, cameraPos, settings, 1.0f,
            PrecipitationLayer::NearField, glm::vec3(0.0f, 0.0f, 1.0f), 5.0f, 0.1f);

        EXPECT_GT(particles.size(), 0u) << "Type " << std::to_underlying(type) << " produced no particles";

        for (const auto& p : particles)
        {
            EXPECT_TRUE(std::isfinite(p.PositionLifetime.x)) << "Type " << std::to_underlying(type);
            EXPECT_TRUE(std::isfinite(p.PositionLifetime.y)) << "Type " << std::to_underlying(type);
            EXPECT_TRUE(std::isfinite(p.PositionLifetime.z)) << "Type " << std::to_underlying(type);
            EXPECT_GT(p.InitialVelocitySize.w, 0.0f) << "Type " << std::to_underlying(type);
            EXPECT_LT(p.VelocityMaxLifetime.y, 0.0f) << "Type " << std::to_underlying(type); // Falls down
        }
    }
}

// Weather that is first seen while it stands still (#2281) is all in the air at once: as many
// particles as had long been falling, none past its life, all inside the box they wrap round in.
TEST(PrecipitationEmitter, StandingWeatherFillsTheAirAtEveryAge)
{
    const glm::vec3 camera(100.0f, 900.0f, -40.0f);
    const glm::vec3 wind(0.6f, 0.0f, 0.8f);
    for (const auto type : { PrecipitationType::Snow, PrecipitationType::Rain })
    {
        const auto settings = PrecipitationSettings::GetDefaultsForType(type);
        for (const auto layer : { PrecipitationLayer::NearField, PrecipitationLayer::FarField })
        {
            const bool nearField = layer == PrecipitationLayer::NearField;
            const auto particles = PrecipitationEmitter::GenerateStanding(camera, settings, 1.0f, layer, wind, 6.0f);
            const f32 lifetime = nearField ? settings.NearFieldLifetime : settings.FarFieldLifetime;
            const f32 expected = static_cast<f32>(settings.BaseEmissionRate) * (nearField ? 0.4f : 0.6f) * lifetime;
            EXPECT_NEAR(static_cast<f32>(particles.size()), expected, 1.0f);

            const auto [low, high] = PrecipitationEmitter::ComputeOccupiedVolume(camera, settings, layer, wind, 6.0f);
            u32 young = 0;
            u32 old = 0;
            for (const auto& p : particles)
            {
                const glm::vec3 at(p.PositionLifetime);
                ASSERT_TRUE(glm::all(glm::greaterThanEqual(at, low)) && glm::all(glm::lessThanEqual(at, high)));
                ASSERT_GT(p.PositionLifetime.w, 0.0f);
                ASSERT_LT(p.VelocityMaxLifetime.y, 0.0f) << "it goes on falling when time does";
                const f32 left = p.PositionLifetime.w / p.VelocityMaxLifetime.w;
                young += left > 0.75f ? 1u : 0u;
                old += left < 0.25f ? 1u : 0u;
            }
            EXPECT_GT(young, particles.size() / 5);
            EXPECT_GT(old, particles.size() / 5);
        }
    }
    EXPECT_TRUE(PrecipitationEmitter::GenerateStanding(camera, PrecipitationSettings{}, 0.0f, PrecipitationLayer::NearField, wind, 6.0f).empty());
}

// Snow falls as fast as the scene says, rain as ever, and as many flakes are in each cubic metre.
TEST(PrecipitationEmitter, SnowFallsAsFastAsTheSceneSaysAndNoDenser)
{
    const glm::vec3 wind(1.0f, 0.0f, 0.0f);
    for (const auto type : { PrecipitationType::Snow, PrecipitationType::Sleet, PrecipitationType::Rain })
    {
        auto settings = PrecipitationSettings::GetDefaultsForType(type);
        const f32 before = PrecipitationEmitter::SteadyVelocity(settings, wind, 8.0f).y;
        const auto many = PrecipitationEmitter::GenerateStanding({}, settings, 0.8f, PrecipitationLayer::FarField, wind, 0.0f).size();
        settings.SnowFallSpeed = 1.5f;
        const f32 now = PrecipitationEmitter::SteadyVelocity(settings, wind, 8.0f).y;
        const auto fewer = PrecipitationEmitter::GenerateStanding({}, settings, 0.8f, PrecipitationLayer::FarField, wind, 0.0f).size();
        if (type == PrecipitationType::Rain)
        {
            EXPECT_FLOAT_EQ(now, before);
            EXPECT_EQ(fewer, many);
            continue;
        }
        EXPECT_LT(before, -4.0f) << "control: gravity and drag alone";
        EXPECT_NEAR(now, -1.5f, 1e-4f);
        const auto height = [&](f32 speed)
        { return 2.0f * settings.FarFieldExtent.y - speed * settings.FarFieldLifetime; };
        EXPECT_NEAR(static_cast<f32>(fewer) / height(now), static_cast<f32>(many) / height(before), 0.02f * static_cast<f32>(many) / height(before));
    }
}

// A storm's flakes are larger, a few flakes are as authored, and rain never changes (#2308).
TEST(PrecipitationEmitter, FlakesGrowWithTheStrengthOfTheSnowfallOnly)
{
    const auto mean = [](PrecipitationType type, f32 growth, f32 intensity, PrecipitationLayer layer)
    {
        auto settings = PrecipitationSettings::GetDefaultsForType(type);
        settings.BaseEmissionRate = 20000;
        settings.StormFlakeSize = growth;
        f32 sum = 0.0f;
        const auto particles = PrecipitationEmitter::GenerateStanding({}, settings, intensity, layer, glm::vec3(1.0f, 0.0f, 0.0f), 5.0f);
        EXPECT_GT(particles.size(), 500u);
        for (const auto& particle : particles)
            sum += particle.InitialVelocitySize.w;
        return sum / static_cast<f32>(std::max<sizet>(particles.size(), 1));
    };
    for (const auto layer : { PrecipitationLayer::NearField, PrecipitationLayer::FarField })
    {
        const f32 authored = mean(PrecipitationType::Snow, 1.0f, 1.0f, layer);
        EXPECT_NEAR(mean(PrecipitationType::Snow, 1.8f, 0.2f, layer) / authored, 1.0f, 0.05f);
        const f32 steady = mean(PrecipitationType::Snow, 1.8f, 0.5f, layer) / authored;
        EXPECT_GT(steady, 1.1f);
        EXPECT_LT(steady, 1.4f);
        EXPECT_NEAR(mean(PrecipitationType::Snow, 1.8f, 1.0f, layer) / authored, 1.8f, 0.09f);
        EXPECT_NEAR(mean(PrecipitationType::Rain, 1.8f, 1.0f, layer) / mean(PrecipitationType::Rain, 1.0f, 1.0f, layer), 1.0f, 0.05f);
    }
}

// A camera that looks down sees a flake climb the screen when it is carried away faster than it falls
// times the cotangent of the angle it is seen at. The limit keeps it below that at any wind, down to
// the lower edge of a 45 degree view tilted by 55 (#2281).
TEST(PrecipitationEmitter, ALimitedDriftNeverCarriesSnowUpTheScreen)
{
    auto settings = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
    const glm::vec3 away(1.0f, 0.0f, 0.0f);
    const f32 steepest = std::tan(glm::radians(55.0f + 22.5f));
    const auto climbs = [&](f32 wind)
    {
        const glm::vec3 velocity = PrecipitationEmitter::SteadyVelocity(settings, away, wind);
        return velocity.x * steepest > -velocity.y;
    };
    EXPECT_TRUE(climbs(5.0f)) << "control: without a limit an ordinary wind does it";
    settings.WindDriftLimit = 1.5f;
    f32 last = 0.0f;
    for (f32 wind = 0.0f; wind <= 60.0f; wind += 1.0f)
    {
        EXPECT_FALSE(climbs(wind)) << wind << " m/s";
        const f32 drift = PrecipitationEmitter::SteadyVelocity(settings, away, wind).x;
        EXPECT_GE(drift, last) << "a harder wind still carries it further";
        last = drift;
    }
}
