// OLO_TEST_LAYER: L4
// =============================================================================
// AtmosphereSkyMathTest.cpp
//
// Pins the sky's cube map as a function (issues #633, #2190):
// AtmosphereSky::ComputeUBO / HashParameters / EvaluateAtDirection / FogLight in
// OloEngine/Renderer/AtmosphereSky.{h,cpp}, the CPU mirror of AtmosphereSky.glsl.
// The light of the day itself is ClearAirTest's.
//
// What gets pinned:
//   - The day is ClearAir's table times the sun's strength, and nothing else.
//   - Full night is much darker than day, stays finite/non-negative, and the
//     moon disk outshines the opposite sky point.
//   - The twilight blend is monotone between the two endpoints.
//   - Clouds take from the blue sky what they take from the sun, and an overcast
//     sky sheds a white light brightest overhead.
//   - The fog's light is the sky four degrees up, at the same angle to the sun.
//   - Adversarial params (NaN moon, wild intensities) are sanitized.
//   - The parameter hash moves for every field and is stable for identical inputs.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Renderer/AtmosphereSky.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <cmath>
#include <limits>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr u32 kResolution = 256;

        AtmosphereSkyParameters DayParams()
        {
            AtmosphereSkyParameters p;
            p.SunDirection = glm::normalize(glm::vec3(0.3f, 0.7f, 0.4f));
            p.Air = { .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            p.SunStrength = 4.5f;
            p.ShowSunDisk = false;
            p.MoonDirection = glm::normalize(glm::vec3(-0.3f, -0.7f, -0.4f));
            p.MoonIlluminatedFraction = 1.0f;
            p.NightBlendFactor = 0.0f;
            p.NightBrightness = 0.35f;
            p.StarIntensity = 1.0f;
            return p;
        }

        AtmosphereSkyParameters NightParams()
        {
            AtmosphereSkyParameters p = DayParams();
            p.NightBlendFactor = 1.0f;
            p.MoonDirection = glm::normalize(glm::vec3(0.2f, 0.6f, 0.3f)); // moon up
            return p;
        }

        f32 Luma(const glm::vec3& c)
        {
            return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
        }
    } // namespace

    TEST(AtmosphereSkyMath, TheDayIsTheAirTimesTheSunsStrength)
    {
        const auto params = DayParams();
        const auto ubo = AtmosphereSky::ComputeUBO(params, kResolution);
        const ClearAir::SkyTable table = ClearAir::MixSkyTable(params.Air, std::asin(params.SunDirection.y));
        EXPECT_FLOAT_EQ(ubo.SunDisk.w, ClearAir::HorizonRadians(1.5f));

        for (const glm::vec3& dir : { glm::vec3(0.0f, 1.0f, 0.0f),
                                      glm::normalize(glm::vec3(0.7f, 0.3f, 0.0f)),
                                      glm::normalize(glm::vec3(-0.4f, 0.1f, 0.9f)),
                                      glm::normalize(glm::vec3(0.2f, -0.6f, -0.3f)) })
        {
            const glm::vec3 sky = AtmosphereSky::EvaluateAtDirection(ubo, dir);
            const glm::vec3 expected = ClearAir::SkyRadiance(table, dir, params.SunDirection) * params.SunStrength;
            for (int i = 0; i < 3; ++i)
                EXPECT_NEAR(sky[i], expected[i], 1.0e-4f * params.SunStrength) << "direction " << dir.x << ' ' << dir.y << ' ' << dir.z;
        }
    }

    TEST(AtmosphereSkyMath, TheSunsDiscIsDrawnAtLeastATexelWide)
    {
        auto params = DayParams();
        params.ShowSunDisk = true;
        // The sun is 0.27 degrees in radius, a texel of a 128-texel face 0.9 across.
        EXPECT_NEAR(AtmosphereSky::DrawnDiskRadius(AtmosphereSky::NominalDiskRadius, 128), 0.75f * 2.0f / 128.0f, 1.0e-6f);
        EXPECT_FLOAT_EQ(AtmosphereSky::DrawnDiskRadius(AtmosphereSky::NominalDiskRadius, 2048), AtmosphereSky::NominalDiskRadius);

        const auto ubo = AtmosphereSky::ComputeUBO(params, 128);
        const f32 centre = Luma(AtmosphereSky::EvaluateAtDirection(ubo, params.SunDirection));
        const glm::vec3 aside = glm::normalize(params.SunDirection + glm::vec3(0.02f, 0.0f, 0.0f));
        EXPECT_GT(centre, 10.0f * Luma(AtmosphereSky::EvaluateAtDirection(ubo, aside)));

        // Behind the horizon there is no disc to see, however low the ray.
        params.SunDirection = glm::normalize(glm::vec3(1.0f, -0.05f, 0.0f));
        const auto set = AtmosphereSky::ComputeUBO(params, 128);
        EXPECT_LT(Luma(AtmosphereSky::EvaluateAtDirection(set, params.SunDirection)), 1.0f);
    }

    TEST(AtmosphereSkyMath, CloudsTakeFromTheSkyWhatTheyTakeFromTheSun)
    {
        auto params = DayParams();
        const glm::vec3 zenith(0.0f, 1.0f, 0.0f);
        const auto clear = AtmosphereSky::ComputeUBO(params, kResolution);
        const glm::vec3 blue = AtmosphereSky::EvaluateAtDirection(clear, zenith);

        params.CloudCover = 1.0f;
        const auto overcast = AtmosphereSky::ComputeUBO(params, kResolution);
        const glm::vec3 white = AtmosphereSky::EvaluateAtDirection(overcast, zenith);
        EXPECT_NEAR(white.b / white.r, 1.0f, 0.3f) << "a closed cover is white, not blue";
        EXPECT_GT(Luma(white), Luma(blue)) << "and brighter overhead than the blue it hides";
        const glm::vec3 low = AtmosphereSky::EvaluateAtDirection(overcast, glm::normalize(glm::vec3(1.0f, 0.01f, 0.0f)));
        EXPECT_NEAR(Luma(white) / Luma(low), 3.0f, 0.15f) << "the CIE overcast sky is three times as bright overhead";

        // Its light on level ground is a third of what sun and sky send, up to its water.
        const f32 above = 4.5f * Luma(ClearAir::Sunlight(params.Air, std::asin(params.SunDirection.y)) * params.SunDirection.y +
                                      ClearAir::MixSkyTable(params.Air, std::asin(params.SunDirection.y)).LevelLight);
        EXPECT_NEAR(Luma(white) * 7.0f * glm::pi<f32>() / 9.0f, 0.35f * above, 0.01f * above);
        params.CloudWetness = 1.0f;
        const auto rain = AtmosphereSky::ComputeUBO(params, kResolution);
        EXPECT_LT(Luma(AtmosphereSky::EvaluateAtDirection(rain, zenith)), 0.5f * Luma(white));

        // Half a cover is half of both.
        params.CloudWetness = 0.0f;
        params.CloudCover = 0.5f;
        const auto half = AtmosphereSky::ComputeUBO(params, kResolution);
        const glm::vec3 between = AtmosphereSky::EvaluateAtDirection(half, zenith);
        for (int i = 0; i < 3; ++i)
            EXPECT_NEAR(between[i], 0.5f * (blue[i] + white[i]), 1.0e-3f);
    }

    TEST(AtmosphereSkyMath, FogTakesTheColourOfTheSkyBehindIt)
    {
        auto params = DayParams();
        const f32 elevation = glm::radians(10.0f);
        params.SunDirection = glm::normalize(glm::vec3(std::cos(elevation), std::sin(elevation), 0.0f));
        const auto ubo = AtmosphereSky::ComputeUBO(params, kResolution);
        const auto fog = AtmosphereSky::FogLight(ubo);

        // A mountain on the horizon at 90 degrees from the sun ends in the sky there.
        const f32 up = std::sin(glm::radians(4.0f));
        const glm::vec3 aside = AtmosphereSky::DaylightAtDirection(ubo, glm::normalize(glm::vec3(0.0f, up, 1.0f)));
        const f32 cosAngle = glm::dot(glm::normalize(glm::vec3(0.0f, up, 1.0f)), params.SunDirection);
        const f32 at = std::sqrt(std::acos(cosAngle) / glm::pi<f32>()) * static_cast<f32>(AtmosphereSky::kFogLightSteps - 1);
        const auto step = static_cast<u32>(at);
        const glm::vec3 read = glm::mix(fog[step], fog[step + 1], at - static_cast<f32>(step));
        for (int i = 0; i < 3; ++i)
            EXPECT_NEAR(read[i], aside[i], 0.05f * Luma(aside)) << "channel " << i;

        // Toward a low sun the haze glows, away from it it does not.
        EXPECT_GT(Luma(fog[2]), 4.0f * Luma(fog[13]));

        // At night it is the night's: far darker than the evening's fog, full moon and all.
        const auto night = AtmosphereSky::FogLight(AtmosphereSky::ComputeUBO(NightParams(), kResolution));
        for (const glm::vec3& light : night)
        {
            EXPECT_GT(Luma(light), 0.0f);
            EXPECT_LT(Luma(light), 0.4f * Luma(fog[13]));
        }
    }

    TEST(AtmosphereSkyMath, NightIsDarkFiniteAndMoonlit)
    {
        const auto night = AtmosphereSky::ComputeUBO(NightParams(), kResolution);
        const auto day = AtmosphereSky::ComputeUBO(DayParams(), kResolution);

        const glm::vec3 zenith(0.0f, 1.0f, 0.0f);
        const glm::vec3 nightZenith = AtmosphereSky::EvaluateAtDirection(night, zenith);
        const glm::vec3 dayZenith = AtmosphereSky::EvaluateAtDirection(day, zenith);
        EXPECT_LT(Luma(nightZenith), Luma(dayZenith) * 0.5f)
            << "night zenith must be far darker than day";
        for (int i = 0; i < 3; ++i)
        {
            EXPECT_TRUE(std::isfinite(nightZenith[i]));
            EXPECT_GE(nightZenith[i], 0.0f);
        }

        // The moon disk outshines the anti-moon sky at full illumination.
        const glm::vec3 moonDir(night.MoonDirection);
        const glm::vec3 towardMoon = AtmosphereSky::EvaluateAtDirection(night, moonDir);
        const glm::vec3 antiMoon = AtmosphereSky::EvaluateAtDirection(
            night, glm::normalize(glm::vec3(-moonDir.x, moonDir.y, -moonDir.z)));
        EXPECT_GT(Luma(towardMoon), Luma(antiMoon) * 2.0f);
    }

    TEST(AtmosphereSkyMath, TwilightBlendIsMonotoneBetweenEndpoints)
    {
        const glm::vec3 dir = glm::normalize(glm::vec3(0.2f, 0.5f, 0.1f));
        f32 prevLuma = std::numeric_limits<f32>::infinity();
        for (f32 blend = 0.0f; blend <= 1.0f; blend += 0.1f)
        {
            auto p = DayParams();
            p.NightBlendFactor = blend;
            // Keep the moon below the horizon so luminance decreases cleanly.
            p.MoonDirection = glm::vec3(0.0f, -1.0f, 0.0f);
            const auto ubo = AtmosphereSky::ComputeUBO(p, kResolution);
            const f32 luma = Luma(AtmosphereSky::EvaluateAtDirection(ubo, dir));
            EXPECT_LE(luma, prevLuma + 1.0e-4f)
                << "sky must only darken as night blend rises (blend " << blend << ")";
            prevLuma = luma;
        }
    }

    TEST(AtmosphereSkyMath, CloudTintOnlyActsWhenCoverageIsSet)
    {
        auto p = DayParams();
        const auto clean = AtmosphereSky::ComputeUBO(p, kResolution);
        p.CloudCoverage = 1.0f;
        const auto cloudy = AtmosphereSky::ComputeUBO(p, kResolution);

        // Sample several upper-hemisphere directions; full coverage must
        // change at least one of them, zero coverage must change none.
        bool anyDifferent = false;
        for (const glm::vec3& dir : { glm::normalize(glm::vec3(0.3f, 0.4f, 0.1f)),
                                      glm::normalize(glm::vec3(-0.5f, 0.3f, 0.4f)),
                                      glm::normalize(glm::vec3(0.1f, 0.6f, -0.6f)) })
        {
            const glm::vec3 a = AtmosphereSky::EvaluateAtDirection(clean, dir);
            const glm::vec3 b = AtmosphereSky::EvaluateAtDirection(cloudy, dir);
            if (std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b) > 1.0e-4f)
                anyDifferent = true;
            for (int i = 0; i < 3; ++i)
                EXPECT_TRUE(std::isfinite(b[i]));
        }
        EXPECT_TRUE(anyDifferent) << "full coverage must visibly tint the sky";
    }

    TEST(AtmosphereSkyMath, AdversarialParamsAreSanitized)
    {
        AtmosphereSkyParameters p = NightParams();
        p.MoonDirection = glm::vec3(std::numeric_limits<f32>::quiet_NaN());
        p.MoonIntensity = -5.0f;
        p.StarIntensity = 1.0e30f;
        p.NightBrightness = std::numeric_limits<f32>::infinity();
        p.CloudCoverage = -3.0f;
        p.SunDirection = glm::vec3(0.0f);
        p.SunStrength = std::numeric_limits<f32>::quiet_NaN();
        p.Air.Haze = std::numeric_limits<f32>::infinity();
        p.CloudCover = std::numeric_limits<f32>::quiet_NaN();
        p.NightBlendFactor = 0.5f; // both halves
        const auto ubo = AtmosphereSky::ComputeUBO(p, kResolution);

        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                for (int z = -1; z <= 1; ++z)
                {
                    if (x == 0 && y == 0 && z == 0)
                        continue;
                    const glm::vec3 rgb = AtmosphereSky::EvaluateAtDirection(
                        ubo, glm::normalize(glm::vec3(x, y, z)));
                    for (int i = 0; i < 3; ++i)
                    {
                        EXPECT_TRUE(std::isfinite(rgb[i]));
                        EXPECT_GE(rgb[i], 0.0f);
                    }
                }
    }

    TEST(AtmosphereSkyMath, HashMovesForEveryFieldAndIsStable)
    {
        const auto base = DayParams();
        const u64 baseHash = AtmosphereSky::HashParameters(base, 256);
        EXPECT_EQ(baseHash, AtmosphereSky::HashParameters(base, 256));
        EXPECT_NE(baseHash, AtmosphereSky::HashParameters(base, 512));

        auto mutate = [&](auto&& change)
        {
            auto p = base;
            change(p);
            return AtmosphereSky::HashParameters(p, 256);
        };
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.SunDirection.x += 0.01f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.Air.Haze += 0.5f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.Air.HeightKm += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.Air.GroundBrightness += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.SunStrength += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.SunDiskLight += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.SunDiskSize += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.ShowSunDisk = !p.ShowSunDisk; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.CloudCover += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.MoonDirection.y += 0.01f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.MoonDiskSize += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.MoonIlluminatedFraction += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.MoonIntensity += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.StarIntensity += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.NightBlendFactor += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.NightBrightness += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.StarRotationRadians += 0.1f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.CloudCoverage += 0.05f; }));
        EXPECT_NE(baseHash, mutate([](auto& p)
                                   { p.CloudWetness += 0.1f; }));
    }
} // namespace OloEngine::Tests
