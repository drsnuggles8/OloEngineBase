// =============================================================================
// Terrain splat-layer SAMPLING for the fragment paths (issue #1721).
//
// One body for Terrain_PBR.glsl (Forward, Forward+) and Terrain_GBuffer.glsl
// (Deferred). It used to be a hand-kept copy in each, and the two had already
// been edited separately once; everything a textured layer needs — where it is
// sampled, at which two scales, how its three projections and their normals
// combine, which layers are skipped — is here so the paths cannot drift.
//
// The virtual-texture tile bake (compute/TerrainVTTileBake.comp) is the third
// evaluator and keeps its own sampling, because it has no derivatives and no
// view distance; it shares the MATH through include/TerrainLayerBlend.glsl.
//
// Include after, in the including stage:
//   - the camera block (u_CameraPosition is not read here; the caller passes
//     the view distance),
//   - include/TerrainParamsBlock.glsl (binding 10),
//   - include/TerrainLayerBlend.glsl,
//   - the sampler declarations u_TerrainSplatmap0, u_TerrainSplatmap1,
//     u_TerrainAlbedoArray, u_TerrainNormalArray, u_TerrainARMArray and
//     u_TerrainMacroMap (slot-based or OLO_BINDLESS macros).
// =============================================================================

#ifndef OLO_TERRAIN_LAYER_SAMPLING_GLSL
#define OLO_TERRAIN_LAYER_SAMPLING_GLSL

#include "TerrainValueNoise.glsl"

// The three projections' coordinates (oloTerrainProjection) and their
// screen-space gradients.
//
// THE GRADIENTS ARE TAKEN HERE, ONCE, and every layer sample is a textureGrad.
// Layer sampling sits inside per-pixel branches — the virtual-texture fallback,
// the planar/triplanar switch, the dead-layer skip, the two-scale blend — and
// an implicit-derivative texture() inside non-uniform control flow has an
// undefined LOD along every edge of those branches, which shows as a line of
// wrong-mip pixels. Call oloTerrainLayerCoords() at the top of main(), before
// any branch.
struct OloTerrainLayerCoords
{
    OloTerrainProjection P;
    vec2 TopDx;
    vec2 TopDy;
    vec2 SideXDx;
    vec2 SideXDy;
    vec2 SideZDx;
    vec2 SideZDy;
};

// `worldPosAbsY` is the ABSOLUTE world height: the camera-relative position
// plus u_RenderOrigin (issue #429).
OloTerrainLayerCoords oloTerrainLayerCoords(vec2 terrainUV, float worldPosAbsY)
{
    OloTerrainLayerCoords c;
    c.P = oloTerrainProjection(terrainUV, worldPosAbsY, u_WorldSizeAndHeightScale.xy);
    c.TopDx = dFdx(c.P.Top);
    c.TopDy = dFdy(c.P.Top);
    c.SideXDx = dFdx(c.P.SideX);
    c.SideXDy = dFdy(c.P.SideX);
    c.SideZDx = dFdx(c.P.SideZ);
    c.SideZDy = dFdy(c.P.SideZ);
    return c;
}

// One array, one projection, both scales. `farBlend` is 0 inside the near
// distance and 1 beyond the far one, so in either range only one scale is
// fetched.
vec4 oloTerrainSampleScaled(sampler2DArray layers, int layer, vec2 coord, vec2 dx, vec2 dy, float tiling,
                            float farTiling, float farBlend)
{
    vec4 nearSample = vec4(0.0);
    vec4 farSample = vec4(0.0);
    if (farBlend < 1.0)
        nearSample = textureGrad(layers, vec3(coord * tiling, float(layer)), dx * tiling, dy * tiling);
    if (farBlend > 0.0)
        farSample = textureGrad(layers, vec3(coord * farTiling, float(layer)), dx * farTiling, dy * farTiling);
    return mix(nearSample, farSample, farBlend);
}

