#pragma once

#include "OloEngine/Core/Base.h"

#include <glm/glm.hpp>

#include <array>

namespace OloEngine::ClearAir
{
    // The light of a clear day, computed from the air (issue #2190).
    //
    // Air and haze scatter the sunlight once along the line of sight; air, haze
    // and ozone dim it on the way. What is scattered more often is one even glow
    // for each height of the sun (Hillaire, "A Scalable and Production Ready Sky
    // and Atmosphere Rendering Technique", EGSR 2020). Everything that shines by
    // day reads this one model, for a sun of strength 1 above the air: the
    // directional light, the sky's cube map, the fog and the clouds. They fit
    // together because nothing else says how bright any of them is.
    //
    // Lengths are kilometres. Colours are linear RGB, white-balanced for a camera
    // set to 5500 K, so that snow in the noon sun is white.
    // Guide: docs/guides/clear-air-sky.md. Pinned by ClearAirTest.

    inline constexpr f32 kGroundRadiusKm = 6360.0f;
    inline constexpr f32 kAirTopKm = 100.0f;
    // Half of the angle the sun's disc covers.
    inline constexpr f32 kSunRadiusRadians = 0.00465f;

    // What the light passes through, and where it is seen from.
    struct Air
    {
        f32 Haze = 30.5f;            // see HazeFromTurbidity
        f32 HeightKm = 0.0f;         // the viewer's, above the sea
        f32 GroundBrightness = 0.3f; // the share of its light the land throws back: 0.2 meadow, 0.6 and more with snow
    };

    // Turbidity is how many times as much a column of air at the sea scatters as
    // the air in it would alone: 1 = no haze at all, 2.2 = a clear winter day in
    // the Alps, 2.5 = a clear day, 6 = hazy, 10 = thick haze.
    [[nodiscard]] f32 HazeFromTurbidity(f32 turbidity);

    // Finite, inside the ranges the tables cover.
    [[nodiscard]] Air Sanitize(const Air& air);

    // How far below level the horizon lies, as a negative angle.
    [[nodiscard]] f32 HorizonRadians(f32 heightKm);

    // The sunlight that arrives at the viewer, as an irradiance on a surface that
    // faces the sun. It fades while the disc sets.
    [[nodiscard]] glm::vec3 Sunlight(const Air& air, f32 sunElevationRadians);

    // The sky all round for one sun, small enough for a uniform block. A row is a
    // height above or below the horizon, finest at the horizon; a turn is an angle
    // to the sun's compass direction. The strong dependence on the angle to the
    // sun itself is not in the table: SkyRadiance multiplies it in.
    struct SkyTable
    {
        static constexpr u32 kSkyRows = 32;
        static constexpr u32 kGroundRows = 16;
        static constexpr u32 kTurns = 6;
        static constexpr u32 kTexels = (kSkyRows + kGroundRows) * kTurns;

        std::array<glm::vec4, kTexels> Air{};  // rgb = scattered once by air, w = 0
        std::array<glm::vec4, kTexels> Haze{}; // rgb = scattered once by haze, w = 0
        std::array<glm::vec4, kTexels> Even{}; // rgb = the even glow and the lit ground, w = 0

        f32 Horizon = 0.0f;                     // HorizonRadians
        glm::vec3 LevelLight = glm::vec3(0.0f); // what the sky alone sheds on open level ground (irradiance)
        glm::vec3 MeanLight = glm::vec3(0.0f);  // the radiance averaged over all directions, the ground's included
    };

    // Mixed from slices that are computed once for each step of haze, height and
    // sun height and kept, so a moving sun, a change of weather and a climbing
    // viewer all change it continuously. A new slice costs about a millisecond of
    // processor time, spread over the workers. Thread-safe.
    [[nodiscard]] SkyTable MixSkyTable(const Air& air, f32 sunElevationRadians);

    // The light that comes from a direction. Mirrors clearAirSky() in
    // AtmosphereSky.glsl. Both directions are unit vectors.
    [[nodiscard]] glm::vec3 SkyRadiance(const SkyTable& table, const glm::vec3& direction, const glm::vec3& towardSun);
    // The same from the three arrays on their own, as the uniform block holds them.
    [[nodiscard]] glm::vec3 SkyRadiance(const std::array<glm::vec4, SkyTable::kTexels>& air, const std::array<glm::vec4, SkyTable::kTexels>& haze,
                                        const std::array<glm::vec4, SkyTable::kTexels>& even, f32 horizon,
                                        const glm::vec3& direction, const glm::vec3& towardSun);

    // The same light added up along the line of sight, without the table: what the
    // table is measured against.
    [[nodiscard]] glm::vec3 SkyRadianceAlongRay(const Air& air, const glm::vec3& direction, const glm::vec3& towardSun, u32 steps);

    // Slices computed since the start of the process (diagnostics and tests).
    [[nodiscard]] u64 GetSliceBuildCount();
} // namespace OloEngine::ClearAir
