// OLO_TEST_LAYER: L1
// =============================================================================
// EphemerisMathTest.cpp
//
// Pins the simplified sun/moon ephemeris (OloEngine/Atmosphere/Ephemeris.{h,cpp})
// that drives the time-of-day system (issue #633, Pillar B). Pure CPU math —
// no GPU context — mirroring how ClearAirTest pins the light these directions
// ultimately feed.
//
// What gets pinned:
//   - Solar declination hits the solstice/equinox reference values (Cooper's
//     formula, ±0.6 deg — the formula itself is a ~1 deg approximation).
//   - Noon elevation = 90 - |latitude - declination| at the equinox.
//   - Elevation is monotonic through the morning; azimuth walks east → south
//     → west in the northern hemisphere (and faces north in the southern).
//   - Polar summer produces a midnight sun; mid-latitude midnight is night.
//   - The full moon opposes the sun (up at midnight, down at noon); the
//     synodic illumination curve is 0 at new, 1 at full.
//   - The night blend is bounded and monotonic, and the eye's adaptation to a
//     low sun is the power of the lost light it says it is.
//   - Adversarial inputs (NaN/inf/huge) are sanitized to finite unit vectors.
// =============================================================================

#include "OloEnginePCH.h"

#include <gtest/gtest.h>

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Atmosphere/Ephemeris.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <cmath>
#include <limits>

namespace OloEngine::Tests
{
    namespace
    {
        constexpr f32 kDegToRad = glm::pi<f32>() / 180.0f;
        constexpr f32 kRadToDeg = 180.0f / glm::pi<f32>();

        EphemerisInputs MidLatitudeNoon()
        {
            EphemerisInputs in;
            in.TimeOfDayHours = 12.0f;
            in.DayOfYear = 80; // ~March equinox
            in.LatitudeDegrees = 48.0f;
            in.NorthOffsetDegrees = 0.0f;
            in.MoonPhase = 0.5f;
            return in;
        }

        void ExpectUnitFinite(const glm::vec3& v)
        {
            EXPECT_TRUE(std::isfinite(v.x));
            EXPECT_TRUE(std::isfinite(v.y));
            EXPECT_TRUE(std::isfinite(v.z));
            EXPECT_NEAR(glm::length(v), 1.0f, 1e-4f);
        }
    } // namespace

    // ---------- Solar declination (Cooper 1969) ----------

    TEST(EphemerisMath, DeclinationHitsSolsticesAndEquinox)
    {
        // June solstice (~day 172): +23.44 deg. December (~day 355): -23.44.
        // March equinox (~day 80): ~0. Formula accuracy ~1 deg → 0.6 deg
        // tolerance at the extremes, 1 deg at the zero crossing.
        EXPECT_NEAR(Ephemeris::SolarDeclination(172) * kRadToDeg, 23.44f, 0.6f);
        EXPECT_NEAR(Ephemeris::SolarDeclination(355) * kRadToDeg, -23.44f, 0.6f);
        EXPECT_NEAR(Ephemeris::SolarDeclination(80) * kRadToDeg, 0.0f, 1.0f);
    }

    TEST(EphemerisMath, DeclinationWrapsDayOfYear)
    {
        EXPECT_FLOAT_EQ(Ephemeris::SolarDeclination(1), Ephemeris::SolarDeclination(366));
        EXPECT_FLOAT_EQ(Ephemeris::SolarDeclination(365), Ephemeris::SolarDeclination(0));
    }

    // ---------- Solar position ----------

    TEST(EphemerisMath, NoonElevationMatchesLatitudeAtEquinox)
    {
        // At the equinox, noon elevation = 90 - latitude.
        const auto state = Ephemeris::ComputeSunMoon(MidLatitudeNoon());
        EXPECT_NEAR(state.SunElevationRadians * kRadToDeg, 90.0f - 48.0f, 1.5f);
        ExpectUnitFinite(state.SunDirection);
    }

    TEST(EphemerisMath, NoonSunIsDueSouthInNorthernHemisphere)
    {
        const auto state = Ephemeris::ComputeSunMoon(MidLatitudeNoon());
        // Azimuth convention: 0 = +Z (north), pi = south. Direction z < 0.
        EXPECT_NEAR(std::abs(state.SunAzimuthRadians), glm::pi<f32>(), 0.05f);
        EXPECT_LT(state.SunDirection.z, 0.0f);
        EXPECT_NEAR(state.SunDirection.x, 0.0f, 0.05f);
    }

