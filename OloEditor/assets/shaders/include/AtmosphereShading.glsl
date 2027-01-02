// =============================================================================
// AtmosphereShading.glsl — the shared MEDIA-OCCLUSION block (issues #633, #723)
//
// The weather director's global wetness signal, the cloudscape's ground
// shadow, the shade between mountains (issue #2173), and the two
// volumetric-shadow cascade transforms — shared by every
// surface-lighting consumer (PBR forward/deferred, terrain, and — because this
// include is deliberately self-contained, no PBRCommon dependency — the froxel
// fog scatter compute, the cloud raymarch, and the volumetric-shadow
// generator).
//
// CPU twin: UBOStructures::AtmosphereShadingUBO (ShaderBindingLayout.h),
// uploaded once per frame at UBO_ATMOSPHERE_SHADING (54); a zeroed upload
// disables every effect it gates. Cloud shadow map: TEX_CLOUD_SHADOW (62), R8,
// 1 = unshadowed transmittance (see CloudShadow_Generate.comp).
//
// #723 widened this block rather than taking the engine's LAST free UBO
// binding (83): both volumetric consumers already read it, and it was already
// carrying a dead 64-byte `u_CloudShadowViewProj` mat4 — declared "reserved",
// never written by the CPU, never read by any shader — which the two cascade
// transforms reclaimed. The volumetric SAMPLER and its helpers live in
// include/VolumetricShadowCommon.glsl, which includes this file; only the
// transforms are here, so a surface shader that wants wetness does not also
// acquire a sampler3D it never reads.
// =============================================================================

#ifndef ATMOSPHERE_SHADING_GLSL
#define ATMOSPHERE_SHADING_GLSL

#include "WetShine.glsl"

// Cascade indices into the arrays below (and into the z-stacked volume at
// TEX_VOLUMETRIC_SHADOW). Mirrors AtmosphereShadingUBO::kVsmCascades == 2.
#define VSM_CASCADE_CLOUD 0
#define VSM_CASCADE_FOG   1
#define VSM_CASCADE_COUNT 2

layout(std140, binding = 54) uniform AtmosphereShadingData {
    // ⚠ TWO SPACES IN ONE BLOCK, ON PURPOSE, AND THEY ARE NOT INVERSES.
    // RelWorldToVsmTex takes RENDER-RELATIVE world (issue #429 — the space
    // every consumer's fragments already carry, same as u_AtmoParams1 below).
    // VsmTexToAbsWorld produces ABSOLUTE world because its only consumer is the
    // generator, which evaluates cloud/fog density fields defined in absolute
    // world space. Each maps the cascade's OWN unit cube; the z-stacking of the
    // cascades inside the shared volume is folded in by the sampler.
    mat4 u_RelWorldToVsmTex[VSM_CASCADE_COUNT]; // render-relative world -> cascade [0,1]^3
    mat4 u_VsmTexToAbsWorld[VSM_CASCADE_COUNT]; // cascade [0,1]^3 -> ABSOLUTE world (generator only)
    vec4 u_AtmoParams0;                         // x = wetness [0,1], y = cloud shadow strength, z = cloud shadow enabled, w = how closed the sky is [0,1]
    vec4 u_AtmoParams1;                         // xy = shadow map center (world xz), z = world size, w = 1/world size
    vec4 u_VsmParams[VSM_CASCADE_COUNT];        // x = enabled, y = strength, z = march step length (m), w = unused
    vec4 u_VsmVolume;                           // x = slices per cascade, y = cascade count, z = 1/(slices*cascades), w = XY texels
    // Shade between mountains (issue #2173). CPU twin: MountainShadeMap::Lanes.
    vec4 u_MountainShade;                       // x = enabled, y = share of the newer state, z = its slot, w = the older's slot
    vec4 u_MountainShadeNear;                   // xy = the terrain's middle (render-relative xz), z = 1/extent, w = half a texel
    vec4 u_MountainShadeWide;                   // the same for the ground around it, z = 0 without
    vec4 u_MountainShadeHeight;                 // x = height a stored 0 stands for (render-relative y)
};

layout(binding = 62) uniform sampler2D u_CloudShadowMap;
// TEX_MOUNTAIN_SHADE: rg = how high the shade reaches over a place. Below r the whole
// sun is behind a ridge, above g none of it. The terrain lies in the left half, the
// ground around it in the right one; three states of the sun lie below each other.
layout(binding = 55) uniform sampler2D u_MountainShadeMap;

