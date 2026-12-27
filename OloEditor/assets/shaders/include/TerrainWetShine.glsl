// =============================================================================
// TerrainWetShine.glsl — the wet shine of a terrain pixel (issue #2266), one
// definition for Terrain_PBR and Terrain_GBuffer.
//
// Ground is turf or forest floor unless it is rock or debris. A terrain with a form
// says where those are (u_TerrainSharesMap); one without has them on its steep
// slopes, as the shaders' own fallback material does.
//
// Include after TerrainParamsBlock.glsl and the sampler u_TerrainSharesMap.
// =============================================================================

#ifndef TERRAIN_WET_SHINE_GLSL
#define TERRAIN_WET_SHINE_GLSL

#include "WetShine.glsl"

// `geometricN` is the ground's normal without its material's; `placeDx` / `placeDy`
// the gradients of the world x and z; `canopy` what oloTerrainApplyMacroMap returned.
float oloTerrainWetShine(vec2 uv, vec2 uvDx, vec2 uvDy, vec3 geometricN, vec2 placeDx, vec2 placeDy, float canopy,
                         float snowWeight)
{
    float rock;
    if (u_TerrainReliefParams.w > 0.5)
    {
        vec2 bare = textureGrad(u_TerrainSharesMap, uv, uvDx, uvDy).rg; // rock, scree
        rock = clamp(bare.x + 0.5 * bare.y, 0.0, 1.0); // rain runs away between loose stones
    }
    else
    {
        rock = smoothstep(0.3, 0.7, 1.0 - geometricN.y);
    }
    float metres = sqrt(abs(placeDx.x * placeDy.y - placeDx.y * placeDy.x));
    float stone = oloWetShineOfManySlopes(OLO_WET_SHINE_ROCK, metres);
    float shine = mix(OLO_WET_SHINE_SOAKED, stone, rock * (1.0 - canopy));
    return oloWetShineUnderSnow(shine, snowWeight);
}

#endif // TERRAIN_WET_SHINE_GLSL
