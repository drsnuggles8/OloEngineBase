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
//   - A disc sheds the same light wherever it stands on the texel grid, and the
//     mean light handed to the clouds is the picture added up, night included.
//   - The parameter hash moves for every field and is stable for identical inputs.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Renderer/AtmosphereSky.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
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

    TEST(AtmosphereSkyMath, TheSunsDiscIsDrawnWideEnoughForTheGrid)
    {
        auto params = DayParams();
        params.ShowSunDisk = true;
        // The sun is 0.27 degrees in radius, a texel of a 128-texel face 0.9 across.
        EXPECT_NEAR(AtmosphereSky::DrawnDiskRadius(AtmosphereSky::NominalDiskRadius, 128), 2.0f * 2.0f / 128.0f, 1.0e-6f);
        EXPECT_FLOAT_EQ(AtmosphereSky::DrawnDiskRadius(AtmosphereSky::NominalDiskRadius, 2048), AtmosphereSky::NominalDiskRadius);
        EXPECT_FLOAT_EQ(AtmosphereSky::DrawnDiskBrightness(AtmosphereSky::NominalDiskRadius, 2048), 1.0f);

        const auto ubo = AtmosphereSky::ComputeUBO(params, 128);
        const f32 centre = Luma(AtmosphereSky::EvaluateAtDirection(ubo, params.SunDirection));
        const glm::vec3 aside = glm::normalize(params.SunDirection + glm::vec3(0.06f, 0.0f, 0.0f));
        EXPECT_GT(centre, 4.0f * Luma(AtmosphereSky::EvaluateAtDirection(ubo, aside)));

        // Behind the horizon there is no disc to see, however low the ray.
        params.SunDirection = glm::normalize(glm::vec3(1.0f, -0.05f, 0.0f));
        const auto set = AtmosphereSky::ComputeUBO(params, 128);
        EXPECT_LT(Luma(AtmosphereSky::EvaluateAtDirection(set, params.SunDirection)), 1.0f);
    }

    // The picture is painted with the light at each texel's centre. A disc that moves
    // over the grid must shed the same light wherever it stands; one of three quarters
    // of a texel lost most of it between four texels.
    TEST(AtmosphereSkyMath, ADiscShedsTheSameLightWhereverItStandsOnTheGrid)
    {
        for (const u32 resolution : { 128u, 256u })
        {
            for (const bool moon : { false, true })
            {
                const f32 texel = 2.0f / static_cast<f32>(resolution);
                f32 least = std::numeric_limits<f32>::max();
                f32 most = 0.0f;
                // Places on the upper face: in its middle, where a texel is widest, and aside.
                for (const glm::vec2 place : { glm::vec2(0.0f), glm::vec2(0.3f, 0.1f), glm::vec2(0.5f, 0.5f) })
                {
                    for (u32 step = 0; step < 25; ++step)
                    {
                        const glm::vec2 at = place + texel * glm::vec2(static_cast<f32>(step % 5u), static_cast<f32>(step / 5u)) / 5.0f;
                        const glm::vec3 toward = glm::normalize(glm::vec3(at.x, 1.0f, at.y));
                        AtmosphereSkyParameters with = moon ? NightParams() : DayParams();
                        with.StarIntensity = 0.0f;
                        with.ShowSunDisk = !moon;
                        (moon ? with.MoonDirection : with.SunDirection) = toward;
                        const AtmosphereSkyUBO lit = AtmosphereSky::ComputeUBO(with, resolution);
                        AtmosphereSkyUBO dark = lit; // the same sky, its disc switched off
                        dark.SunDisk = glm::vec4(0.0f, 0.0f, 0.0f, lit.SunDisk.w);
                        dark.MeanLight.w = 0.0f;

                        f32 light = 0.0f;
                        const auto x0 = static_cast<i32>((at.x + 1.0f) / texel);
                        const auto z0 = static_cast<i32>((at.y + 1.0f) / texel);
                        for (i32 z = z0 - 4; z <= z0 + 4; ++z)
                        {
                            for (i32 x = x0 - 4; x <= x0 + 4; ++x)
                            {
                                const glm::vec3 onFace((static_cast<f32>(x) + 0.5f) * texel - 1.0f, 1.0f, (static_cast<f32>(z) + 0.5f) * texel - 1.0f);
                                const f32 away = glm::length(onFace);
                                const glm::vec3 direction = onFace / away;
                                light += Luma(AtmosphereSky::EvaluateAtDirection(lit, direction) - AtmosphereSky::EvaluateAtDirection(dark, direction)) / (away * away * away);
                            }
                        }
                        // The sun's own strength changes a little with its height.
                        light /= moon ? 1.0f : Luma(glm::vec3(lit.SunDisk));
                        least = std::min(least, light);
                        most = std::max(most, light);
                    }
                }
                EXPECT_GT(least, 0.0f);
                EXPECT_LT(most, 1.08f * least) << (moon ? "moon" : "sun") << " at " << resolution;
            }
        }

        // Wider, but not more light: at most what a disc of three quarters of a texel sheds.
        const f32 drawn = AtmosphereSky::DrawnDiskRadius(AtmosphereSky::NominalDiskRadius, 128);
        const f32 counted = 0.75f * 2.0f / 128.0f;
        EXPECT_NEAR(AtmosphereSky::DrawnDiskBrightness(AtmosphereSky::NominalDiskRadius, 128) * drawn * drawn, counted * counted, 1.0e-3f * counted * counted);
    }

    // What the clouds are lit by.
    TEST(AtmosphereSkyMath, MeanLightIsTheSkyAddedUpAllRoundByDayAndByNight)
    {
        struct Case
        {
            const char* Name;
            f32 NightBlend;
            f32 CloudCover;
            f32 Moon;
        };
        for (const Case& c : { Case{ "day", 0.0f, 0.0f, 1.0f }, Case{ "overcast", 0.0f, 0.8f, 1.0f }, Case{ "night, full moon", 1.0f, 0.0f, 1.0f },
                               Case{ "night, new moon", 1.0f, 0.0f, 0.0f }, Case{ "dusk", 0.5f, 0.0f, 1.0f } })
        {
            AtmosphereSkyParameters params = NightParams();
            params.NightBlendFactor = c.NightBlend;
            params.CloudCover = c.CloudCover;
            params.MoonIlluminatedFraction = c.Moon;
            const auto ubo = AtmosphereSky::ComputeUBO(params, kResolution);
            constexpr u32 kDirections = 100000;
            glm::dvec3 sum(0.0);
            for (u32 i = 0; i < kDirections; ++i)
            {
                const f32 y = 1.0f - 2.0f * (static_cast<f32>(i) + 0.5f) / static_cast<f32>(kDirections);
                const f64 turn = (static_cast<f64>(i) + 0.5) * glm::pi<f64>() * (3.0 - std::sqrt(5.0));
                const f32 level = std::sqrt(1.0f - y * y);
                sum += glm::dvec3(AtmosphereSky::EvaluateAtDirection(ubo, { level * static_cast<f32>(std::cos(turn)), y, level * static_cast<f32>(std::sin(turn)) }));
            }
            const glm::vec3 mean(sum / static_cast<f64>(kDirections));
            for (int i = 0; i < 3; ++i)
                EXPECT_NEAR(ubo.MeanLight[i], mean[i], 0.1f * mean[i]) << c.Name << ", channel " << i;
        }

        // A night without brightness is black for the clouds too.
        AtmosphereSkyParameters black = NightParams();
        black.NightBrightness = 0.0f;
        EXPECT_FLOAT_EQ(Luma(glm::vec3(AtmosphereSky::ComputeUBO(black, kResolution).MeanLight)), 0.0f);
    }

    // The authored glow of the sun in fog goes with this, under a clock and without one.
    TEST(AtmosphereSkyMath, TheSunsShareIsNoughtWithoutASunAndOneAtItsStrongest)
    {
        AtmosphereSkyParameters params = DayParams();
        EXPECT_GT(AtmosphereSky::SunShare(params, params.SunStrength), 0.95f);
        EXPECT_LE(AtmosphereSky::SunShare(params, params.SunStrength), 1.0f);
        // A direction as an inspector gives it, not of length 1.
        AtmosphereSkyParameters longer = params;
        longer.SunDirection *= 3.0f;
        EXPECT_FLOAT_EQ(AtmosphereSky::SunShare(longer, params.SunStrength), AtmosphereSky::SunShare(params, params.SunStrength));

        const auto without = [&params](auto&& change)
        {
            AtmosphereSkyParameters p = params;
            change(p);
            return AtmosphereSky::SunShare(p, p.SunStrength);
        };
        EXPECT_FLOAT_EQ(without([](auto& p)
                                { p.SunStrength = 0.0f; }),
                        0.0f);
        EXPECT_FLOAT_EQ(without([](auto& p)
                                { p.CloudCover = 1.0f; }),
                        0.0f);
        EXPECT_FLOAT_EQ(without([](auto& p)
                                { p.SunDirection.y = -0.7f; }),
                        0.0f);
        EXPECT_LT(without([](auto& p)
                          { p.SunDirection = glm::vec3(1.0f, 0.05f, 0.0f); }),
                  0.6f)
            << "a low sun has less of its light left";
        EXPECT_TRUE(std::isfinite(AtmosphereSky::SunShare(params, std::numeric_limits<f32>::quiet_NaN())));
    }

    TEST(AtmosphereSkyMath, CloudsTakeFromTheSkyWhatTheyTakeFromTheSun)
    {
        auto params = DayParams();
        params.Air.GroundBrightness = 0.0f; // the cover alone, without the land's light on it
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
        EXPECT_NEAR(Luma(AtmosphereSky::EvaluateAtDirection(rain, zenith)) * 7.0f * glm::pi<f32>() / 9.0f, 0.25f * above, 0.01f * above)
            << "a quarter through wet clouds";

        // Half a cover is half of both.
        params.CloudWetness = 0.0f;
        params.CloudCover = 0.5f;
        const auto half = AtmosphereSky::ComputeUBO(params, kResolution);
        const glm::vec3 between = AtmosphereSky::EvaluateAtDirection(half, zenith);
        for (int i = 0; i < 3; ++i)
            EXPECT_NEAR(between[i], 0.5f * (blue[i] + white[i]), 1.0e-3f);
    }

    TEST(AtmosphereSkyMath, OnlyAClosedDeckShinesWithTheCoversLight)
    {
        auto params = DayParams();
        const auto cover = [&params](f32 clouds)
        {
            params.CloudCover = clouds;
            return AtmosphereSky::ClosedCover(AtmosphereSky::ComputeUBO(params, kResolution));
        };
        EXPECT_FLOAT_EQ(cover(0.1f).w, 0.0f) << "single clouds are lit by the sun";
        EXPECT_GT(cover(0.6f).w, cover(0.4f).w);
        EXPECT_FLOAT_EQ(cover(0.9f).w, 1.0f);
        const auto closed = AtmosphereSky::ComputeUBO(params, kResolution);
        params.CloudCover = 1.0f;
        const glm::vec3 overhead = AtmosphereSky::EvaluateAtDirection(AtmosphereSky::ComputeUBO(params, kResolution), glm::vec3(0.0f, 1.0f, 0.0f));
        EXPECT_NEAR(Luma(glm::vec3(AtmosphereSky::ClosedCover(closed))), Luma(overhead), 0.01f * Luma(overhead)) << "the light the sky shows overhead";

        // By night it is as bright as the night sky on average, and evenly so.
        params.NightBlendFactor = 1.0f;
        EXPECT_FLOAT_EQ(cover(0.9f).w, 1.0f);
        const auto dark = AtmosphereSky::ComputeUBO(params, kResolution);
        EXPECT_FLOAT_EQ(cover(0.9f).b, dark.MeanLight.b);
        EXPECT_FLOAT_EQ(AtmosphereSky::CoverAtHorizon(dark), 1.0f);
    }

    TEST(AtmosphereSkyMath, SnowMakesAnOvercastDayBrighterAndMoreEven)
    {
        const auto over = [](f32 ground)
        {
            auto params = DayParams();
            params.Air.GroundBrightness = ground;
            params.CloudCover = 1.0f;
            return AtmosphereSky::ComputeUBO(params, kResolution);
        };
        const auto low = [](const AtmosphereSkyUBO& ubo)
        { return Luma(AtmosphereSky::EvaluateAtDirection(ubo, glm::normalize(glm::vec3(1.0f, 0.01f, 0.0f)))); };
        const auto overhead = [](const AtmosphereSkyUBO& ubo)
        { return Luma(AtmosphereSky::EvaluateAtDirection(ubo, glm::vec3(0.0f, 1.0f, 0.0f))); };
        const auto forest = over(0.1f);
        const auto snow = over(0.8f);
        // Light goes to and fro between snow and cloud: 1 / (1 - 0.8 x 0.6) = 1.9 times as much of it.
        EXPECT_GT(overhead(snow), 1.4f * overhead(forest));
        EXPECT_GT(low(snow), 0.6f * overhead(snow));
        EXPECT_LT(low(forest), 0.45f * overhead(forest));

        // Falling snow takes the light of clouds and land, so it veils a mountain in white, not in grey.
        for (const glm::vec3& light : AtmosphereSky::FogLight(snow))
        {
            EXPECT_GT(Luma(light), 0.7f * overhead(snow));
            EXPECT_NEAR(Luma(light), Luma(glm::vec3(snow.MeanLight)), 0.02f * Luma(light));
        }
    }

    TEST(AtmosphereSkyMath, NoLineIsDrawnAlongTheHorizon)
    {
        // A scene's ground or sea ends short of the horizon. The land in the sky's
        // picture fades in below it, by day, in the evening and under clouds.
        for (const f32 sun : { 40.0f, 3.0f })
        {
            for (const f32 cover : { 0.0f, 1.0f })
            {
                auto params = DayParams();
                params.SunDirection = glm::vec3(std::cos(glm::radians(sun)), std::sin(glm::radians(sun)), 0.0f);
                params.CloudCover = cover;
                const auto ubo = AtmosphereSky::ComputeUBO(params, kResolution);
                const auto at = [&ubo](f32 degrees)
                {
                    const f32 elevation = ubo.SunDisk.w + glm::radians(degrees);
                    return Luma(AtmosphereSky::DaylightAtDirection(ubo, glm::vec3(0.0f, std::sin(elevation), std::cos(elevation))));
                };
                const f32 whole = std::abs(at(0.2f) - at(-4.0f));
                for (f32 degrees = 0.2f; degrees > -4.0f; degrees -= 0.1f)
                    EXPECT_LT(std::abs(at(degrees) - at(degrees - 0.1f)), 0.1f * whole + 0.01f * at(0.2f)) << "sun " << sun << ", cover " << cover << ", at " << degrees;
            }
        }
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
