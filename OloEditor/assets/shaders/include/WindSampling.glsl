// WindSampling.glsl - the frame's wind for a shader that binds the wind block
//
// windAt(p) = the shared gust formula (WindField.glsl) + the turbulence volume.
// Foliage takes the same gust from its own block (FoliageWind.glsl).
//
// Requirements:
//   - WindUBO (std140, binding = 15) bound by WindSystem
//   - for windAt and windTurbulence, WindSystem::PrepareTurbulence() called
//     before the dispatch or draw: the volume at texture slot 29 is generated
//     for its readers only

#ifndef WIND_SAMPLING_GLSL
#define WIND_SAMPLING_GLSL

#include "WindField.glsl"

// ---- Wind UBO (std140, binding 15) ----
layout(std140, binding = 15) uniform WindUBO
{
    vec4 w_DirectionAndSpeed;   // xyz = normalized direction, w = speed (m/s)
    vec4 w_GustAndTurbulence;   // x = GustStrength, y = GustFrequency, z = TurbulenceIntensity (0 = no volume), w = TurbulenceScale
    vec4 w_GridMinAndSize;      // xyz = grid AABB min corner, w = grid world size (meters)
    vec4 w_TimeAndFlags;        // x = time (s), y = enabled (1.0/0.0), z = grid resolution, w = previous time (s)
};

layout(binding = 29) uniform sampler3D u_WindField;

bool  windEnabled()       { return w_TimeAndFlags.y > 0.5; }
float windTime()          { return w_TimeAndFlags.x; }
vec3  windDirection()     { return w_DirectionAndSpeed.xyz; } // SnowCommon.glsl's drift bias

// The turbulent part of the wind (m/s), from the camera-centred volume.
// Positions outside the grid take its boundary value.
vec3 windTurbulence(vec3 worldPos)
{
    if (!windEnabled() || w_GustAndTurbulence.z <= 0.0)
        return vec3(0.0);

    // A grid coarser than the allocated texture fills only its low corner.
    float resolution = w_TimeAndFlags.z;
    vec3 voxel = (worldPos - w_GridMinAndSize.xyz) / w_GridMinAndSize.w * resolution;
    voxel = clamp(voxel, vec3(0.5), vec3(max(resolution - 0.5, 0.5)));
    return textureLod(u_WindField, voxel / vec3(textureSize(u_WindField, 0)), 0.0).rgb;
}

// Wind velocity (m/s) at a scene world position. Zero while the wind is off.
vec3 windAt(vec3 worldPos)
{
    if (!windEnabled())
        return vec3(0.0);
    return oloWindVelocity(w_DirectionAndSpeed.xyz, w_DirectionAndSpeed.w, w_GustAndTurbulence.xy, worldPos, windTime()) +
           windTurbulence(worldPos);
}

#endif // WIND_SAMPLING_GLSL