// One array, all the projections the pixel uses. `w` are the applied weights
// (oloTerrainProjectionWeights); a projection with zero weight is not fetched.
vec4 oloTerrainSampleLayer(sampler2DArray layers, int layer, OloTerrainLayerCoords c, vec3 w, bool useTriplanar,
                           float tiling, float farTiling, float farBlend)
{
    if (!useTriplanar)
        return oloTerrainSampleScaled(layers, layer, c.P.Top, c.TopDx, c.TopDy, tiling, farTiling, farBlend);

    vec4 result = vec4(0.0);
    if (w.y > 0.0)
        result += oloTerrainSampleScaled(layers, layer, c.P.Top, c.TopDx, c.TopDy, tiling, farTiling, farBlend) * w.y;
    if (w.x > 0.0)
        result += oloTerrainSampleScaled(layers, layer, c.P.SideX, c.SideXDx, c.SideXDy, tiling, farTiling, farBlend) * w.x;
    if (w.z > 0.0)
        result += oloTerrainSampleScaled(layers, layer, c.P.SideZ, c.SideZDx, c.SideZDy, tiling, farTiling, farBlend) * w.z;
    return result;
}

// A layer's normal, in the top projection's tangent frame (`tbn`).
vec3 oloTerrainSampleLayerNormal(int layer, OloTerrainLayerCoords c, vec3 worldNormal, mat3 tbn, vec3 w,
                                 bool useTriplanar, float tiling, float farTiling, float farBlend)
{
    if (!useTriplanar)
    {
        return oloTerrainSampleScaled(u_TerrainNormalArray, layer, c.P.Top, c.TopDx, c.TopDy, tiling, farTiling,
                                      farBlend).rgb * 2.0 - 1.0;
    }

    vec3 tangentTop = vec3(0.0, 0.0, 1.0);
    vec3 tangentSideX = vec3(0.0, 0.0, 1.0);
    vec3 tangentSideZ = vec3(0.0, 0.0, 1.0);
    if (w.y > 0.0)
    {
        tangentTop = oloTerrainSampleScaled(u_TerrainNormalArray, layer, c.P.Top, c.TopDx, c.TopDy, tiling,
                                            farTiling, farBlend).rgb * 2.0 - 1.0;
    }
    if (w.x > 0.0)
    {
        tangentSideX = oloTerrainSampleScaled(u_TerrainNormalArray, layer, c.P.SideX, c.SideXDx, c.SideXDy, tiling,
                                              farTiling, farBlend).rgb * 2.0 - 1.0;
    }
    if (w.z > 0.0)
    {
        tangentSideZ = oloTerrainSampleScaled(u_TerrainNormalArray, layer, c.P.SideZ, c.SideZDx, c.SideZDy, tiling,
                                              farTiling, farBlend).rgb * 2.0 - 1.0;
    }
    return oloTerrainTriplanarNormal(worldNormal, tbn, tangentTop, tangentSideX, tangentSideZ, w);
}

