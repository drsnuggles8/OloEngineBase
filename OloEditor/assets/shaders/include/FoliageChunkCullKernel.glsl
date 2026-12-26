#ifndef OLO_FOLIAGE_CHUNK_CULL_KERNEL_GLSL
#define OLO_FOLIAGE_CHUNK_CULL_KERNEL_GLSL

// The body of the foliage CHUNK cull, shared by FoliageChunkCull.comp (every
// view) and FoliageChunkCullVsm.comp (a virtual-shadow-map clip level, which
// defines OLO_FOLIAGE_CHUNK_CULL_VSM first). See FoliageChunkCull.comp.

#include "FoliageCullCommon.glsl"
#include "GPUReadbackStats.glsl"

#ifdef OLO_FOLIAGE_CHUNK_CULL_VSM
#include "VirtualShadowCommon.glsl"
layout(std430, binding = 70) readonly buffer VSMFamilyHPB
{
    uint b_HPB[];
};
#include "VirtualShadowPageFootprint.glsl"

// Does any page under this chunk's footprint in the clip level get redrawn
// this frame? s_VsmLocalToClip is the level's MATH-flavour projection composed
// with the terrain transform (terrain-local -> clip), so the box needs
// no transform of its own. The rectangle is VSM_InvalidatePages.comp's.
bool oloFoliageChunkTouchesDirtyPage(vec3 lo, vec3 hi)
{
    vec2 ndcMin = vec2(1e30);
    vec2 ndcMax = vec2(-1e30);
    for (int corner = 0; corner < 8; ++corner)
    {
        vec3 p = vec3((corner & 1) != 0 ? hi.x : lo.x,
                      (corner & 2) != 0 ? hi.y : lo.y,
                      (corner & 4) != 0 ? hi.z : lo.z);
        vec4 clipPos = s_VsmLocalToClip * vec4(p, 1.0);
        vec2 ndc = clipPos.xy / clipPos.w;
        ndcMin = min(ndcMin, ndc);
        ndcMax = max(ndcMax, ndc);
    }
    if (any(greaterThan(ndcMin, vec2(1.0))) || any(lessThan(ndcMax, vec2(-1.0))))
        return false;
    vec2 uvMin = clamp(ndcMin * 0.5 + 0.5, vec2(0.0), vec2(0.99999));
    vec2 uvMax = clamp(ndcMax * 0.5 + 0.5, vec2(0.0), vec2(0.99999));
    ivec2 pageMin = ivec2(floor(uvMin * float(VSM_PAGE_TABLE_RESOLUTION)));
    ivec2 pageMax = ivec2(floor(uvMax * float(VSM_PAGE_TABLE_RESOLUTION)));
    return vsmFootprintHasDirtyPage(s_VsmLevel.x - 1, s_VsmLevel.yz, pageMin, pageMax);
}
#endif

void main()
{
    uint chunk = gl_GlobalInvocationID.x;
    if (chunk >= s_ChunkCount)
        return;

    uint word = oloTreeChunk(chunk);
    float maxDistance = oloLayerViewFloat(oloTreeChunkLayer(word), 0u);
    // Past here even the tallest plant of the chunk is too small on the screen (#2093).
    float screenReach = oloLayerViewFloat(oloTreeChunkLayer(word), 5u);
    if (screenReach > 0.0)
        maxDistance = min(maxDistance, screenReach * oloTreeFloat(word + 7u));
    bool visible = false;
    // Every chunk within the reach of a layer is resident, so one that is not is too far to draw.
    if (maxDistance >= 0.0 && oloTreeChunkIsResident(word) && oloTreeChunkCount(word) > 0u)
    {
        vec3 lo;
        vec3 hi;
        oloTreeChunkBounds(word, lo, hi);
        visible = oloFoliageBoxDistance(lo, hi) <= maxDistance && oloFoliageBoxVisible(lo, hi);
#ifdef OLO_FOLIAGE_CHUNK_CULL_VSM
        // s_VsmLevel.x is the clip level + 1; 0 means this cull is not for a clip
        // level and the page test does not apply.
        if (visible && s_VsmLevel.x > 0)
            visible = oloFoliageChunkTouchesDirtyPage(lo, hi);
#endif
    }
    s_Tail[s_FlagOffset + chunk] = visible ? 1u : 0u;
}

#endif // OLO_FOLIAGE_CHUNK_CULL_KERNEL_GLSL
