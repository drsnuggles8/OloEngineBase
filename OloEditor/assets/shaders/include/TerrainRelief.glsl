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
//
// Near the eye the lit slope would visibly part from the ground, so the relief
// fades in between two distances. Ground the player graded has none: the C++ side
// clears it there (TerrainForm::Follow).
//
// Shared by Terrain_PBR.glsl and Terrain_GBuffer.glsl. Include after, in the
// fragment stage:
//   - include/TerrainParamsBlock.glsl (binding 10),
//   - the samplers u_TerrainReliefMap and u_TerrainOpenSkyMap.
// =============================================================================

#ifndef OLO_TERRAIN_RELIEF_GLSL
#define OLO_TERRAIN_RELIEF_GLSL

// C++ twin: TerrainSurfaceShading::ReliefShare.
float oloTerrainReliefShare(float viewDistance)
{
    return smoothstep(u_TerrainReliefParams.y, u_TerrainReliefParams.z, viewDistance);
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
    // The map is a painted area, so it is read by the bare terrain UV, unlike the
    // height map (TerrainHeightUV.glsl).
    vec2 relief = textureGrad(u_TerrainReliefMap, uv, uvDx, uvDy).rg;
    vec2 slope = -heightNormal.xz / max(heightNormal.y, 0.0001) + relief * share;
    return normalize(vec3(-slope.x, 1.0, -slope.y));
}

float oloTerrainOpenSky(vec2 uv, vec2 uvDx, vec2 uvDy)
{
    return u_TerrainReliefParams.w > 0.5 ? textureGrad(u_TerrainOpenSkyMap, uv, uvDx, uvDy).r : 1.0;
}

#endif // OLO_TERRAIN_RELIEF_GLSL
