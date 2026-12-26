// OLO_TEST_LAYER: L1
// =============================================================================
// ClearAirTest.cpp
//
// Pins the light of a clear day computed from the air (issue #2190,
// OloEngine/Atmosphere/ClearAir.{h,cpp}): the sunlight that arrives, the sky's
// tables, and what they have to have in common with a real day. Pure CPU math.
//
// Where the expected values come from:
//   - Sun against sky, 7 to 10 on a clear day: open shade is three stops darker
//     than sunlight (the "sunny 16" rule), and at the Jungfraujoch 11 % of a clear
//     day's radiation comes from the sky. Taken as the solar trade measures it:
//     the sun on a surface that faces it over the sky on open level ground.
//   - The share of the sun that arrives: summed over 400 steps here, with the
//     published densities, against the closed form the engine uses.
//   - The table: against the same light added up along the ray.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Atmosphere/ClearAir.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        // A clear winter day on an alpine slope: what the issue's ratio is about.
        constexpr ClearAir::Air kAlpine{ .Haze = 25.0f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };

        [[nodiscard]] f32 Luma(const glm::vec3& c)
        {
            return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        [[nodiscard]] glm::vec3 Toward(f32 heightDegrees, f32 turnDegrees)
        {
            const f32 h = glm::radians(heightDegrees);
            const f32 t = glm::radians(turnDegrees);
            return { std::cos(h) * std::cos(t), std::sin(h), std::cos(h) * std::sin(t) };
        }

        // Every direction once, evenly (a golden-angle spiral).
        [[nodiscard]] std::vector<glm::vec3> AllRound(u32 count)
        {
            std::vector<glm::vec3> directions;
            directions.reserve(count);
            for (u32 i = 0; i < count; ++i)
            {
                const f32 y = 1.0f - 2.0f * (static_cast<f32>(i) + 0.5f) / static_cast<f32>(count);
                const f32 turn = static_cast<f32>(i) * 2.399963f;
                const f32 level = std::sqrt(1.0f - y * y);
                directions.push_back({ level * std::cos(turn), y, level * std::sin(turn) });
            }
            return directions;
        }

        // The light left after a way out through the air, added up in double precision
        // from the densities of Hillaire 2020. White balance is left out.
        [[nodiscard]] glm::dvec3 SummedShare(f64 heightKm, f64 elevation, f64 haze)
        {
            constexpr f64 kGround = 6360.0;
            constexpr f64 kTop = 6460.0;
            constexpr u32 kSteps = 400;
            const glm::dvec3 air(5.802e-3, 13.558e-3, 33.1e-3);
            const glm::dvec3 ozone(0.650e-3, 1.881e-3, 0.085e-3);
            const f64 r = kGround + heightKm;
            const f64 up = std::sin(elevation);
            if (up < 0.0 && r * r * (up * up - 1.0) + kGround * kGround >= 0.0)
                return glm::dvec3(0.0);
            const f64 length = -r * up + std::sqrt(r * r * (up * up - 1.0) + kTop * kTop);
            glm::dvec3 lost(0.0);
            for (u32 i = 0; i < kSteps; ++i)
            {
                const f64 a = std::pow(static_cast<f64>(i) / kSteps, 2.0);
                const f64 b = std::pow(static_cast<f64>(i + 1) / kSteps, 2.0);
                const f64 s = 0.5 * (a + b) * length;
                const f64 height = std::sqrt(r * r + s * s + 2.0 * r * up * s) - kGround;
                lost += (air * std::exp(-height / 8.0) + glm::dvec3(4.44e-3 * haze * std::exp(-height / 1.2)) +
                         ozone * std::max(0.0, 1.0 - std::abs(height - 25.0) / 15.0)) *
                        ((b - a) * length);
            }
            return glm::exp(-lost);
        }
    } // namespace

    // ---------- The sun ----------

    TEST(ClearAir, TheSunlightThatArrivesMatchesTheSumAlongItsWay)
    {
        // With the sun overhead at the top of the tables next to nothing is lost, so
        // the colour it has there is the white balance.
        const glm::dvec3 above(ClearAir::Sunlight({ .Haze = 0.0f, .HeightKm = 12.0f }, glm::half_pi<f32>()));
        const glm::dvec3 balance = above / SummedShare(12.0, glm::half_pi<f64>(), 0.0);
        EXPECT_NEAR(balance.r, 0.88, 0.02);
        EXPECT_NEAR(balance.g, 1.01, 0.02);
        EXPECT_NEAR(balance.b, 1.12, 0.02);

        for (const f32 height : { 0.0f, 0.5f, 1.5f, 3.0f, 5.0f, 8.0f, 12.0f })
        {
            for (const f32 degrees : { 1.0f, 2.0f, 3.0f, 5.0f, 8.0f, 12.0f, 20.0f, 45.0f, 90.0f })
            {
                const glm::dvec3 summed = SummedShare(height, glm::radians(static_cast<f64>(degrees)), 25.0) * balance;
                const glm::vec3 closed = ClearAir::Sunlight({ .Haze = 25.0f, .HeightKm = height }, glm::radians(degrees));
                for (glm::length_t c = 0; c < 3; ++c)
                    EXPECT_NEAR(closed[c], summed[c], 0.03) << height << " km, sun at " << degrees << " degrees, channel " << c;
            }
        }
    }

    TEST(ClearAir, TheSunReddensAsItSinksAndIsGoneBelowTheHorizon)
    {
        f32 brighter = std::numeric_limits<f32>::max();
        f32 redder = 0.0f;
        for (f32 degrees = 90.0f; degrees >= -1.0f; degrees -= 0.5f)
        {
            const glm::vec3 light = ClearAir::Sunlight(kAlpine, glm::radians(degrees));
            EXPECT_LE(Luma(light), brighter + 1.0e-6f) << degrees;
            brighter = Luma(light);
            if (light.b > 1.0e-4f)
            {
                EXPECT_GE(light.r / light.b, redder - 1.0e-3f) << degrees;
                redder = light.r / light.b;
            }
        }
        const glm::vec3 noon = ClearAir::Sunlight(kAlpine, glm::radians(50.0f));
        EXPECT_NEAR(noon.r / noon.g, 1.0f, 0.06f) << "snow in the noon sun is white";
        EXPECT_NEAR(noon.b / noon.g, 1.0f, 0.06f);
        // At 1500 m the horizon lies 1.24 degrees below level.
        EXPECT_NEAR(glm::degrees(ClearAir::HorizonRadians(1.5f)), -1.244f, 0.01f);
        EXPECT_FLOAT_EQ(Luma(ClearAir::Sunlight(kAlpine, glm::radians(-1.6f))), 0.0f);
        EXPECT_FLOAT_EQ(Luma(ClearAir::Sunlight(kAlpine, glm::radians(-90.0f))), 0.0f);
    }

    TEST(ClearAir, TurbidityCountsTheDepthOfTheAirAlone)
    {
        EXPECT_FLOAT_EQ(ClearAir::HazeFromTurbidity(1.0f), 0.0f);
        // Vertical optical depths at 550 nm: 0.1085 for air, 0.00533 for a haze of 1.
        EXPECT_NEAR(ClearAir::HazeFromTurbidity(2.0f), 20.4f, 0.1f);
        EXPECT_NEAR(ClearAir::HazeFromTurbidity(2.5f), 30.5f, 0.1f);
        EXPECT_FLOAT_EQ(ClearAir::HazeFromTurbidity(-3.0f), 0.0f);
        EXPECT_TRUE(std::isfinite(ClearAir::HazeFromTurbidity(std::numeric_limits<f32>::quiet_NaN())));
        EXPECT_TRUE(std::isfinite(ClearAir::HazeFromTurbidity(std::numeric_limits<f32>::infinity())));
    }

    // ---------- The sky ----------

    TEST(ClearAir, TheSunIsSevenToTenTimesAsStrongAsTheSkyOnAClearDay)
    {
        for (const f32 degrees : { 20.0f, 27.0f, 35.0f, 50.0f, 60.0f })
        {
            const f32 elevation = glm::radians(degrees);
            const f32 sun = Luma(ClearAir::Sunlight(kAlpine, elevation));
            const f32 sky = Luma(ClearAir::MixSkyTable(kAlpine, elevation).LevelLight);
            EXPECT_GE(sun / sky, 7.0f) << "sun at " << degrees << " degrees";
            EXPECT_LE(sun / sky, 10.0f) << "sun at " << degrees << " degrees";
        }
        // Haze takes from the sun and gives to the sky.
        ClearAir::Air hazy = kAlpine;
        hazy.Haze = 100.0f;
        const f32 elevation = glm::radians(35.0f);
        EXPECT_LT(Luma(ClearAir::Sunlight(hazy, elevation)) / Luma(ClearAir::MixSkyTable(hazy, elevation).LevelLight), 5.0f);
    }

    // The seven to ten above are the sun on a surface that faces it over the sky on
    // open level ground, which is how outdoor measurements give them. The facing surface itself
    // gets more from the sky, because it looks into the glow round the sun, and the
    // land in front of it besides.
    TEST(ClearAir, ASurfaceFacingTheSunGetsMoreOfTheSkyThanLevelGround)
    {
        const std::vector<glm::vec3> directions = AllRound(8192);
        const auto sunOverSky = [&directions](const ClearAir::Air& air, f32 elevation)
        {
            const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, elevation);
            const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
            f32 sky = 0.0f;
            for (const glm::vec3& direction : directions)
            {
                if (direction.y > 0.0f)
                    sky += Luma(ClearAir::SkyRadiance(table, direction, sun)) * std::max(glm::dot(direction, sun), 0.0f);
            }
            sky *= 4.0f * glm::pi<f32>() / static_cast<f32>(directions.size());
            return Luma(ClearAir::Sunlight(air, elevation)) / sky;
        };
        // From the same sum in a program of its own (docs/guides/clear-air-sky.md).
        EXPECT_NEAR(sunOverSky(kAlpine, glm::radians(31.0f)), 6.2f, 0.5f);
        EXPECT_NEAR(sunOverSky(kAlpine, glm::radians(43.0f)), 6.5f, 0.5f);
        // At the height KESTREL's mountain is seen from, it is 7 to 10 on this measure too.
        const ClearAir::Air high{ .Haze = 24.4f, .HeightKm = 2.3f, .GroundBrightness = 0.6f };
        for (const f32 degrees : { 20.0f, 31.0f, 43.0f, 60.0f })
        {
            EXPECT_GE(sunOverSky(high, glm::radians(degrees)), 7.0f) << degrees;
            EXPECT_LE(sunOverSky(high, glm::radians(degrees)), 10.0f) << degrees;
        }
    }

    TEST(ClearAir, LevelLightIsTheTableAddedUpOverTheSky)
    {
        const f32 elevation = glm::radians(33.3f);
        const ClearAir::SkyTable table = ClearAir::MixSkyTable(kAlpine, elevation);
        const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
        const std::vector<glm::vec3> directions = AllRound(8192);
        glm::vec3 level(0.0f);
        glm::vec3 mean(0.0f);
        for (const glm::vec3& direction : directions)
        {
            const glm::vec3 light = ClearAir::SkyRadiance(table, direction, sun);
            level += light * std::max(direction.y, 0.0f);
            mean += light;
        }
        level *= 4.0f * glm::pi<f32>() / static_cast<f32>(directions.size());
        mean /= static_cast<f32>(directions.size());
        for (glm::length_t c = 0; c < 3; ++c)
        {
            EXPECT_NEAR(table.LevelLight[c], level[c], 0.03f * level[c]) << "channel " << c;
            EXPECT_NEAR(table.MeanLight[c], mean[c], 0.03f * mean[c]) << "channel " << c;
        }
    }

    TEST(ClearAir, TheNoonSkyIsDeepBlueOverheadAndBrightAtTheHorizon)
    {
        const f32 elevation = glm::radians(30.0f);
        const ClearAir::SkyTable table = ClearAir::MixSkyTable(kAlpine, elevation);
        const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
        const glm::vec3 zenith = ClearAir::SkyRadiance(table, { 0.0f, 1.0f, 0.0f }, sun);
        EXPECT_GT(zenith.b, 3.5f * zenith.r) << "Preetham's sky had no deep blue";
        EXPECT_GT(zenith.b, 1.8f * zenith.g);
        EXPECT_GT(zenith.g, 1.5f * zenith.r) << "blue, not violet";

        for (const f32 turn : { 45.0f, 90.0f, 135.0f, 180.0f })
        {
            const glm::vec3 low = ClearAir::SkyRadiance(table, Toward(4.0f, turn), sun);
            EXPECT_GT(Luma(low), 3.0f * Luma(zenith)) << "the horizon at " << turn << " degrees from the sun";
            EXPECT_GE(low.b, low.g) << "no pink edge at noon, " << turn;
            EXPECT_GE(low.g, low.r) << "no pink edge at noon, " << turn;
        }
        // Darker and bluer high on the mountain.
        ClearAir::Air summit = kAlpine;
        summit.HeightKm = 3.5f;
        const glm::vec3 high = ClearAir::SkyRadiance(ClearAir::MixSkyTable(summit, elevation), { 0.0f, 1.0f, 0.0f }, sun);
        EXPECT_LT(Luma(high), 0.85f * Luma(zenith));
        EXPECT_GT(high.b / high.r, zenith.b / zenith.r);
    }

    TEST(ClearAir, TheEveningGlowsTowardTheSunAndStaysBlueOverhead)
    {
        const f32 elevation = glm::radians(2.0f);
        const ClearAir::SkyTable table = ClearAir::MixSkyTable(kAlpine, elevation);
        const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
        const glm::vec3 toward = ClearAir::SkyRadiance(table, Toward(4.0f, 0.0f), sun);
        const glm::vec3 away = ClearAir::SkyRadiance(table, Toward(4.0f, 180.0f), sun);
        const glm::vec3 zenith = ClearAir::SkyRadiance(table, { 0.0f, 1.0f, 0.0f }, sun);
        EXPECT_GT(toward.r, 2.0f * toward.g);
        EXPECT_GT(toward.g, 2.0f * toward.b);
        EXPECT_GT(Luma(toward), 5.0f * Luma(away));
        EXPECT_GT(zenith.b, 1.5f * zenith.r);
    }

    TEST(ClearAir, NoDirectionIsEverNegativeOrNotANumber)
    {
        const std::vector<glm::vec3> directions = AllRound(200);
        for (const f32 haze : { 0.0f, 30.5f, 256.0f })
            for (const f32 height : { 0.0f, 0.03f, 12.0f })
                for (const f32 degrees : { -90.0f, -12.0f, -7.7f, 0.2f, 90.0f })
                {
                    const ClearAir::Air air{ .Haze = haze, .HeightKm = height, .GroundBrightness = 0.5f };
                    const f32 elevation = glm::radians(degrees);
                    const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, elevation);
                    const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
                    for (const glm::vec3& direction : directions)
                    {
                        const glm::vec3 light = ClearAir::SkyRadiance(table, direction, sun);
                        ASSERT_TRUE(std::isfinite(light.r) && std::isfinite(light.g) && std::isfinite(light.b))
                            << "haze " << haze << ", " << height << " km, sun " << degrees << ", up " << direction.y;
                        ASSERT_GE(std::min({ light.r, light.g, light.b }), 0.0f)
                            << "haze " << haze << ", " << height << " km, sun " << degrees << ", up " << direction.y;
                    }
                }

        // Values from outside end up in range.
        const f32 nan = std::numeric_limits<f32>::quiet_NaN();
        const ClearAir::Air sane = ClearAir::Sanitize({ .Haze = nan, .HeightKm = std::numeric_limits<f32>::infinity(), .GroundBrightness = -4.0f });
        EXPECT_TRUE(std::isfinite(sane.Haze) && std::isfinite(sane.HeightKm));
        EXPECT_FLOAT_EQ(sane.GroundBrightness, 0.0f);
        EXPECT_FLOAT_EQ(Luma(ClearAir::MixSkyTable(sane, nan).MeanLight), 0.0f);
    }

    TEST(ClearAir, TheGroundNeverGetsMoreThanTheSunSends)
    {
        for (const f32 haze : { 5.0f, 30.0f, 120.0f })
            for (const f32 degrees : { 10.0f, 30.0f, 60.0f, 90.0f })
            {
                // Black ground: nothing comes back up to be scattered down again.
                const ClearAir::Air air{ .Haze = haze, .HeightKm = 0.0f, .GroundBrightness = 0.0f };
                const f32 elevation = glm::radians(degrees);
                const glm::vec3 lands = ClearAir::Sunlight(air, elevation) * std::sin(elevation) + ClearAir::MixSkyTable(air, elevation).LevelLight;
                const glm::vec3 sent = glm::vec3(0.88f, 1.01f, 1.12f) * std::sin(elevation);
                EXPECT_LT(lands.r, sent.r) << "haze " << haze << ", sun " << degrees;
                EXPECT_LT(lands.g, sent.g) << "haze " << haze << ", sun " << degrees;
                EXPECT_LT(lands.b, sent.b) << "haze " << haze << ", sun " << degrees;
                EXPECT_GT(Luma(lands), 0.15f * Luma(sent)) << "haze " << haze << ", sun " << degrees;
            }
    }

    // ---------- The table ----------

    TEST(ClearAir, TheTableMatchesTheLightAddedUpAlongTheRay)
    {
        // Between the steps of haze, height and sun height, not on them.
        struct Case
        {
            ClearAir::Air Air;
            f32 Degrees;
            f32 Middle; // half of the directions are closer than this
            f32 Nearly; // and 95 % closer than this
        };
        const std::vector<glm::vec3> directions = AllRound(600);
        for (const Case& c : { Case{ { .Haze = 27.0f, .HeightKm = 1.23f, .GroundBrightness = 0.4f }, 33.3f, 0.02f, 0.03f },
                               Case{ { .Haze = 27.0f, .HeightKm = 1.23f, .GroundBrightness = 0.4f }, 7.1f, 0.03f, 0.05f },
                               Case{ { .Haze = 12.0f, .HeightKm = 2.7f, .GroundBrightness = 0.7f }, 2.7f, 0.03f, 0.08f } })
        {
            const f32 elevation = glm::radians(c.Degrees);
            const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
            const ClearAir::SkyTable table = ClearAir::MixSkyTable(c.Air, elevation);
            // A dark corner is measured against a tenth of the sky's mean.
            const f32 floor = 0.1f * Luma(table.MeanLight);
            std::vector<f32> off;
            // The reference builds its own table of the even glow for every call: a few
            // directions, taken from all over the sphere.
            for (sizet i = 0; i < directions.size(); i += 13)
            {
                const glm::vec3 reference = ClearAir::SkyRadianceAlongRay(c.Air, directions[i], sun, 200);
                const glm::vec3 apart = glm::abs(ClearAir::SkyRadiance(table, directions[i], sun) - reference);
                off.push_back(std::max({ apart.r, apart.g, apart.b }) / std::max(Luma(reference), floor));
            }
            std::ranges::sort(off);
            EXPECT_LT(off[off.size() / 2], c.Middle) << "sun at " << c.Degrees;
            EXPECT_LT(off[off.size() * 95 / 100], c.Nearly) << "sun at " << c.Degrees;
        }
    }

    TEST(ClearAir, NothingJumpsWhileTheSunTheHazeOrTheViewerMoves)
    {
        // Small moves across the tables' steps. Each may change the light by its share
        // of the way; a step in the table would change it all at once.
        const std::array probes{ Toward(90.0f, 0.0f), Toward(4.0f, 5.0f), Toward(4.0f, 90.0f), Toward(30.0f, 180.0f), Toward(-20.0f, 60.0f) };
        const auto sweep = [&probes](u32 count, f32 allowed, const char* what, auto&& at)
        {
            std::array<glm::vec3, 5> before{};
            for (u32 i = 0; i <= count; ++i)
            {
                const auto [air, elevation] = at(static_cast<f32>(i) / static_cast<f32>(count));
                const ClearAir::SkyTable table = ClearAir::MixSkyTable(air, elevation);
                const glm::vec3 sun(std::cos(elevation), std::sin(elevation), 0.0f);
                for (sizet p = 0; p < probes.size(); ++p)
                {
                    const glm::vec3 light = ClearAir::SkyRadiance(table, probes[p], sun);
                    if (i > 0)
                    {
                        const f32 mean = std::max(0.5f * Luma(light + before[p]), 1.0e-5f);
                        EXPECT_LT(std::abs(Luma(light) - Luma(before[p])) / mean, allowed) << what << ", step " << i << ", probe " << p;
                    }
                    before[p] = light;
                }
            }
        };
        // 0.02 degrees of sun a step: the light halves in about two degrees at dusk.
        sweep(400, 0.05f, "sun", [](f32 t)
              { return std::pair{ kAlpine, glm::radians(6.0f - 8.0f * t) }; });
        sweep(400, 0.02f, "haze", [](f32 t)
              {
                  ClearAir::Air air = kAlpine;
                  air.Haze = 10.0f + 60.0f * t;
                  return std::pair{ air, glm::radians(30.0f) }; });
        sweep(400, 0.02f, "height", [](f32 t)
              {
                  ClearAir::Air air = kAlpine;
                  air.HeightKm = 0.6f + 3.0f * t;
                  return std::pair{ air, glm::radians(30.0f) }; });
    }

    TEST(ClearAir, AMovingSunBuildsEachSliceOnce)
    {
        const ClearAir::Air air{ .Haze = 41.0f, .HeightKm = 0.7f, .GroundBrightness = 0.3f };
        for (f32 degrees = 10.0f; degrees <= 12.0f; degrees += 0.1f)
            (void)ClearAir::MixSkyTable(air, glm::radians(degrees));
        const u64 built = ClearAir::GetSliceBuildCount();
        for (f32 degrees = 10.0f; degrees <= 12.0f; degrees += 0.05f)
            (void)ClearAir::MixSkyTable(air, glm::radians(degrees));
        EXPECT_EQ(ClearAir::GetSliceBuildCount(), built) << "a second pass over the same evening computes nothing";
    }
} // namespace OloEngine::Tests
