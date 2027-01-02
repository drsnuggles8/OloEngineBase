// =============================================================================
// FogCommon.glsl — Shared fog, atmospheric scattering & volumetric functions
//
// Provides:
//   - Distance fog (linear / exponential / exponential²)
//   - Height fog (Unreal Engine-style exponential integral along view ray)
//   - Physically-based Rayleigh + Mie atmospheric inscattering
//   - Volumetric ray-marching with noise-modulated density
//   - Volumetric light shafts via shadow map sampling
//
// For analytical fog (particles):
//   #include "include/FogCommon.glsl"
//   color = applyFog(color, worldPos, cameraPos);
//
// For volumetric post-process:
//   color = applyVolumetricFog(color, worldPos, cameraPos, depth, texCoord, ...);
// =============================================================================

#ifndef FOG_COMMON_GLSL
#define FOG_COMMON_GLSL

#ifndef PI
#define PI 3.14159265359
#endif

// Fog mode constants (match FogMode enum on CPU side)
#define FOG_LINEAR             0
#define FOG_EXPONENTIAL        1
#define FOG_EXPONENTIAL_SQ     2

// SkyLightState::kFogSteps
#define FOG_SKY_STEPS 16

// Fog & Atmospheric Scattering UBO (std140, binding 17)
layout(std140, binding = 17) uniform FogData
{
    vec4 u_FogColorAndDensity;            // rgb = fog color, a = density
    vec4 u_FogDistanceParams;             // x = start, y = end, z = heightFalloff, w = heightOffset
    vec4 u_FogScatterParams;              // x = rayleighStrength, y = mieStrength, z = mieG, w = sunIntensity
    vec4 u_FogRayleighColorAndMaxOpacity; // rgb = rayleigh color, a = maxOpacity
    vec4 u_FogSunDirection;               // xyz = normalized sun direction, w = fogFrameIndex (temporal jitter)
    vec4 u_FogFlags;                      // x = enabled, y = mode, z = scatteringEnabled, w = volumetricEnabled
    vec4 u_FogNoiseParams;                // x = noiseScale, y = noiseSpeed, z = noiseIntensity, w = time
    vec4 u_FogVolumetricParams;           // x = volumetricSamples, y = absorptionCoeff, z = lightShaftIntensity, w = lightShaftsEnabled
    vec4 u_FogSkyLight[FOG_SKY_STEPS];    // rgb = the light on the fog by the angle to the sun, w of the first three = toward the sun
    vec4 u_FogAirParams;                  // rgb = density of each colour over the density, w = they differ (0/1)
    vec4 u_FogSnowSheets;                 // xy = how many flakes the near and the far sheet of snow have, zw = their distance
    vec4 u_FogSnowScroll;                 // xy = how far the near sheet has moved over the picture, zw = the far one
    vec4 u_FogSnowBanks;                  // xy = how far the banks of haze have blown, z = the slant of a storm's flakes, w = how thick its haze is
};

// ---------------------------------------------------------------------------
// The colour of the fog along a line of sight. Under a computed sky it is that
// sky four degrees up, at the same angle to the sun as the line of sight: far
// things end in the colour of the sky behind them, bright toward a low sun and
// dim away from it. Without one it is the authored colour, whatever the angle.
// The steps are finest at the sun (AtmosphereSky::FogLight).
// ---------------------------------------------------------------------------
vec3 fogColorToward(vec3 viewDir)
{
    vec3 towardSun = vec3(u_FogSkyLight[0].w, u_FogSkyLight[1].w, u_FogSkyLight[2].w);
    float angle = acos(clamp(dot(viewDir, towardSun), -1.0, 1.0));
    float at = sqrt(angle / PI) * float(FOG_SKY_STEPS - 1);
    int low = min(int(at), FOG_SKY_STEPS - 2);
    return u_FogColorAndDensity.rgb * mix(u_FogSkyLight[low].rgb, u_FogSkyLight[low + 1].rgb, at - float(low));
}

// ---------------------------------------------------------------------------
// Interleaved Gradient Noise — high quality temporal dithering without a
// texture. Returns [0, 1) given a screen-space fragment coordinate.
// Reference: Jimenez 2014, "Next Generation Post Processing in Call of Duty"
// ---------------------------------------------------------------------------
float interleavedGradientNoise(vec2 screenPos)
{
    vec3 magic = vec3(0.06711056, 0.00583715, 52.9829189);
    return fract(magic.z * fract(dot(screenPos, magic.xy)));
}

