#ifndef TERRAIN_HEIGHT_SAMPLING_GLSL
#define TERRAIN_HEIGHT_SAMPLING_GLSL

#include "TerrainHeightUV.glsl"

// A tessellation-evaluation shader has no implicit texture derivatives. Using
// texture() therefore selects mip zero even when a coarse terrain node places
// its vertices many heightmap texels apart. That undersamples the heightfield
// and turns sub-vertex detail into detached distant summits (issue #953).
//
// gl_TessLevelOuter[i] is the subdivision count for the edge opposite control
// point i. Divide each UV edge by its actual subdivision count, then convert
// the largest resulting footprint to source texels. This works for both the
// GPU-driven unit patches and the CPU chunk fallback; it describes the
// geometry that will really be emitted rather than guessing from distance.
float oloTerrainHeightMip(vec2 uv0, vec2 uv1, vec2 uv2)
{
    if (u_TerrainPatchMorph.w > 0.0)
    {
        // Filtering follows the projected sample spacing continuously.
        // Measuring a collapsing triangle here would change the height at
        // the very same vertex depending on which side of a seam drew it.
        vec2 uv = gl_TessCoord.x * uv0 + gl_TessCoord.y * uv1 + gl_TessCoord.z * uv2;
        vec3 p = vec3(uv.x * u_WorldSizeAndHeightScale.x, 0.0, uv.y * u_WorldSizeAndHeightScale.y);
        float side = max(u_WorldSizeAndHeightScale.x, u_WorldSizeAndHeightScale.y);
        float span = min(1.0, distance(p, u_TerrainPatchMorph.xyz) / (side * u_TerrainPatchMorph.w));
        float spacing = span * float(u_HeightmapResolution - 1) / float(u_TerrainGpuGridRes);
        // The outermost edge shares exact level-zero posts with the ring.
        float rim = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
        return log2(max(1.0, spacing)) * smoothstep(0.0, 1.0 / float(u_TerrainGpuGridRes), rim);
    }
    vec3 pieces = vec3(gl_TessLevelOuter[0], gl_TessLevelOuter[1], gl_TessLevelOuter[2]);
    // The extra pieces of rock (oloTerrainLedgeSegments) do not count: a rock patch and the
    // grass patch beside it must read the height at one mip, or their shared edge opens.
    if (u_TerrainPatchMorph.w < 0.0 && u_TessFactors2.w > 0.5)
        pieces = u_TessFactors.yzw;
    pieces = max(pieces, vec3(1.0));
    // Along the map's axes, so that the diagonal of a grid cell counts as one cell. Its length blends in
    // half a mip at the finest level: the shadow mesh then lies beside the drawn ground and shades it falsely.
    vec2 side0 = abs(uv1 - uv2), side1 = abs(uv2 - uv0), side2 = abs(uv0 - uv1);
    float edge0 = max(side0.x, side0.y) / pieces.x;
    float edge1 = max(side1.x, side1.y) / pieces.y;
    float edge2 = max(side2.x, side2.y) / pieces.z;
    float footprintTexels = max(max(edge0, edge1), edge2) * float(max(u_HeightmapResolution - 1, 1));
    float maxMip = floor(log2(float(max(u_HeightmapResolution, 1))));
    return clamp(log2(max(footprintTexels, 1.0)), 0.0, maxMip);
}

// `uv` is the TILE UV: 0 and 1 are the tile's edges, where the height map's
// first and last samples sit (TerrainHeightUV.glsl).
float oloTerrainFilteredHeight(vec2 uv, float mip)
{
    return textureLod(u_TerrainHeightmap, oloTerrainHeightUV(uv, float(u_HeightmapResolution)), mip).r;
}

#endif // TERRAIN_HEIGHT_SAMPLING_GLSL
