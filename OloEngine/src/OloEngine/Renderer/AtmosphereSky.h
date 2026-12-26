#pragma once

#include "OloEngine/Atmosphere/ClearAir.h"
#include "OloEngine/Atmosphere/SkyRepaint.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"

#include <glm/glm.hpp>

#include <array>

namespace OloEngine
{
    class EnvironmentMap;
    struct IBLConfiguration;

    // Inputs of the sky's cube map: the day computed from the air (ClearAir, issue
    // #2190), the stars and the moon (issue #633), the cross-fade between them
    // through twilight, and what clouds do to both. One bake gives the picture and
    // the IBL set, so ambient light, SSR and water reflections follow it.
    //
    // A ProceduralSkyComponent without a clock is the same sky with its own sun and
    // no night. TimeOfDaySky decides when a cube map is painted.
    struct AtmosphereSkyParameters
    {
        // Day.
        glm::vec3 SunDirection = glm::vec3(0.0f, 1.0f, 0.0f); // toward the sun (unit); below the horizon too
        ClearAir::Air Air;
        f32 SunStrength = 3.0f;  // the sun's light above the air, in the units of a directional light's intensity
        f32 SunDiskLight = 1.0f; // multiplier on the drawn disc's brightness
        f32 SunDiskSize = 1.0f;  // multiplier on the disc's angular radius (0.27 degrees)
        bool ShowSunDisk = true;

        // Night.
        glm::vec3 MoonDirection = glm::vec3(0.0f, -1.0f, 0.0f); // toward the moon (unit)
        f32 MoonDiskSize = 1.0f;                                // multiplier on the nominal lunar angular radius
        f32 MoonIlluminatedFraction = 0.5f;                     // [0,1] synodic illumination
        f32 MoonIntensity = 1.0f;                               // moon disk / glow brightness
        f32 StarIntensity = 1.0f;
        f32 NightBlendFactor = 0.0f;    // 0 = day, 1 = night (Ephemeris::NightBlend)
        f32 NightBrightness = 0.35f;    // scales the whole night layer (component m_SkyExposureNight)
        f32 StarRotationRadians = 0.0f; // sidereal-ish dome rotation (from time of day)

        // The share of the sun the weather's clouds keep from the ground
        // (WeatherPreset::SunDimming). The same share of the blue sky goes behind
        // them, and the light they let through comes from everywhere instead.
        f32 CloudCover = 0.0f;
        // A pattern of single clouds, for reflections and ambient light when no
        // cloudscape is reflected (CloudscapeComponent::m_AffectIBL). 0 = none.
        f32 CloudCoverage = 0.0f;
        f32 CloudWetness = 0.0f; // darkens both
    };

    // std140 block AtmosphereSky.glsl reads at UBO_ATMOSPHERE_SKY. Every
    // brightness in it is final: the sun's strength is multiplied in.
    struct AtmosphereSkyUBO
    {
        glm::vec4 SunDirection;  // xyz = toward the sun (unit), w = cos(angular radius the disc is drawn with)
        glm::vec4 SunDisk;       // rgb = radiance at the disc's centre (0 = not drawn), w = the horizon's height (radians, <= 0)
        glm::vec4 CloudCover;    // rgb = radiance of a closed cover overhead, w = share of the sky behind it
        glm::vec4 CloudTint;     // rgb = radiance of a cloud of the pattern, w = the ground's radiance under a closed cover over the cover's overhead
        glm::vec4 MeanLight;     // rgb = the sky's radiance averaged over all directions, day and night (for the processor; the shader skips it),
                                 // w = brightness of the moon's disc at its centre, still to be scaled by the night's
        glm::vec4 MoonDirection; // xyz = toward moon (unit), w = cos(angular radius the disk is drawn with)
        glm::vec4 NightParams;   // x = night blend, y = star intensity, z = moon intensity, w = night brightness
        glm::vec4 NightParams2;  // x = star rotation (rad), y = moon illuminated fraction,
                                 // z = cloud coverage, w = a closed cover at the horizon over overhead
        std::array<glm::vec4, ClearAir::SkyTable::kTexels> SkyAir;
        std::array<glm::vec4, ClearAir::SkyTable::kTexels> SkyHaze;
        std::array<glm::vec4, ClearAir::SkyTable::kTexels> SkyEven;
    };
    static_assert(sizeof(AtmosphereSkyUBO) == (8 + 3 * ClearAir::SkyTable::kTexels) * 16,
                  "AtmosphereSkyUBO must match AtmosphereSkyData in AtmosphereSky.glsl");
    static_assert(sizeof(AtmosphereSkyUBO) <= 16384, "a uniform block is guaranteed 16 KiB");

