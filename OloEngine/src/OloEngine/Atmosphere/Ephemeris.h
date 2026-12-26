#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

namespace OloEngine
{
    // Inputs for the simplified sun/moon ephemeris (issue #633, Pillar B).
    //
    // Accuracy target: plausible, deterministic, headless-unit-tested motion —
    // NOT an almanac. The sun follows the standard declination/hour-angle
    // spherical model (good to ~1°); the moon is an approximation that gets
    // the gameplay-visible behaviour right (full moon rises near sunset and
    // rides the opposite season's arc; new moon hugs the sun) without a true
    // lunar orbital solution.
    struct EphemerisInputs
    {
        f32 TimeOfDayHours = 12.0f;    // [0,24) local solar time
        i32 DayOfYear = 172;           // [1,365]
        f32 LatitudeDegrees = 48.0f;   // [-90,90]
        f32 NorthOffsetDegrees = 0.0f; // rotates the frame about +Y (0 = north along +Z)
        f32 MoonPhase = 0.5f;          // synodic fraction: 0 = new, 0.5 = full, 1 = new
        bool MirrorAzimuth = false;    // reflect east/west before rotating north
    };

    // World-space convention: +Y is up; azimuth is measured from +Z (north)
    // toward +X (east) — the same mapping the MCP sun tools used. Directions
    // point FROM the world TOWARD the body (a "toward sun" vector, i.e. the
    // negation of the light's travel direction).
    struct SunMoonState
    {
        glm::vec3 SunDirection = glm::vec3(0.0f, 1.0f, 0.0f);
        glm::vec3 MoonDirection = glm::vec3(0.0f, -1.0f, 0.0f);
        f32 SunElevationRadians = 0.0f;
        f32 SunAzimuthRadians = 0.0f;
        f32 MoonElevationRadians = 0.0f;
        f32 MoonAzimuthRadians = 0.0f;
        f32 MoonIlluminatedFraction = 0.0f; // [0,1] from the synodic phase
    };

    // Pure math — no GPU, no Scene. Pinned by EphemerisMathTest.cpp the same
    // way ClearAirTest pins the light of the day.
    class Ephemeris
    {
      public:
        // Full state for one instant. Sanitizes non-finite inputs to defaults
        // and wraps/clamps ranges defensively (YAML/scripts are untrusted).
        [[nodiscard]] static SunMoonState ComputeSunMoon(const EphemerisInputs& inputs);

        // Solar declination in radians for a day of year (Cooper 1969):
        // delta = -23.44 deg * cos(2*pi * (N + 10) / 365).
        [[nodiscard]] static f32 SolarDeclination(i32 dayOfYear);

        // Elevation (output.x) and azimuth (output.y), both radians, of a body
        // with the given declination at the given local hour angle
        // (hourAngle = 0 at local solar noon, +15 deg/hour after) seen from
        // latitudeRadians. Azimuth from +Z (north) toward +X (east).
        [[nodiscard]] static glm::vec2 ElevationAzimuth(f32 declinationRadians,
                                                        f32 latitudeRadians,
                                                        f32 hourAngleRadians);

        // Unit "toward body" world vector from elevation/azimuth (+ the
        // authored north-offset yaw about +Y).
        [[nodiscard]] static glm::vec3 DirectionFromElevationAzimuth(f32 elevationRadians,
                                                                     f32 azimuthRadians,
                                                                     f32 northOffsetRadians);

        // ── Lighting-drive curves (day → golden hour → twilight → night) ──
        // All pure functions of sun elevation so the whole light curve is
        // unit-testable without a scene.

        // How much the eye opens for a low sun: a factor on ALL light the sun
        // gives (directional light, sky, fog, clouds; ClearAir), so the parts
        // keep their proportions. 1 with the sun above 25 degrees. Below, the
        // light falls by a factor of several thousand until the stars are out;
        // the factor takes back the 0.4th power of that, which leaves an evening
        // that darkens steadily and meets the night at the night's own level.
        [[nodiscard]] static f32 EyeAdaptation(f32 sunElevationRadians);

        // 0 = full day, 1 = full night; smooth through civil twilight
        // (fades over sun elevation +2 deg → -10 deg). Drives the day↔night
        // sky cross-fade and the sun↔moon light swap.
        [[nodiscard]] static f32 NightBlend(f32 sunElevationRadians);

        // 0 with the sun well up, 1 with it low or down: morning and evening air is
        // calmer, moister and thicker than noon's. FogSettings::LowSunDensity says by how much.
        static constexpr f32 kHighSunDegrees = 25.0f;
        static constexpr f32 kLowSunDegrees = 4.0f;
        [[nodiscard]] static f32 LowSunShare(f32 sunElevationRadians);

        // Cool moonlight tint (constant; the moon doesn't redden much in-game).
        [[nodiscard]] static glm::vec3 MoonColor();

        // [0,1] factor on the authored moon max intensity: illuminated
        // fraction x horizon ramp of the moon's own elevation.
        [[nodiscard]] static f32 MoonIntensityFactor(f32 moonElevationRadians,
                                                     f32 illuminatedFraction);
    };
} // namespace OloEngine