// Cloud shadow factor for a world position: 1 = fully lit. Applies to the
// DIRECTIONAL light only (the body the clouds occlude), independent of the
// CSM gate — clouds shadow the ground even when shadow mapping is off.
//
// SPACE CONTRACT: worldPos is RENDER-RELATIVE (the space mesh shaders carry
// in v_WorldPos under camera-relative rendering, issue #429). The CPU upload
// shifts the shadow-map center by the render origin so Params1.xy is also
// render-relative — callers with absolute positions must subtract the origin.
float atmosphereCloudShadow(vec3 worldPos)
{
    if (u_AtmoParams0.z < 0.5)
        return 1.0;
    vec2 uv = (worldPos.xz - u_AtmoParams1.xy) * u_AtmoParams1.w + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return 1.0; // outside the moving window: unshadowed
    float transmittance = texture(u_CloudShadowMap, uv).r;
    // Fade the effect near the window edge so the boundary never pops.
    vec2 edge = min(uv, 1.0 - uv);
    float edgeFade = smoothstep(0.0, 0.05, min(edge.x, edge.y));
    return mix(1.0, transmittance, clamp(u_AtmoParams0.y, 0.0, 1.0) * edgeFade);
}

// C++ twins: TerrainSunVisibility::kReceiverBiasMetres and kNarrowestEdgeMetres.
#define MOUNTAIN_SHADE_BIAS 8.0
#define MOUNTAIN_SHADE_EDGE 6.0

float atmosphereMountainShadeState(vec2 uv, float slot, float height)
{
    // Only one mip exists, and this runs inside branches: no derivative.
    vec2 ceilings = textureLod(u_MountainShadeMap, vec2(uv.x, (uv.y + slot) / 3.0), 0.0).rg;
    return smoothstep(ceilings.r, max(ceilings.g, ceilings.r + MOUNTAIN_SHADE_EDGE), height);
}

// The share of the sun's disc a place sees past the ridges around it: 1 = all of it.
// The shadow maps end a kilometre or two from the eye; this has no such end. Whatever
// stands above the ground leaves the shade earlier, by its own height. Multiplied into
// the DIRECTIONAL light like the cloud shadow, so it is there with shadow maps off.
// `worldPos` is render-relative. C++ twin: TerrainSunVisibility::ShareAt.
float atmosphereMountainShade(vec3 worldPos)
{
    if (u_MountainShade.x < 0.5)
        return 1.0;
    float side = 0.0;
    vec4 field = u_MountainShadeNear;
    vec2 uv = (worldPos.xz - field.xy) * field.z + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
    {
        side = 1.0;
        field = u_MountainShadeWide;
        uv = (worldPos.xz - field.xy) * field.z + 0.5;
        if (field.z <= 0.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
            return 1.0;
    }
    // Half a texel off the rim, or the neighbour in the texture would show.
    uv = clamp(uv, vec2(field.w), vec2(1.0 - field.w));
    uv.x = 0.5 * (uv.x + side);
    float height = worldPos.y - u_MountainShadeHeight.x + MOUNTAIN_SHADE_BIAS;
    float share = atmosphereMountainShadeState(uv, u_MountainShade.z, height);
    if (u_MountainShade.y < 1.0)
        share = mix(atmosphereMountainShadeState(uv, u_MountainShade.w, height), share, u_MountainShade.y);
    return share;
}

// What clouds and mountains leave of the sun at a place. Every shader that lights a
// surface multiplies the directional light by it.
float atmosphereSunVisibility(vec3 worldPos)
{
    return atmosphereCloudShadow(worldPos) * atmosphereMountainShade(worldPos);
}

// Surface wetness response: darker, glossier up-facing surfaces while the
// weather director's wetness signal is high (rain-soaked look). Vertical
// surfaces shed water — the effect scales with how up-facing the normal is.
// `shine` is how much of the gloss this surface can take: include/WetShine.glsl.
void atmosphereApplyWetness(inout vec3 albedo, inout float roughness, vec3 worldNormal, float shine)
{
    float wetness = clamp(u_AtmoParams0.x, 0.0, 1.0);
    if (wetness <= 1.0e-3)
        return;
    float upFacing = clamp(worldNormal.y, 0.0, 1.0);
    float w = wetness * mix(0.25, 1.0, upFacing);
    albedo *= mix(1.0, oloWetColourKept(shine), w);
    roughness = mix(roughness, 0.08, w * 0.85 * clamp(shine, 0.0, 1.0));
}

#endif // ATMOSPHERE_SHADING_GLSL
