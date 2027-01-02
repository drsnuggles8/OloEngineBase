// =============================================================================
// The terrain's form (issue #2173): what a mountain looks like beyond the ground
// it is played on. Drawn only; no vertex moves.
//
//   RELIEF    the slope a finer survey has and the height map has not, added to
//             the height map's own slope before the ground is lit. Both are
//             averaged over the pixel, so their sum is the surveyed slope at
//             every distance.
//   OPEN SKY  the share of the sky's light that reaches a place past the ridges
//             around it, for the ambient term.
//   SNOW DRIFT  where on a slope the snow stays (include/SnowSurface.glsl).
//
// Near the eye the lit slope would visibly part from the ground, so the relief
// fades in between two distances. And on a slope a few hundred metres away only its
// broad shape is lit: a bump ten metres wide that the drawn ground has not looks like
// a stain on it. The finer shape comes in towards two and a half kilometres. Ground the player graded has none: the C++ side
// clears it there (TerrainForm::Follow).
//
// Shared by Terrain_PBR.glsl and Terrain_GBuffer.glsl. Include after, in the
// fragment stage:
//   - include/TerrainParamsBlock.glsl (binding 10),
//   - include/TerrainPixelNormal.glsl,
//   - the samplers u_TerrainReliefMap and u_TerrainSharesMap.
// =============================================================================

#ifndef OLO_TERRAIN_RELIEF_GLSL
#define OLO_TERRAIN_RELIEF_GLSL

// C++ twin: TerrainSurfaceShading::ReliefShare.
float oloTerrainReliefShare(float viewDistance)
{
    return smoothstep(u_TerrainReliefParams.y, u_TerrainReliefParams.z, viewDistance);
}

// The run a slope is averaged over, in metres. C++ twin: TerrainSurfaceShading::ReliefCalmMetres.
float oloTerrainReliefCalmMetres(float viewDistance)
{
    return 90.0 * (1.0 - smoothstep(log(300.0), log(2500.0), log(max(viewDistance, 1.0))));
}

// `heightNormal` is oloTerrainPixelNormalLocal's. `uvDx` / `uvDy` are the
// screen-space gradients of the terrain UV, taken before any branch.
// C++ twin: TerrainSurfaceShading::ReliefNormal.
vec3 oloTerrainReliefNormalLocal(vec3 heightNormal, vec2 uv, vec2 uvDx, vec2 uvDy, float viewDistance)
{
    if (u_TerrainReliefParams.x < 0.5)
        return heightNormal;
    float share = oloTerrainReliefShare(viewDistance);
    if (share <= 0.0)
        return heightNormal;
    // Both halves of the sum are averaged over the same run, or it would not be the
    // surveyed slope.
    float pixel = max(length(uvDx), length(uvDy)) * u_WorldSizeAndHeightScale.x;
    float wider = oloTerrainReliefCalmMetres(viewDistance) / max(pixel, 0.00001);
    if (wider > 1.0)
    {
        uvDx *= wider;
        uvDy *= wider;
        heightNormal = normalize(mix(heightNormal, oloTerrainPixelNormalLocal(uv, uvDx, uvDy), share));
    }
    // The map is a painted area, so it is read by the bare terrain UV, unlike the
    // height map (TerrainHeightUV.glsl).
    vec2 relief = textureGrad(u_TerrainReliefMap, uv, uvDx, uvDy).rg;
    vec2 slope = -heightNormal.xz / max(heightNormal.y, 0.0001) + relief * share;
    return normalize(vec3(-slope.x, 1.0, -slope.y));
}

float oloTerrainOpenSky(vec2 uv, vec2 uvDx, vec2 uvDy)
{
    return u_TerrainReliefParams.w > 0.5 ? textureGrad(u_TerrainSharesMap, uv, uvDx, uvDy).b : 1.0;
}

// Where wind and gravity leave snow: 0 blown bare, 0.5 as much as fell, 1 filled.
// CPU twin: TerrainForm::DriftAt.
float oloTerrainSnowDrift(vec2 uv, vec2 uvDx, vec2 uvDy)
{
    return u_TerrainReliefParams.w > 0.5 ? textureGrad(u_TerrainSharesMap, uv, uvDx, uvDy).a : 0.5;
}

// The shape of a snow slope under a closed sky (#2359), as a share of that sky's light. Such a sky is
// brightest round the sun behind the cloud, and the baked irradiance has lost that: snow that turns away
// from there loses light. So that every slope shows its rolls and hollows, whichever way it faces, most
// of it goes by how a place turns away from the slope it is part of; level snow keeps its light.
// `normal` in world space, `uv` and its gradients as in oloTerrainOpenSky, `normalMatrix` from the terrain's own
// axes to the world's: the terrain may be turned.
float oloTerrainOvercastShape(vec3 normal, vec2 uv, vec2 uvDx, vec2 uvDy, mat3 normalMatrix, float snowWeight)
{
    const float kWhole = 0.5;     // light lost per unit of turning away, all of the slope
    const float kPart = 7.5;      // the same, a part of it from the rest
    const float kPartRun = 20.0;  // metres, what a part is measured over
    const float kRestRun = 160.0; // and the rest
    const float kSoft = 0.03;     // how gently the loss begins
    const float kMost = 0.30;     // and what it comes to on a steep bank: gentle rolls show, banks are no stains
    float share = u_TerrainOvercast.w * snowWeight;
    if (share <= 0.0)
        return 1.0;
    // In the world's metres: the terrain may be scaled, and a normal's matrix has one over that in its columns.
    vec2 size = u_WorldSizeAndHeightScale.xy / max(vec2(length(normalMatrix[0]), length(normalMatrix[2])), vec2(1e-6));
    float pixel = max(max(length(uvDx * size), length(uvDy * size)), 0.00001);
    float part = max(kPartRun / pixel, 1.0);
    float rest = max(kRestRun / pixel, 1.0);
    vec3 turned = normalize(normalMatrix * oloTerrainPixelNormalLocal(uv, uvDx * rest, uvDy * rest)) -
                  normalize(normalMatrix * oloTerrainPixelNormalLocal(uv, uvDx * part, uvDy * part));
    vec2 bright = u_TerrainOvercast.xz / max(length(u_TerrainOvercast.xz), 0.0001);
    float away = max(kWhole * (u_TerrainOvercast.y - dot(normal, u_TerrainOvercast.xyz)), 0.0) + kPart * dot(turned.xz, bright);
    float lost = 0.5 * (away + sqrt(away * away + kSoft * kSoft));
    return 1.0 - kMost * (1.0 - exp(-lost / kMost)) * share;
}

#endif // OLO_TERRAIN_RELIEF_GLSL