// The whole splat blend at one pixel: weights from the splatmaps, the height
// blend, then the layers. `normalMap` comes back in the tangent frame of
// oloTerrainTangentFrame(worldNormal), normalised.
//
// `viewDistance` is the distance from the camera to the pixel; it only selects
// between the two sampling scales, and only when u_TerrainLayerScale enables
// them (oloTerrainFarScaleBlend).
void oloTerrainBlendLayers(OloTerrainLayerCoords c, vec3 worldNormal, float viewDistance, int layerCount,
                           float triplanarSharpness, out vec3 albedo, out float ao, out vec3 normalMap,
                           out float roughness, out float metallic)
{
    // The splatmaps have a single mip level, so the explicit LOD reads exactly
    // what an implicit one would — without a derivative inside the caller's
    // per-pixel branch.
    float weights[8];
    vec4 splat0 = textureLod(u_TerrainSplatmap0, c.P.Top, 0.0);
    weights[0] = splat0.r;
    weights[1] = splat0.g;
    weights[2] = splat0.b;
    weights[3] = splat0.a;

    if (layerCount > 4)
    {
        vec4 splat1 = textureLod(u_TerrainSplatmap1, c.P.Top, 0.0);
        weights[4] = splat1.r;
        weights[5] = splat1.g;
        weights[6] = splat1.b;
        weights[7] = splat1.a;
    }
    else
    {
        weights[4] = 0.0; weights[5] = 0.0; weights[6] = 0.0; weights[7] = 0.0;
    }

    // Shared with the VT tile bake, which must agree about BOTH the
    // weights and the slope threshold: a tile baked planar and shaded
    // as if triplanar shows a hard band exactly where they disagree.
    vec3 projectionWeights = oloTerrainProjectionWeights(oloTerrainTriplanarWeights(worldNormal, triplanarSharpness));
    bool useTriplanar = oloTerrainUseTriplanar(worldNormal);
    mat3 tbn = oloTerrainTangentFrame(worldNormal);
    float farBlend = oloTerrainFarScaleBlend(viewDistance, u_TerrainLayerScale);

    // The ARM alpha is the layer's height for the height blend. Sampled only
    // for the layers the splatmap puts at this pixel, and kept: the blend loop
    // below needs the same texel.
    float heights[8];
    vec4 layerARMs[8];
    for (int i = 0; i < 8; ++i)
    {
        heights[i] = 0.0;
        layerARMs[i] = vec4(0.0);
    }
    int sampledMask = 0;
    for (int i = 0; i < 8; ++i)
    {
        if (i >= layerCount)
            break;
        if (oloTerrainLayerIsDead(weights[i]))
            continue;
        float tiling = oloTerrainLayerTiling(i, u_LayerTilingScales0, u_LayerTilingScales1);
        layerARMs[i] = oloTerrainSampleLayer(u_TerrainARMArray, i, c, projectionWeights, useTriplanar, tiling,
                                             tiling * u_TerrainLayerScale.x, farBlend);
        heights[i] = layerARMs[i].a;
        sampledMask |= (1 << i);
    }

    oloTerrainHeightBlend(weights, heights, layerCount, u_LayerBlendSharpness0, u_LayerBlendSharpness1);

    albedo = vec3(0.0);
    metallic = 0.0;
    roughness = 0.0;
    ao = 0.0;
    normalMap = vec3(0.0);

    for (int i = 0; i < 8; ++i)
    {
        if (i >= layerCount)
            break;
        if (weights[i] < 0.001)
            continue;

        float tiling = oloTerrainLayerTiling(i, u_LayerTilingScales0, u_LayerTilingScales1);
        float farTiling = tiling * u_TerrainLayerScale.x;

        // A layer the splatmap left out can still come out of the height blend
        // with weight — where the splatmap holds no weight at all, every layer
        // does — and then its ARM was not fetched above.
        vec4 layerARM = layerARMs[i];
        if ((sampledMask & (1 << i)) == 0)
        {
            layerARM = oloTerrainSampleLayer(u_TerrainARMArray, i, c, projectionWeights, useTriplanar, tiling,
                                             farTiling, farBlend);
        }
        vec4 layerAlbedo = oloTerrainSampleLayer(u_TerrainAlbedoArray, i, c, projectionWeights, useTriplanar, tiling,
                                                 farTiling, farBlend);
        vec3 layerNormal = oloTerrainSampleLayerNormal(i, c, worldNormal, tbn, projectionWeights, useTriplanar,
                                                       tiling, farTiling, farBlend);

        albedo += layerAlbedo.rgb * weights[i];
        normalMap += layerNormal * weights[i];
        ao += layerARM.r * weights[i];
        roughness += layerARM.g * weights[i];
        metallic += layerARM.b * weights[i];
    }

    // normalize() of a zero vector is a NaN, and it would reach the lighting.
    normalMap = dot(normalMap, normalMap) > 1e-8 ? normalize(normalMap) : vec3(0.0, 0.0, 1.0);
}

// The same blend laid over a surface the virtual texture resolved, by the share `finer`
// the cache is too coarse for (oloVTResolveSurface). Free where that is 0: all but the
// ground within some metres of the camera.
void oloTerrainBlendLayersNear(float finer, OloTerrainLayerCoords c, vec3 worldNormal, float viewDistance, int layerCount,
                               float triplanarSharpness, inout vec3 albedo, inout float ao, inout vec3 normalMap,
                               inout float roughness, inout float metallic)
{
    if (finer <= 0.0)
        return;
    vec3 nearAlbedo;
    vec3 nearNormal;
    float nearAo;
    float nearRoughness;
    float nearMetallic;
    oloTerrainBlendLayers(c, worldNormal, viewDistance, layerCount, triplanarSharpness, nearAlbedo, nearAo, nearNormal,
                          nearRoughness, nearMetallic);
    albedo = mix(albedo, nearAlbedo, finer);
    ao = mix(ao, nearAo, finer);
    normalMap = normalize(mix(normalMap, nearNormal, finer)); // both in the upper hemisphere
    roughness = mix(roughness, nearRoughness, finer);
    metallic = mix(metallic, nearMetallic, finer);
}