    TEST(EphemerisMath, NoonSunIsDueNorthInSouthernHemisphere)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.LatitudeDegrees = -48.0f;
        const auto state = Ephemeris::ComputeSunMoon(in);
        EXPECT_NEAR(state.SunAzimuthRadians, 0.0f, 0.05f);
        EXPECT_GT(state.SunDirection.z, 0.0f);
    }

    TEST(EphemerisMath, ElevationIsMonotonicThroughTheMorning)
    {
        EphemerisInputs in = MidLatitudeNoon();
        f32 prev = -std::numeric_limits<f32>::infinity();
        for (f32 hour = 6.0f; hour <= 12.0f; hour += 0.5f)
        {
            in.TimeOfDayHours = hour;
            const auto state = Ephemeris::ComputeSunMoon(in);
            EXPECT_GT(state.SunElevationRadians, prev)
                << "elevation must rise through the morning (hour " << hour << ")";
            prev = state.SunElevationRadians;
        }
    }

    TEST(EphemerisMath, MorningSunEastAfternoonSunWest)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.TimeOfDayHours = 9.0f;
        const auto morning = Ephemeris::ComputeSunMoon(in);
        EXPECT_GT(morning.SunDirection.x, 0.0f) << "9am sun must be east (+X)";

        in.TimeOfDayHours = 15.0f;
        const auto afternoon = Ephemeris::ComputeSunMoon(in);
        EXPECT_LT(afternoon.SunDirection.x, 0.0f) << "3pm sun must be west (-X)";
    }

    TEST(EphemerisMath, MidnightIsNightAtMidLatitudeButMidnightSunAtThePole)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.TimeOfDayHours = 0.0f;
        in.DayOfYear = 172;
        EXPECT_LT(Ephemeris::ComputeSunMoon(in).SunElevationRadians, 0.0f);

        in.LatitudeDegrees = 80.0f; // inside the arctic circle at the solstice
        EXPECT_GT(Ephemeris::ComputeSunMoon(in).SunElevationRadians, 0.0f)
            << "polar summer must produce a midnight sun";
    }

    TEST(EphemerisMath, NorthOffsetRotatesAroundYOnly)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.TimeOfDayHours = 9.0f;
        const auto base = Ephemeris::ComputeSunMoon(in);

        in.NorthOffsetDegrees = 90.0f;
        const auto rotated = Ephemeris::ComputeSunMoon(in);

        // Elevation (y) unchanged; horizontal component rotated by 90 deg.
        EXPECT_NEAR(base.SunDirection.y, rotated.SunDirection.y, 1e-4f);
        // Rotating azimuth by +90 deg: x' = cos(el)sin(az+90) = cos(el)cos(az) = z,
        // z' = cos(el)cos(az+90) = -cos(el)sin(az) = -x.
        EXPECT_NEAR(rotated.SunDirection.x, base.SunDirection.z, 1e-3f);
        EXPECT_NEAR(rotated.SunDirection.z, -base.SunDirection.x, 1e-3f);
    }

    // ---------- Moon ----------

    TEST(EphemerisMath, ReflectedMapFrameKeepsEastPositiveWithNorthAlongNegativeZ)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.TimeOfDayHours = 9.0f;
        const SunMoonState engineFrame = Ephemeris::ComputeSunMoon(in);
        in.NorthOffsetDegrees = 180.0f;
        in.MirrorAzimuth = true;
        const SunMoonState mapFrame = Ephemeris::ComputeSunMoon(in);
        EXPECT_GT(mapFrame.SunDirection.x, 0.0f);
        EXPECT_NEAR(mapFrame.SunDirection.x, engineFrame.SunDirection.x, 1.0e-5f);
        EXPECT_NEAR(mapFrame.SunDirection.y, engineFrame.SunDirection.y, 1.0e-5f);
        EXPECT_NEAR(mapFrame.SunDirection.z, -engineFrame.SunDirection.z, 1.0e-5f);
        EXPECT_NEAR(mapFrame.MoonDirection.x, engineFrame.MoonDirection.x, 1.0e-5f);
        EXPECT_NEAR(mapFrame.MoonDirection.y, engineFrame.MoonDirection.y, 1.0e-5f);
        EXPECT_NEAR(mapFrame.MoonDirection.z, -engineFrame.MoonDirection.z, 1.0e-5f);

        in.TimeOfDayHours = 12.0f;
        EXPECT_GT(Ephemeris::ComputeSunMoon(in).SunDirection.z, 0.0f);
        in.TimeOfDayHours = 15.0f;
        EXPECT_LT(Ephemeris::ComputeSunMoon(in).SunDirection.x, 0.0f);
    }

    TEST(EphemerisMath, FullMoonOpposesTheSun)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.MoonPhase = 0.5f;

        // Noon, full moon: sun high, moon below the horizon.
        const auto noon = Ephemeris::ComputeSunMoon(in);
        EXPECT_GT(noon.SunElevationRadians, 0.0f);
        EXPECT_LT(noon.MoonElevationRadians, 0.0f);

        // Midnight, full moon: moon up, sun down.
        in.TimeOfDayHours = 0.0f;
        const auto midnight = Ephemeris::ComputeSunMoon(in);
        EXPECT_LT(midnight.SunElevationRadians, 0.0f);
        EXPECT_GT(midnight.MoonElevationRadians, 0.0f);
        ExpectUnitFinite(midnight.MoonDirection);
    }

    TEST(EphemerisMath, NewMoonRidesWithTheSun)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.MoonPhase = 0.0f;
        const auto state = Ephemeris::ComputeSunMoon(in);
        // Same hour angle and declination → same position as the sun.
        EXPECT_NEAR(state.MoonElevationRadians, state.SunElevationRadians, 0.02f);
        EXPECT_NEAR(glm::dot(state.MoonDirection, state.SunDirection), 1.0f, 1e-3f);
    }

    TEST(EphemerisMath, MoonIlluminationFollowsSynodicPhase)
    {
        EphemerisInputs in = MidLatitudeNoon();
        in.MoonPhase = 0.0f;
        EXPECT_NEAR(Ephemeris::ComputeSunMoon(in).MoonIlluminatedFraction, 0.0f, 1e-4f);
        in.MoonPhase = 0.5f;
        EXPECT_NEAR(Ephemeris::ComputeSunMoon(in).MoonIlluminatedFraction, 1.0f, 1e-4f);
        in.MoonPhase = 0.25f;
        EXPECT_NEAR(Ephemeris::ComputeSunMoon(in).MoonIlluminatedFraction, 0.5f, 1e-3f);
    }

    // ---------- Lighting-drive curves ----------

    // The factor is the 0.4th power of what the light loses below 25 degrees, for
    // clear air at 1500 m over snow. Computed here again from the air itself.
    TEST(EphemerisMath, TheEyeOpensByTheFourTenthsPowerOfTheLightLost)
    {
        const auto onLevelGround = [](f32 degrees)
        {
            const ClearAir::Air air{ .Haze = 20.4f, .HeightKm = 1.5f, .GroundBrightness = 0.6f };
            const f32 elevation = glm::radians(degrees);
            return glm::dot(ClearAir::Sunlight(air, elevation) * std::max(std::sin(elevation), 0.0f) + ClearAir::MixSkyTable(air, elevation).LevelLight,
                            glm::vec3(0.2126f, 0.7152f, 0.0722f));
        };
        const f32 reference = onLevelGround(25.0f);
        for (const f32 degrees : { 20.0f, 12.0f, 8.0f, 5.0f, 2.0f, 0.0f, -2.0f, -4.0f, -6.0f })
        {
            const f32 expected = std::pow(reference / onLevelGround(degrees), 0.4f);
            EXPECT_NEAR(Ephemeris::EyeAdaptation(glm::radians(degrees)), expected, 0.12f * expected) << degrees << " degrees";
        }
        EXPECT_FLOAT_EQ(Ephemeris::EyeAdaptation(glm::radians(40.0f)), 1.0f);
        EXPECT_FLOAT_EQ(Ephemeris::EyeAdaptation(glm::radians(-60.0f)), Ephemeris::EyeAdaptation(glm::radians(-8.0f)));
        EXPECT_FLOAT_EQ(Ephemeris::EyeAdaptation(std::numeric_limits<f32>::quiet_NaN()), 1.0f);

        // Evenings darken all the way down: the eye never outruns the light.
        f32 brighter = std::numeric_limits<f32>::max();
        for (f32 degrees = 30.0f; degrees >= -7.0f; degrees -= 0.25f)
        {
            const f32 seen = onLevelGround(degrees) * Ephemeris::EyeAdaptation(glm::radians(degrees));
            EXPECT_LT(seen, brighter) << degrees << " degrees";
            brighter = seen;
        }
    }

    // Issue #2173: the haze thickens as the sun sinks, and stays thick through the night.
    TEST(EphemerisMath, LowSunShareIsNoneAtNoonAndWholeFromDuskToDawn)
    {
        EXPECT_FLOAT_EQ(Ephemeris::LowSunShare(glm::radians(30.0f)), 0.0f);
        EXPECT_FLOAT_EQ(Ephemeris::LowSunShare(glm::radians(3.0f)), 1.0f);
        EXPECT_FLOAT_EQ(Ephemeris::LowSunShare(glm::radians(-40.0f)), 1.0f);
        f32 previous = 0.0f;
        for (f32 elevation = 30.0f; elevation >= -5.0f; elevation -= 1.0f)
        {
            const f32 share = Ephemeris::LowSunShare(glm::radians(elevation));
            EXPECT_GE(share, previous) << elevation << " deg";
            previous = share;
        }
        EXPECT_FLOAT_EQ(Ephemeris::LowSunShare(std::numeric_limits<f32>::quiet_NaN()), 0.0f);
    }

    TEST(EphemerisMath, NightBlendIsZeroByDayOneByNightAndMonotonic)
    {
        EXPECT_FLOAT_EQ(Ephemeris::NightBlend(30.0f * kDegToRad), 0.0f);
        EXPECT_FLOAT_EQ(Ephemeris::NightBlend(-20.0f * kDegToRad), 1.0f);
        f32 prev = 1.1f;
        for (f32 deg = -15.0f; deg <= 10.0f; deg += 1.0f)
        {
            const f32 blend = Ephemeris::NightBlend(deg * kDegToRad);
            EXPECT_LE(blend, prev + 1e-5f) << "night blend must fall as the sun rises";
            EXPECT_GE(blend, 0.0f);
            EXPECT_LE(blend, 1.0f);
            prev = blend;
        }
    }

    TEST(EphemerisMath, MoonIntensityScalesWithIlluminationAndElevation)
    {
        const f32 high = 30.0f * kDegToRad;
        EXPECT_FLOAT_EQ(Ephemeris::MoonIntensityFactor(high, 0.0f), 0.0f);
        EXPECT_GT(Ephemeris::MoonIntensityFactor(high, 1.0f), 0.9f);
        EXPECT_FLOAT_EQ(Ephemeris::MoonIntensityFactor(-10.0f * kDegToRad, 1.0f), 0.0f);
        EXPECT_LT(Ephemeris::MoonIntensityFactor(high, 0.3f),
                  Ephemeris::MoonIntensityFactor(high, 0.9f));
    }

    // ---------- Adversarial inputs ----------

    TEST(EphemerisMath, AdversarialInputsAreSanitized)
    {
        EphemerisInputs in;
        in.TimeOfDayHours = std::numeric_limits<f32>::quiet_NaN();
        in.DayOfYear = -12345;
        in.LatitudeDegrees = std::numeric_limits<f32>::infinity();
        in.NorthOffsetDegrees = -std::numeric_limits<f32>::infinity();
        in.MoonPhase = 1.0e30f;

        const auto state = Ephemeris::ComputeSunMoon(in);
        ExpectUnitFinite(state.SunDirection);
        ExpectUnitFinite(state.MoonDirection);
        EXPECT_TRUE(std::isfinite(state.SunElevationRadians));
        EXPECT_TRUE(std::isfinite(state.MoonElevationRadians));
        EXPECT_GE(state.MoonIlluminatedFraction, 0.0f);
        EXPECT_LE(state.MoonIlluminatedFraction, 1.0f);

        // Exact poles must not produce NaN azimuth.
        EphemerisInputs pole = MidLatitudeNoon();
        pole.LatitudeDegrees = 90.0f;
        ExpectUnitFinite(Ephemeris::ComputeSunMoon(pole).SunDirection);
        pole.LatitudeDegrees = -90.0f;
        ExpectUnitFinite(Ephemeris::ComputeSunMoon(pole).SunDirection);
    }
} // namespace OloEngine::Tests
