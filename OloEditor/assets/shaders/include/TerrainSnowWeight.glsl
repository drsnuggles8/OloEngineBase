#ifndef TERRAIN_SNOW_WEIGHT_GLSL
#define TERRAIN_SNOW_WEIGHT_GLSL

// =============================================================================
// TerrainSnowWeight.glsl — the terrain's snow cover, ONE definition for its
// forward (Terrain_PBR) and G-Buffer (Terrain_GBuffer) programs (issue #1451).
//
// The procedural coverage every snow surface uses (height, slope and wind
// drift — include/SnowLayer.glsl), raised to the depth the snow accumulation
// clipmap has built up there. The two terrain programs used to compute it
// separately, and the G-Buffer one left the wind drift out, so the same slope
// carried different snow on Forward and Deferred.
//
// With a snow map published by the game (issue #2165) all of that is replaced by
// include/SnowSurface.glsl.
//
// REQUIREMENTS, declared by the including fragment stage first:
//   * include/SnowLayer.glsl;
//   * u_SnowDepthMapFS.
//
// The clipmap constants are PARAMETERS, not a uniform block, because both
// callers receive them as flat varyings from their tessellation-evaluation
// stage (#1565): a SnowAccumulationParams block in the fragment stage was one
// of the blocks that took Terrain_PBR past NVIDIA's 14 on the raw bindless route.
//   snowClip      xy = ring-0 centre (world XZ), z = ring-0 extent, w = max depth
//                 (SnowAccumulationParams u_ClipmapCenterAndExtent[0].xyz and
//                 u_AccumulationParams.y)
//   accumulating  the clipmap is live (u_DisplacementParams.z > 0.5)
// =============================================================================

#include "SnowSurface.glsl"
#include "TerrainValueNoise.glsl"

float oloTerrainSnowWeight(vec3 worldPosAbs, vec3 vertexNormal, vec4 snowClip, bool accumulating)
{
    float weight = oloSnowLayerCoverage(worldPosAbs, vertexNormal);
    if (oloSnowLayerEnabled() && accumulating)
    {
        // Boost from the accumulation depth map: thicker snow, stronger cover.
        vec2 clipCenter = snowClip.xy;
        float clipExtent = snowClip.z;
        vec2 snowUV = (worldPosAbs.xz - clipCenter) / clipExtent + 0.5;
        if (snowUV.x >= 0.0 && snowUV.x <= 1.0 && snowUV.y >= 0.0 && snowUV.y <= 1.0)
        {
            float accumulatedDepth = texture(u_SnowDepthMapFS, snowUV).r;
            float maxDepth = snowClip.w;
            weight = max(weight, clamp(accumulatedDepth / max(maxDepth, 0.01), 0.0, 1.0));
        }
    }
    return weight;
}

// The whole snow step of a terrain pixel, for both programs: raises the
// material to snow and turns `N` from the ground's normal into the FILLED one.
// Returns the weight, and in `crownSnow` the load in the trees here. `geoN` is the ground's normal, `place` where on a slope the snow stays, `canopy` the far
// forest's cover at this pixel (oloTerrainApplyMacroMap), and the derivatives
// are of the render-relative position, taken before any branch.
float oloTerrainApplySnow(vec3 worldPosAbs, vec3 posDx, vec3 posDy, vec3 vertexNormal, vec3 geoN, OloSnowPlace place, float canopy, vec4 snowClip,
                          bool accumulating, inout vec3 albedo, inout float metallic, inout float roughness, inout float ao,
                          inout vec3 N, out float crownSnow)
{
    crownSnow = 0.0;
    if (!oloSnowLayerMapped())
    {
        float weight = oloTerrainSnowWeight(worldPosAbs, vertexNormal, snowClip, accumulating);
        vec3 emissive = vec3(0.0);
        oloSnowLayerBlendMaterial(weight, albedo, metallic, roughness, ao, emissive);
        N = oloSnowLayerFilledNormal(N, weight);
        return weight;
    }
    OloSnowSurface snow = oloSnowSurfaceEvaluate(worldPosAbs, posDx, posDy, geoN, place, N, ao, canopy);
    crownSnow = snow.Canopy * u_SnowTreeSnow.a;
    // The far forest is a colour on this ground: its crowns whiten as the trees do.
    // Not all alike: each tree differs, while a pixel can show one, and stands differ a little.
    // Stronger or wider patches read as camouflage, not as a forest.
    if (canopy > 0.0)
    {
        float footprint = max(length(posDx.xz), length(posDy.xz));
        float tree = mix(oloTerrainValueNoise(worldPosAbs.xz / 5.5), 0.5, smoothstep(1.5, 4.0, footprint));
        float stand = oloTerrainValueNoise(worldPosAbs.xz / 90.0);
        float cover = oloSnowMeanTreeCover(crownSnow) * mix(0.5, 1.5, tree) * mix(0.88, 1.12, stand);
        albedo = mix(albedo, u_SnowTreeSnow.rgb, canopy * cover);
    }
    if (!oloSnowLayerActive(snow.Weight))
        return 0.0;
    albedo = mix(albedo, snow.Albedo, snow.Weight);
    roughness = mix(roughness, snow.Roughness, snow.Weight);
    metallic *= 1.0 - snow.Weight;
    ao = mix(ao, 1.0, snow.Weight * mix(0.4, 1.0, snow.Buried));
    N = normalize(mix(N, snow.Normal, snow.Weight));
    return snow.Weight;
}

#endif // TERRAIN_SNOW_WEIGHT_GLSL