// What the layers look like from further away, for ground the virtual texture resolved.
// The cache holds one scale of each layer, and with distance that averages to one flat
// colour. The same textures read far larger give the ground its form back: first about
// six tiles wide, then about forty. Their colour is taken against the texture's own
// mean, so a layer keeps the colour it was given.
void oloTerrainApplyFarDetail(OloTerrainLayerCoords c, vec3 worldNormal, float viewDistance, int layerCount,
                              float triplanarSharpness, inout vec3 albedo, inout vec3 normalMap)
{
    const float ratios[2] = float[2](0.163, 0.0244);
    float shares[2] = float[2](smoothstep(12.0, 70.0, viewDistance), smoothstep(120.0, 600.0, viewDistance));
    if (shares[0] <= 0.0)
        return;
    vec4 splat0 = textureLod(u_TerrainSplatmap0, c.P.Top, 0.0);
    vec4 splat1 = layerCount > 4 ? textureLod(u_TerrainSplatmap1, c.P.Top, 0.0) : vec4(0.0);
    vec3 w = oloTerrainProjectionWeights(oloTerrainTriplanarWeights(worldNormal, triplanarSharpness));
    bool triplanar = oloTerrainUseTriplanar(worldNormal);
    mat3 tbn = oloTerrainTangentFrame(worldNormal);
    float total = dot(splat0, vec4(1.0)) + dot(splat1, vec4(1.0));
    int ledged = int(floor(u_TerrainLayerScale.w)); // rock that has its own form (TerrainLedges.glsl)
    if (total <= 0.0)
        return;
    vec3 tint = vec3(0.0);
    vec2 lean = vec2(0.0);
    float used = 0.0;
    for (int i = 0; i < min(layerCount, 8); ++i)
    {
        float weight = (i < 4 ? splat0[i] : splat1[i - 4]) / total;
        if (weight < 0.08)
            continue;
        float tiling = oloTerrainLayerTiling(i, u_LayerTilingScales0, u_LayerTilingScales1);
        vec3 mean = max(textureLod(u_TerrainAlbedoArray, vec3(0.5, 0.5, float(i)), 16.0).rgb, vec3(1e-3));
        vec3 layerTint = vec3(1.0);
        vec2 layerLean = vec2(0.0);
        for (int s = 0; s < 2; ++s)
        {
            // Enlarged, the photograph of a rock face is a smear beside real ledges.
            if (shares[s] <= 0.0 || (ledged & (1 << i)) != 0)
                continue;
            float scale = tiling * ratios[s];
            vec3 colour = oloTerrainSampleLayer(u_TerrainAlbedoArray, i, c, w, triplanar, scale, scale, 0.0).rgb;
            layerTint *= mix(vec3(1.0), clamp(colour / mean, 0.35, 2.2), 0.8 * shares[s]);
            layerLean += shares[s] * oloTerrainSampleLayerNormal(i, c, worldNormal, tbn, w, triplanar, scale, scale, 0.0).xy;
        }
        tint += weight * layerTint;
        lean += weight * layerLean;
        used += weight;
    }
    if (used <= 0.0)
        return;
    albedo *= tint / used;
    normalMap = normalize(vec3(normalMap.xy + 0.9 * lean / used, max(normalMap.z, 0.2)));
}

// Texels a side of the generated canopy map of the terrain itself (ForestLand::MapSize). A tile
// around it is as wide and has fewer, so this also says how coarse the bound map is.
const float OLO_FOREST_MAP_SIZE = 4096.0;

