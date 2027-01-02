// =============================================================================
// SnowVeil.glsl: what heavy snow adds to the picture beyond its flakes (issue #2308).
//
// Haze that closes in with the distance, in banks that cross the land with the wind, and two sheets of blurred
// falling snow in the middle distance. PrecipitationVeil.h says how strong they are and
// how far they have moved; all zero, as in every other weather, leaves the fog as it is.
//
// Only for PostProcess_Fog.glsl, after FogCommon.glsl.
// =============================================================================

#ifndef SNOW_VEIL_GLSL
#define SNOW_VEIL_GLSL

// PrecipitationVeil::kPeriod, a power of two.
const int SNOW_VEIL_PERIOD = 256;

// PrecipitationVeil::kBankMetres, and how far from the eye a storm's haze begins to close in.
const float SNOW_BANK_METRES = 900.0;
const float SNOW_HAZE_CLEAR_METRES = 500.0;

// What a flake of a sheet hides at most, and how bright it is over the sky's light that the fog has.
const float SNOW_SHEET_OPACITY = 0.55;
const float SNOW_SHEET_LIGHT = 1.15;

uint snowVeilHash(ivec2 cell, uint seed)
{
    uvec2 at = uvec2(cell & ivec2(SNOW_VEIL_PERIOD - 1));
    uint h = at.x * 374761393u + at.y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h = (h ^ (h >> 16u)) * 2654435769u;
    return h ^ (h >> 15u);
}

// Three values in [0, 1) from one hash.
vec3 snowVeilRandom(ivec2 cell, uint seed)
{
    uint h = snowVeilHash(cell, seed);
    return vec3(float(h & 1023u), float((h >> 10u) & 1023u), float((h >> 20u) & 1023u)) / 1024.0;
}

// Smooth noise in [0, 1) that repeats every SNOW_VEIL_PERIOD cells.
float snowVeilNoise(vec2 at, uint seed)
{
    vec2 whole = floor(at);
    ivec2 cell = ivec2(whole);
    vec2 f = at - whole;
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(snowVeilRandom(cell, seed).x, snowVeilRandom(cell + ivec2(1, 0), seed).x, f.x),
               mix(snowVeilRandom(cell + ivec2(0, 1), seed).x, snowVeilRandom(cell + ivec2(1, 1), seed).x, f.x), f.y);
}

// How deep in a bank a place is, 0 to 1.
float snowBankAt(vec2 worldXZ)
{
    vec2 at = worldXZ / SNOW_BANK_METRES - u_FogSnowBanks.xy;
    return 0.7 * snowVeilNoise(at, 1u) + 0.3 * snowVeilNoise(at * 2.0, 2u);
}

// Along a line of sight: what blows near the eye and what blows before the thing that is seen.
float snowBankAlong(vec3 cameraPos, vec3 viewDir, float dist)
{
    float here = snowBankAt((cameraPos + viewDir * min(dist, 600.0)).xz);
    float there = snowBankAt((cameraPos + viewDir * min(dist, 3500.0)).xz);
    return smoothstep(0.38, 0.62, mix(here, there, 0.5));
}

// How thick a sheet is at `at`, in cells: at most one flake a cell, whole inside it, most of them small.
// `share` of the cells have one.
float snowFlakesAt(vec2 at, uint seed, float share)
{
    vec2 whole = floor(at);
    vec3 random = snowVeilRandom(ivec2(whole), seed);
    float size = fract(random.z * 16.0);
    // Blurred along its fall: `u_FogSnowBanks.z` from straight down, and the longer and thinner the more it is blown.
    vec2 along = vec2(sin(u_FogSnowBanks.z), -cos(u_FogSnowBanks.z));
    vec2 halves = mix(0.3, 1.0, size * size) * mix(vec2(0.30, 0.44), vec2(0.20, 0.48), min(1.5 * abs(u_FogSnowBanks.z), 1.0));
    vec2 reach = sqrt(halves.y * halves.y * along * along + halves.x * halves.x * along.yx * along.yx);
    vec2 from = at - whole - mix(reach, 1.0 - reach, random.xy);
    vec2 away = vec2(dot(from, vec2(-along.y, along.x)), dot(from, along)) / halves;
    return max(1.0 - dot(away, away), 0.0) * smoothstep(0.0, 0.15, share - random.z);
}

// `screen` in half heights of the picture from its middle, y along the rows of its texture, as u_FogSnowScroll has it. `fine`: the share of a grid of flakes half the size.
float snowSheet(vec2 screen, float distanceToSheet, vec2 moved, float share, uint seed, float fine)
{
    float cells = distanceToSheet / 1.5; // 1 / PrecipitationVeil::CellSize
    vec2 at = (screen - moved) * cells;
    float flakes = max(snowFlakesAt(at, seed, share), snowFlakesAt(at + 0.5, seed + 1u, share));
    if (fine > 0.0)
        flakes = max(flakes, 0.8 * snowFlakesAt(at * 2.0 + 0.25, seed + 2u, fine));
    return flakes;
}

// `fog` is what the fog pass writes: rgb = its light, a = what is left of the scene behind it.
vec4 applySnowVeil(vec4 fog, vec2 screen, vec3 worldPos, vec3 cameraPos)
{
    vec2 sheets = u_FogSnowSheets.xy;
    float haze = u_FogSnowBanks.w;
    if (haze <= 0.0 && sheets.x <= 0.0 && sheets.y <= 0.0)
        return fog;

    float dist = distance(worldPos, cameraPos);
    vec3 viewDir = dist > 1.0e-4 ? (worldPos - cameraPos) / dist : vec3(0.0, 0.0, 1.0);
    float bank = snowBankAlong(cameraPos, viewDir, dist);

    // At any height, unlike the scene's fog: thin up to a few hundred metres, so that a lift stays readable, and the
    // far mountains are almost gone. What it takes from the scene it gives in the fog's colour.
    if (haze > 0.0)
    {
        float thick = haze * (0.75 + 0.5 * bank) * 0.001 * dist * dist / (dist + SNOW_HAZE_CLEAR_METRES);
        float left = max(fog.a * exp(-thick), min(fog.a, 1.0 - u_FogRayleighColorAndMaxOpacity.a));
        fog.rgb += fogColorToward(viewDir) * (fogColourTransmittance(fog.a) - fogColourTransmittance(left));
        fog.a = left;
    }

    // A sheet hangs before what is farther than it. More flakes in a bank.
    vec2 before = smoothstep(0.7 * u_FogSnowSheets.zw, 1.3 * u_FogSnowSheets.zw, vec2(dist));
    vec2 share = sheets * (0.6 + 0.4 * bank);
    float nearSheet = before.x * snowSheet(screen, u_FogSnowSheets.z, u_FogSnowScroll.xy, share.x, 11u, share.x);
    float farSheet = before.y * snowSheet(screen, u_FogSnowSheets.w, u_FogSnowScroll.zw, share.y, 23u, share.y * share.y);
    float hidden = 1.0 - (1.0 - SNOW_SHEET_OPACITY * nearSheet) * (1.0 - SNOW_SHEET_OPACITY * farSheet);
    fog.rgb = mix(fog.rgb, fogColorToward(viewDir) * SNOW_SHEET_LIGHT, hidden);
    fog.a *= 1.0 - hidden;
    return fog;
}

#endif // SNOW_VEIL_GLSL
