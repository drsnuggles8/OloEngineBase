#ifndef SNOW_LAYER_GLSL
#define SNOW_LAYER_GLSL

// =============================================================================
// SnowLayer.glsl — snow as a MATERIAL LAYER, one definition for every path
// (issue #1451).
//
// A snow weight w in [0, 1] says how much of a surface is covered. Every lit
// path treats that fraction the same way, through the functions below, so a
// snowy scene is the same picture on Forward, Forward+ and Deferred:
//
//   1. THE MATERIAL IS BLENDED TOWARD SNOW before any light is evaluated —
//      albedo, roughness, metallic (to 0), material AO (toward 1: snow fills
//      the crevices) and emission (covered by (1 - w)). The ordinary closure
//      then lights the blended surface, so snow is shadowed, lit by every
//      light the path has (loop, clustered tiles, ReSTIR DI on Deferred), and
//      takes its ambient from the shared ladder with the screen-space AO —
//      nothing about snow is a second estimate of a term another owner has.
//   2. THE NORMAL IS FILLED, THEN ROUGHENED. The FILLED normal
//      (oloSnowLayerFilledNormal: the surface normal pulled toward world up by
//      0.6 w) is what the depth prepass and the G-Buffer store, so screen-space
//      AO sees snow-filled geometry on every path. The SHADING normal adds the
//      crystalline micro-perturbation on top, and is derived from the filled
//      normal alone — which is what lets the deferred lighting pass rebuild it
//      from the G-Buffer exactly.
//   3. SPARKLE is a specular glint lobe, evaluated for DIRECTIONAL lights
//      inside each path's light loop and gated by that light's visibility.
//      Directional lights are the ones every path evaluates in its loop
//      (Forward+ and Deferred hand the punctual lights to tiles or to ReSTIR
//      DI), so this is the one light set that sparkles identically everywhere.
//   4. SUBSURFACE is the screen-space blur of the DIFFUSE half, handed over in
//      scene attachment 4 as (diffuse, -w) — include/SnowDiffusionCommon.glsl.
//
// On the deferred path the weight travels in G-Buffer RT3.a — the "material
// profile" channel of #1256, the continuous position along a material's
// profile axis, which is exactly what a snow blend is. See GBuffer.h.
//
// Self-contained, so the G-Buffer writers (which include no PBR helpers) use
// exactly the functions the lit passes use. A shader that only READS the weight
// (the deferred lighting pass) defines OLO_SNOW_LAYER_NO_COVERAGE before
// including this, which leaves out the coverage computation and the wind block
// it needs.
// =============================================================================

#ifdef OLO_SNOW_LAYER_NO_COVERAGE
#define OLO_SNOW_COMMON_NO_WIND 1
#endif
#include "SnowCommon.glsl"
#include "SnowDiffusionCommon.glsl"

// Snow UBO (binding 13) — SnowUBOData in Renderer/PostProcessSettings.h.
layout(std140, binding = 13) uniform SnowParams {
    vec4 u_SnowCoverageParams;       // (heightStart, heightFull, slopeStart, slopeFull)
    vec4 u_SnowAlbedoAndRoughness;   // (albedo.rgb, roughness)
    vec4 u_SnowSSSColorAndIntensity; // (sssColor.rgb, sssIntensity) — read by the blur pass
    vec4 u_SnowSparkleParams;        // (sparkleIntensity, sparkleDensity, sparkleScale, normalPerturbStrength)
    vec4 u_SnowFlags;                // (any snow, windDriftFactor, map published, procedural cover)
    // The published snow map (issue #2165), read by include/SnowSurface.glsl
    vec4 u_SnowMapU;                 // affine row over absolute (x, z, 1), state cells across
    vec4 u_SnowMapV;                 // affine row, state cells down
    vec4 u_SnowMapInfo;              // (max depth, radians per pixel, detail 0..2, run cells across)
    vec4 u_SnowWindAndOutside;       // (wind x, wind z, lowest Y, highest Y of the outside depths)
    vec4 u_SnowOutsideDepth[2];      // metres at eight heights
    vec4 u_SnowSurfaceShape;         // (slopeStart, slopeFull, halfCoverDepth, groomerWidth)
    vec4 u_SnowSurfaceShape2;        // (corduroySpacing, outside powder, outside wet, outside canopy)
    vec4 u_SnowTreeSnow;             // (tree snow rgb, amount)
    vec4 u_SnowLook[6];              // powder, packed, groomed, tracked, ice, wet: (albedo.rgb, roughness)
    vec4 u_SnowLookRelief[2];        // the same six kinds' relief
    vec4 u_SnowCombFront;            // a machine at work: (x, z, heading, its run's seed or 0)
};