// The macro map, applied to the surface the layer blend or the virtual-texture
// resolve produced. Does nothing — to the bit — when the terrain has none:
// u_TerrainMacroParams.x is a UBO value, so the branch is uniform over the draw.
// Returns the share of the pixel a generated canopy covers, 0 without one: snow
// lies on those crowns, not on the ground under them (issue #2165).
float oloTerrainApplyMacroMap(OloTerrainLayerCoords c, float viewDistance, vec3 toEye, mat3 normalMatrix, inout vec3 albedo,
                              inout vec3 normal, inout float roughness, inout float ao)
{
    float canopy = 0.0;
    // Negative mode is a generated canopy. Its premultiplied mip chain
    // preserves small crowns and clearings as the ground footprint grows.
    // The horizon has no individual trees and always uses the full field.
    if (u_TerrainMacroParams.x < -0.5)
    {
        vec4 forest = textureGrad(u_TerrainMacroMap, c.P.Top, c.TopDx, c.TopDy);
        // Resolve the crown edge only while a texture cell covers
        // multiple pixels. Further out preserve the filtered area.
        float mapSize = float(textureSize(u_TerrainMacroMap, 0).x);
        float cell = max(length(c.TopDx), length(c.TopDy)) * mapSize;
        float detail = (1.0 - u_TerrainMacroParams.w) * (1.0 - smoothstep(0.25, 1.0, cell));
        float cover = mix(forest.a, smoothstep(0.28, 0.64, forest.a), detail);
        // The map is the forest from straight above. From the side a tree four times as
        // tall as it is wide hides the gap behind it, so the flatter the view the more
        // closed the forest; a clearing has no trees and stays open.
        float facing = clamp(dot(normal, toEye), 0.12, 1.0);
        cover = 1.0 - pow(1.0 - min(cover, 0.995), 1.0 + 2.6 * sqrt(1.0 - facing * facing) / facing);
        // Hands over from the single trees. They shrink away over this distance and at half
        // way cover about a third of what they did (foliageSolidShare). Whatever of the
        // forest's cover they still leave open is the colour's to fill: two plain fades that
        // cross leave a gap, and snow shines through it as a grey ring round the camera.
        float trees = pow(1.0 - smoothstep(u_TerrainMacroParams.y, u_TerrainMacroParams.z, viewDistance), 1.8);
        float fade = max(u_TerrainMacroParams.w, (1.0 - trees) / max(1.0 - trees * cover, 1e-4));
        float blend = cover * fade;
        // Groups of trees differ a little, and so does each tree while a pixel can show one.
        vec2 metres = c.P.Top * u_WorldSizeAndHeightScale.xy;
        float footprint = max(length(c.TopDx * u_WorldSizeAndHeightScale.xy), length(c.TopDy * u_WorldSizeAndHeightScale.xy));
        float tone = 0.86 + 0.28 * oloTerrainValueNoise(metres / 34.0);
        tone *= 1.0 + 0.9 * (oloTerrainValueNoise(metres / 5.5) - 0.5) * (1.0 - smoothstep(1.5, 6.0, footprint));
        vec3 crowns = forest.rgb * (tone * cover / max(forest.a, 0.0001));
        // Perturb the shading normal from the canopy coverage gradient so
        // distant conifer clusters catch directional alpine light instead of
        // reading as flat paint on the ground. Ramp smoothly from zero at the
        // 0.01 cutoff (preserving tap-skipping below it), transform the
        // terrain-UV gradient through the terrain normal matrix, and divide by
        // the normal matrix's Y column length so uniform terrain scaling keeps
        // the base normal and relief on the same scale.
        // On the horizon only where a pixel is about as wide as a texel, or the
        // edge of a coarse map would lean over a strip as wide as its texels. A
        // coarser map also takes a longer step below. Give it the lean of the
        // step the terrain's own map would take, or its crowns look like scales.
        // From the side they do even then, with no single trees before them: fade it out.
        float footprintUV = max(length(c.TopDx), length(c.TopDy));
        float lean = max(footprintUV, 1.0 / OLO_FOREST_MAP_SIZE) / max(footprintUV, 1.0 / max(mapSize, 1.0));
        float resolved = mix(1.0, smoothstep(0.25, 0.8, cell) * lean * smoothstep(0.1, 0.5, facing), u_TerrainMacroParams.w);
        if (blend > 0.01 && resolved > 0.0)
        {
            float stepUV = max(1.0 / max(mapSize, 1.0), max(length(c.TopDx), length(c.TopDy)));
            float covX = textureGrad(u_TerrainMacroMap, c.P.Top + vec2(stepUV, 0.0), c.TopDx, c.TopDy).a;
            float covZ = textureGrad(u_TerrainMacroMap, c.P.Top + vec2(0.0, stepUV), c.TopDx, c.TopDy).a;
            float reliefStrength = smoothstep(0.01, 0.25, blend) * fade * resolved;
            vec3 localRelief = vec3(-(covX - forest.a), 0.0, -(covZ - forest.a)) * reliefStrength;
            float normalScale = length(normalMatrix[1]);
            if (normalScale > 1e-8)
                normal = normalize(normal + (normalMatrix * localRelief) / normalScale);
        }
        albedo = albedo * (1.0 - blend) + crowns * fade;
        roughness = mix(roughness, 0.88, blend);
        // The crowns' own shade is in their colour (oloTerrainApplyStandShade). Taking much of
        // the sky as well turns every slope that faces away from the sun black.
        ao *= mix(1.0, 0.85, blend);
        canopy = blend;
    }
    else if (u_TerrainMacroParams.x > 0.5)
    {
        // The macro map covers the terrain's own [0,1] UV once.
        vec4 macro = textureGrad(u_TerrainMacroMap, c.P.Top, c.TopDx, c.TopDy);
        oloTerrainApplyMacro(macro, u_TerrainMacroParams, albedo, roughness);
    }
    return canopy;
}