// ---------------------------------------------------------------------------
// Simple 3D hash — procedural noise without a texture lookup.
// Returns [0, 1) given a world-space position.
// ---------------------------------------------------------------------------
float hash3D(vec3 p)
{
    p = fract(p * vec3(443.897, 441.423, 437.195));
    p += dot(p, p.yzx + 19.19);
    return fract((p.x + p.y) * p.z);
}

// ---------------------------------------------------------------------------
// Value noise 3D — smooth procedural noise via trilinear interpolation
// of hashed lattice points. No texture required.
// ---------------------------------------------------------------------------
float valueNoise3D(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    // Smooth Hermite interpolation
    vec3 u = f * f * (3.0 - 2.0 * f);

    return mix(mix(mix(hash3D(i + vec3(0,0,0)), hash3D(i + vec3(1,0,0)), u.x),
                   mix(hash3D(i + vec3(0,1,0)), hash3D(i + vec3(1,1,0)), u.x), u.y),
               mix(mix(hash3D(i + vec3(0,0,1)), hash3D(i + vec3(1,0,1)), u.x),
                   mix(hash3D(i + vec3(0,1,1)), hash3D(i + vec3(1,1,1)), u.x), u.y), u.z);
}

// ---------------------------------------------------------------------------
// FBM (Fractal Brownian Motion) — layered noise for organic fog density.
// 3 octaves gives good visual quality at reasonable cost.
// ---------------------------------------------------------------------------
float fogFBM(vec3 p)
{
    float value = 0.0;
    float amplitude = 0.5;
    float frequency = 1.0;

    for (int i = 0; i < 3; ++i)
    {
        value += amplitude * valueNoise3D(p * frequency);
        frequency *= 2.0;
        amplitude *= 0.5;
    }
    return value;
}

// ---------------------------------------------------------------------------
// Distance fog factor (0 = no fog, 1 = fully fogged)
// ---------------------------------------------------------------------------
float computeDistanceFog(float dist, int mode, float density, float fogStart, float fogEnd)
{
    if (mode == FOG_LINEAR)
    {
        return 1.0 - clamp((fogEnd - dist) / max(fogEnd - fogStart, 0.0001), 0.0, 1.0);
    }
    else if (mode == FOG_EXPONENTIAL)
    {
        return 1.0 - exp(-density * dist);
    }
    else // FOG_EXPONENTIAL_SQ
    {
        float dd = density * dist;
        return 1.0 - exp(-dd * dd);
    }
}

// ---------------------------------------------------------------------------
// What each colour keeps of the light behind the fog, from what green keeps
// (issue #2173). Clean air takes blue four times faster than red, which is what
// turns a mountain ten kilometres away blue instead of grey. exp(-w * d) is
// exp(-d)^w, so one stored transmittance is enough and the pass that composites
// the half-size fog gets the same colours by the same call.
// ---------------------------------------------------------------------------
vec3 fogColourTransmittance(float transmittance)
{
    if (u_FogAirParams.w < 0.5)
        return vec3(transmittance);
    return max(pow(vec3(max(transmittance, 1.0e-6)), u_FogAirParams.rgb), vec3(1.0 - u_FogRayleighColorAndMaxOpacity.a));
}

// ---------------------------------------------------------------------------
// Height-dependent fog density at a single world-space point.
// density(h) = baseDensity * exp(-heightFalloff * (h - heightOffset))
// ---------------------------------------------------------------------------
float fogDensityAtPoint(vec3 pos, float baseDensity, float heightFalloff, float heightOffset)
{
    float h = pos.y - heightOffset;
    return baseDensity * exp(-heightFalloff * max(h, 0.0));
}

// ---------------------------------------------------------------------------
// Height fog — closed-form exponential integral along the camera→fragment ray.
// Based on the standard volumetric height-fog model used in AAA engines.
// ---------------------------------------------------------------------------
float computeHeightFog(vec3 worldPos, vec3 cameraPos, float density,
                       float heightFalloff, float heightOffset)
{
    float rayLength = distance(worldPos, cameraPos);
    if (rayLength < 0.001 || heightFalloff < 0.0001)
        return 0.0;

    // The density at the lower end, times the mean of exp(-falloff * h) from there up to
    // the higher one. From the lower end the mean lies in (0, 1] whichever way the ray
    // runs. Far below the reference height the density is more than any path needs: the
    // limit keeps it a number.
    float lowest = min(cameraPos.y, worldPos.y) - heightOffset;
    float climb = heightFalloff * abs(cameraPos.y - worldPos.y);
    float mean = climb > 0.001 ? (1.0 - exp(-climb)) / climb : 1.0 - 0.5 * climb;
    float fogIntegral = exp(min(-heightFalloff * lowest, 40.0)) * mean;

    return 1.0 - exp(-density * fogIntegral * rayLength);
}