bool oloSnowLayerEnabled()
{
    return u_SnowFlags.x > 0.5;
}

// The game published a snow map (issue #2165): the terrain takes its snow from
// include/SnowSurface.glsl, and glints follow the surface's roughness.
bool oloSnowLayerMapped()
{
    return u_SnowFlags.z > 0.5;
}

bool oloSnowLayerActive(float weight)
{
    return weight > OLO_SNOW_MIN_WEIGHT;
}

#ifndef OLO_SNOW_LAYER_NO_COVERAGE
// Procedural coverage from ABSOLUTE world height and the VERTEX normal's slope,
// with the wind-drift bias. Absolute, not render-relative: the snow line is a
// world altitude and must not move when the render origin re-centres (#429).
// The vertex normal, not the shading one: a normal map must not decide where
// snow lies, or every bump would carry its own speck of snow.
float oloSnowLayerCoverage(vec3 absWorldPos, vec3 vertexNormal)
{
    // The procedural cover's own switch: a published map alone must not whiten
    // every mesh above the snow line.
    if (u_SnowFlags.w < 0.5)
        return 0.0;
    return computeSnowWeight(absWorldPos.y, normalize(vertexNormal), u_SnowCoverageParams.x,
                             u_SnowCoverageParams.y, u_SnowCoverageParams.z, u_SnowCoverageParams.w,
                             u_SnowFlags.y);
}
#endif

// Blend the surface's material toward snow. `emissive` is covered: snow over a
// lamp hides the lamp, in proportion to how much of it is covered.
void oloSnowLayerBlendMaterial(float weight, inout vec3 albedo, inout float metallic, inout float roughness,
                               inout float ao, inout vec3 emissive)
{
    if (!oloSnowLayerActive(weight))
        return;
    albedo = mix(albedo, u_SnowAlbedoAndRoughness.rgb, weight);
    roughness = mix(roughness, u_SnowAlbedoAndRoughness.w, weight);
    metallic = mix(metallic, 0.0, weight);
    // Snow fills crevices, so the material's own occlusion fades under it.
    ao = mix(ao, 1.0, weight * 0.6);
    emissive *= (1.0 - weight);
}

// The snow-FILLED normal: what the prepass, scene attachment 2 and G-Buffer RT1
// store, and what screen-space AO therefore sees. Deliberately free of the
// crystalline perturbation — fed to AO, that micro-detail reads as grey
// occlusion speckle across every snowfield.
vec3 oloSnowLayerFilledNormal(vec3 N, float weight)
{
    if (!oloSnowLayerActive(weight))
        return N;
    return normalize(mix(N, vec3(0.0, 1.0, 0.0), weight * 0.6));
}

// The SHADING normal, from the filled normal alone so the deferred lighting
// pass can rebuild it from what the G-Buffer stored.
vec3 oloSnowLayerShadingNormal(vec3 filledN, vec3 absWorldPos, float weight)
{
    // Mapped snow carries its fine shape in the stored normal already.
    if (!oloSnowLayerActive(weight) || oloSnowLayerMapped())
        return filledN;
    vec3 snowN = perturbSnowNormal(filledN, absWorldPos, u_SnowSparkleParams.w);
    return normalize(mix(filledN, snowN, weight));
}

uvec3 oloSnowGlintHash(ivec3 cell, uint level)
{
    uvec3 q = (uvec3(cell) + level * 7919u) * uvec3(1597334673u, 3812015801u, 2798796415u);
    q = (q.x ^ q.y ^ q.z) * uvec3(1597334673u, 3812015801u, 2798796415u);
    return q ^ (q >> 15);
}