// The shade a stand of trees keeps on the ground between them, from the canopy map read
// about eight cells of the terrain's own map wide. Call after the snow, which lies in that shade too. Near by it
// takes only the light of the sky the crowns hide; further out, where single trees throw
// no shadow of their own, the sun's as well: without it the gaps in a far forest are the
// brightest thing on the mountain. `canopy` is what oloTerrainApplyMacroMap returned.
void oloTerrainApplyStandShade(OloTerrainLayerCoords c, float viewDistance, float canopy, float crownSnow, inout vec3 albedo, inout float ao)
{
    if (u_TerrainMacroParams.x > -0.5)
        return;
    float mapSize = float(textureSize(u_TerrainMacroMap, 0).x);
    float cell = max(length(c.TopDx), length(c.TopDy)) * mapSize;
    // The same width on the ground in every map, so the shade does not change at a tile's border.
    float mipShift = log2(mapSize / OLO_FOREST_MAP_SIZE);
    float width = max(3.0 + mipShift, 0.0);
    float cellMip = log2(max(cell, 1.0));
    float stand = textureLod(u_TerrainMacroMap, c.P.Top, max(width, cellMip)).a;
    float shade = smoothstep(0.08, 0.60, stand) * (1.0 - canopy);
    float farther = max(u_TerrainMacroParams.w, smoothstep(250.0, 900.0, viewDistance));
    // Snow in the crowns (`crownSnow` is their load) lights all of it up, the ground between
    // them too: white boughs throw the light on. Dark and blue is the shade under green ones.
    float lit = clamp(1.4 * crownSnow, 0.0, 1.0);
    float hidden = 0.45 * shade;
    if (u_TerrainOvercast.w > 0.0)
    {
        // A closed sky lights nothing from the side (#2359): deeper, and close to the single trees.
        float nearStand = textureLod(u_TerrainMacroMap, c.P.Top, max(max(1.0 + mipShift, 0.0), cellMip)).a;
        float closedShade = smoothstep(0.06, 0.55, max(stand, 0.85 * nearStand)) * (1.0 - canopy);
        hidden = mix(hidden, mix(0.76, 0.66, lit) * closedShade, u_TerrainOvercast.w);
    }
    ao *= 1.0 - hidden;
    albedo *= mix(vec3(1.0), mix(vec3(0.36, 0.42, 0.52), vec3(0.62, 0.65, 0.67), lit), shade * farther);
    // The crowns themselves, as dark as the mean impostor before them (oloImpostorCrownShade).
    vec3 crowns = mix(vec3(0.44, 0.50, 0.55), vec3(0.72, 0.74, 0.74), lit);
    albedo *= mix(vec3(1.0), crowns, canopy);
}

// How much of its gloss a far forest or snow loses. A stand of trees hides its own highlights:
// without this every slope towards a low sun shines pale, like smooth ground. Snow has no smooth
// skin to shine with: it is crystals, and oloSnowLayerSparkle lights those one by one. One even
// highlight over all of it reads as plastic, and against a low sun it burns out. A crust or wet
// snow keeps a trace of it.
// The lights' specular half is multiplied by 1 minus this, the sky's by 1 minus half of it.
// Terrain_GBuffer hands it on in RT5's blue lane.
float oloTerrainMatte(float canopy, float crownSnow, float snowWeight, float snowRoughness)
{
    float forest = 0.95 * canopy * (1.0 - clamp(1.4 * crownSnow, 0.0, 1.0)) * (1.0 - snowWeight);
    float snow = oloSnowLayerMapped() ? snowWeight * mix(0.93, 0.98, smoothstep(0.54, 0.72, snowRoughness)) : 0.0;
    return max(forest, snow);
}

#endif // OLO_TERRAIN_LAYER_SAMPLING_GLSL