// ---------------------------------------------------------------------------
// Rayleigh phase function
// ---------------------------------------------------------------------------
float rayleighPhase(float cosTheta)
{
    return (3.0 / (16.0 * PI)) * (1.0 + cosTheta * cosTheta);
}

// ---------------------------------------------------------------------------
// Henyey-Greenstein Mie phase function
// g: asymmetry parameter (0 = isotropic, ~0.76 = forward-dominated)
// ---------------------------------------------------------------------------
float henyeyGreensteinPhase(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = 1.0 + g2 - 2.0 * g * cosTheta;
    return (1.0 - g2) / (4.0 * PI * denom * sqrt(denom));
}

// ---------------------------------------------------------------------------
// Compute atmospheric inscattering color (Rayleigh + Mie)
// ---------------------------------------------------------------------------
vec3 computeInscattering(vec3 viewDir, vec3 sunDir,
                         float rayleighStrength, float mieStrength, float mieG,
                         vec3 rayleighColor, float sunIntensity)
{
    float cosTheta = dot(viewDir, -sunDir);

    float rPhase = rayleighPhase(cosTheta);
    float mPhase = henyeyGreensteinPhase(cosTheta, mieG);

    vec3 rayleigh = rayleighStrength * rPhase * rayleighColor;
    vec3 mie = mieStrength * mPhase * vec3(1.0);

    return sunIntensity * (rayleigh + mie);
}

// ---------------------------------------------------------------------------
// Analytical fog — simple per-fragment fog for lightweight use (particles etc.)
// Returns the fogged color.
// ---------------------------------------------------------------------------
vec3 applyFog(vec3 fragColor, vec3 worldPos, vec3 cameraPos)
{
    if (u_FogFlags.x < 0.5)
        return fragColor;

    int mode = int(u_FogFlags.y + 0.5);
    float density = u_FogColorAndDensity.a;
    float fogStart = u_FogDistanceParams.x;
    float fogEnd = u_FogDistanceParams.y;
    float heightFalloff = u_FogDistanceParams.z;
    float heightOffset = u_FogDistanceParams.w;
    float maxOpacity = u_FogRayleighColorAndMaxOpacity.a;

    float dist = distance(worldPos, cameraPos);
    vec3 viewDir = dist > 1.0e-4 ? (worldPos - cameraPos) / dist : vec3(0.0, 0.0, 1.0);
    vec3 fogColor = fogColorToward(viewDir);

    float distFog = computeDistanceFog(dist, mode, density, fogStart, fogEnd);
    float heightFog = computeHeightFog(worldPos, cameraPos, density, heightFalloff, heightOffset);
    float fogFactor = clamp(max(distFog, heightFog), 0.0, maxOpacity);

    vec3 finalFogColor = fogColor;
    if (u_FogFlags.z > 0.5)
    {
        vec3 sunDir = normalize(u_FogSunDirection.xyz);
        vec3 inscatter = computeInscattering(
            viewDir, sunDir,
            u_FogScatterParams.x, u_FogScatterParams.y, u_FogScatterParams.z,
            u_FogRayleighColorAndMaxOpacity.rgb, u_FogScatterParams.w);
        finalFogColor = fogColor + inscatter * fogFactor;
        finalFogColor = min(finalFogColor, vec3(4.0));
    }

    vec3 kept = fogColourTransmittance(1.0 - fogFactor);
    return fragColor * kept + finalFogColor * (1.0 - kept);
}

// ---------------------------------------------------------------------------
// Volumetric ray-marched fog — full-quality post-process fog with:
//   - Beer-Lambert transmittance accumulation
//   - Height-modulated density
//   - 3D noise density modulation (animated)
//   - Rayleigh + Mie inscattering per step
//   - Shadow map sampling for volumetric light shafts
//   - Interleaved gradient noise temporal jitter
//
#endif // FOG_COMMON_GLSL