// Single crystals catching the light: many fine points towards the sun, none away from it.
// Crystals live in world cells whose size doubles with distance, so a cell stays a pixel or
// two wide and the points neither crawl nor melt into noise. The cells lie flat on the ground:
// in cubes, a level snowfield cuts all of them at one height, and whole stretches hold no crystal.
// Each one shines over several degrees, so that it swells and fades while the camera moves. At
// three degrees half of them were gone from one frame to the next (#2204).
float oloSnowGlints(vec3 N, vec3 V, vec3 L, vec3 absWorldPos, float viewDistance)
{
    float fade = exp(-viewDistance / 90.0);
    if (fade < 0.02)
        return 0.0;
    vec3 H = normalize(V + L);
    float size = max(viewDistance * u_SnowMapInfo.y * 1.5, 1.0 / max(u_SnowSparkleParams.y, 1.0));
    float level = log2(size);
    float first = floor(level);
    float sum = 0.0;
    int levels = u_SnowMapInfo.z > 1.5 ? 2 : 1;
    for (int i = 0; i < levels; ++i)
    {
        vec2 scaled = absWorldPos.xz / exp2(first + float(i));
        ivec2 cell = ivec2(floor(scaled));
        uvec3 h = oloSnowGlintHash(ivec3(cell.x, 0, cell.y), uint(int(first) + i + 64));
        vec3 facing = vec3(h & 0xFFFFu) / 32767.5 - 1.0;
        vec2 place = vec2(h.xz >> 16) / 65535.0;
        float lit = smoothstep(0.985, 0.998, dot(normalize(N + 0.9 * facing * abs(facing)), H));
        float spot = 1.0 - smoothstep(0.12, 0.45, length(fract(scaled) - mix(vec2(0.3), vec2(0.7), place)));
        float share = levels == 1 ? 1.0 : (i == 0 ? 1.0 - (level - first) : level - first);
        float shine = float(h.y >> 16) / 65535.0; // most crystals are faint, a few are bright
        sum += share * lit * lit * spot * (0.08 + shine * shine * shine);
    }
    return sum * fade;
}

// The glint lobe for ONE directional light: radiance in, cosine and Fresnel
// applied here, visibility applied by the caller with the light's own shadow.
// `roughness` is the surface's before any rain wetting; `viewDistance` is from
// the eye. Both only matter to mapped snow.
vec3 oloSnowLayerSparkle(vec3 N, vec3 V, vec3 L, vec3 radiance, vec3 absWorldPos, float weight, float roughness,
                         float viewDistance)
{
    if (!oloSnowLayerActive(weight))
        return vec3(0.0);
    if (oloSnowLayerMapped())
    {
        // Loose crystals glint. A crust or wet snow shines through its ordinary
        // highlight instead. Grazing low sun still lights crystal facets cleanly.
        float loose = smoothstep(0.46, 0.76, roughness) * weight;
        float facing = smoothstep(0.02, 0.28, dot(N, L));
        if (loose <= 0.0 || facing <= 0.0)
            return vec3(0.0);
        return radiance * (6.0 * u_SnowSparkleParams.x * loose * facing * oloSnowGlints(N, V, L, absWorldPos, viewDistance));
    }
    float sparkle = snowSparkle(V, N, L, absWorldPos, u_SnowSparkleParams.x, u_SnowSparkleParams.y,
                                u_SnowSparkleParams.z);
    if (sparkle <= 0.0)
        return vec3(0.0);
    // Schlick's Fresnel for ice (F0 = 0.04), written out rather than taken
    // from PBRCommon so this file stands alone.
    float cosTheta = clamp(dot(normalize(V + L), V), 0.0, 1.0);
    float F = 0.04 + 0.96 * pow(1.0 - cosTheta, 5.0);
    return vec3(weight * sparkle * F) * radiance * max(dot(N, L), 0.0);
}

// Diffuse light that travels inside mapped snow past the edge of its own shade.
// Added to the cosine it makes one smooth curve; from a cosine of 0.3 up it is zero.
vec3 oloSnowLayerSoftEdge(vec3 N, vec3 L, vec3 radiance, vec3 albedo, float weight)
{
    if (!oloSnowLayerMapped() || !oloSnowLayerActive(weight))
        return vec3(0.0);
    const float reach = 0.3;
    float facing = dot(N, L);
    float inner = clamp(facing + reach, 0.0, 2.0 * reach);
    float extra = max(inner * inner / (4.0 * reach) - max(facing, 0.0), 0.0) * step(facing, reach);
    return albedo * radiance * (weight * extra * 0.31830989);
}

#endif // SNOW_LAYER_GLSL