    class AtmosphereSky
    {
      public:
        // Pure math: mixes the day's table and sanitizes the night's lanes.
        // `resolution` is the cube map's face size, which decides how large a disc
        // is drawn (DrawnDiskRadius).
        [[nodiscard]] static AtmosphereSkyUBO ComputeUBO(const AtmosphereSkyParameters& params, u32 resolution);

        // Bake into a fresh cube map and IBL set. The disk cache stays off whatever
        // the configuration says: a generated cube map has no name to key it by.
        [[nodiscard]] static Ref<EnvironmentMap> Generate(const AtmosphereSkyParameters& params,
                                                          u32 resolution = 256);
        [[nodiscard]] static Ref<EnvironmentMap> Generate(const AtmosphereSkyParameters& params,
                                                          u32 resolution, const IBLConfiguration& iblConfig);

        // FNV-1a over every parameter and the resolution.
        [[nodiscard]] static u64 HashParameters(const AtmosphereSkyParameters& params, u32 resolution);

        // CPU mirror of the shader for headless tests (structurally identical, not
        // bit-exact; the star lattice is bit-exact).
        [[nodiscard]] static glm::vec3 EvaluateAtDirection(const AtmosphereSkyUBO& ubo,
                                                           const glm::vec3& viewDir);

        // The day's sky behind its cloud cover, without the sun's disc.
        // The land begins at the horizon and takes over within three degrees below it:
        // a scene's own ground or sea ends short of the horizon, and a hard edge there
        // would draw a line along it.
        static constexpr f32 kLandFadesIn = 0.0523599f; // radians
        [[nodiscard]] static glm::vec3 DaylightAtDirection(const AtmosphereSkyUBO& ubo, const glm::vec3& viewDir);

        // The light fog and distant haze take on: the sky four degrees up, at the
        // same angle to the sun as the line of sight, so that a mountain far away
        // ends in the colour of the sky behind it. Step i stands for the angle
        // pi * (i / (kFogLightSteps - 1))^2. Read by fogColorToward() in FogCommon.glsl.
        static constexpr u32 kFogLightSteps = 16;
        [[nodiscard]] static std::array<glm::vec3, kFogLightSteps> FogLight(const AtmosphereSkyUBO& ubo);

        // What the underside of a closed cloud deck shines with: rgb overhead (CoverAtHorizon of it
        // at the horizon), w = how far the clouds are such a deck, 0 in a sky with single clouds. Read by PostProcess_Cloudscape.glsl, so that the clouds one sees and the light
        // on the ground under them are one.
        [[nodiscard]] static glm::vec4 ClosedCover(const AtmosphereSkyUBO& ubo);
        [[nodiscard]] static f32 CoverAtHorizon(const AtmosphereSkyUBO& ubo)
        {
            return glm::mix(ubo.NightParams2.w, 1.0f, ubo.NightParams.x);
        }

        // What of a sky is compared to tell whether its picture still stands (SkyRepaint.h).
        [[nodiscard]] static SkyLook LookOf(const AtmosphereSkyUBO& ubo);

        // The share of its light the sun has now at the ground, 0 to 1, for the
        // authored glow of the sun in fog: 1 for a high sun of `authoredStrength` in
        // clear air, 0 for a sun that has set, is behind a closed cover or gives nothing.
        [[nodiscard]] static f32 SunShare(const AtmosphereSkyParameters& params, f32 authoredStrength);

        // The angular radius a disc of `radians` is drawn with in a cube map of
        // `resolution` texels a side: two texels at least. A texel is painted with
        // the light at its centre, so the light of a smaller disc would come and go as
        // it crosses the grid: at 1.5 texels by up to 14 %, at 0.75 by more than half.
        // At two it stays within 4 %.
        [[nodiscard]] static f32 DrawnDiskRadius(f32 radians, u32 resolution);
        // The share of its brightness a disc is drawn with, so that a wider one sheds
        // no more light. One smaller than three quarters of a texel counts as that
        // large: it would vanish in a coarse picture otherwise.
        [[nodiscard]] static f32 DrawnDiskBrightness(f32 radians, u32 resolution);

        // The sun's apparent half-angle; the moon's is almost exactly the same
        // (total eclipses exist).
        static constexpr f32 NominalDiskRadius = ClearAir::kSunRadiusRadians;
    };
} // namespace OloEngine
