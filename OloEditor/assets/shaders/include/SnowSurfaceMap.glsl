#ifndef OLO_SNOW_SURFACE_MAP_GLSL
#define OLO_SNOW_SURFACE_MAP_GLSL

// =============================================================================
// SnowSurfaceMap.glsl — reading the snow a game publishes (issue #2165).
// C++ side and CPU twins: OloEngine/Snow/SnowSurfaceMap.h.
//
// The STATE map is one coarse grid of cells (KESTREL: 62.5 m) with two RGBA8
// images side by side: left (sqrt depth, powder, wet, ice), right (groomed,
// worn, wind, canopy). Terrain and foliage both read it. The frame of the map is
// a parameter because foliage programs carry it in their own block: they have no
// uniform block to spare for the Snow one.
// =============================================================================

#include "BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_SnowStateMap OLO_HEAP_TEX_2D(3) // TEX_HEIGHT, no material under terrain or foliage
#else
layout(binding = 3) uniform sampler2D u_SnowStateMap;
#endif

// rowU / rowV: xyz = the affine row over absolute (x, z, 1), w = cells along it.
vec2 oloSnowMapUV(vec2 absXZ, vec4 rowU, vec4 rowV)
{
    vec3 p = vec3(absXZ, 1.0);
    return vec2(dot(rowU.xyz, p), dot(rowV.xyz, p));
}

vec4 oloSnowStateTap(vec2 cell, vec2 cells, float image)
{
    cell = clamp(cell, vec2(0.5), cells - 0.5);
    return textureLod(u_SnowStateMap, vec2(cell.x + image * cells.x, cell.y) / vec2(2.0 * cells.x, cells.y), 0.0);
}

// Cubic B-spline over the cells, in four bilinear taps. Plain bilinear shows the
// grid as diamonds in the snow line. C++ twin: SnowSurfaceMap::SampleState.
vec4 oloSnowStateSpline(vec2 cell, vec2 cells, float image)
{
    vec2 p = cell - 0.5;
    vec2 base = floor(p);
    vec2 f = p - base;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w3 = f3 / 6.0;
    vec2 g1 = 1.0 - w0 - w1;
    vec2 g0 = w0 + w1;
    vec2 h0 = base - 0.5 + w1 / g0;
    vec2 h1 = base + 1.5 + w3 / g1;
    return g0.y * (g0.x * oloSnowStateTap(vec2(h0.x, h0.y), cells, image) + g1.x * oloSnowStateTap(vec2(h1.x, h0.y), cells, image)) +
           g1.y * (g0.x * oloSnowStateTap(vec2(h0.x, h1.y), cells, image) + g1.x * oloSnowStateTap(vec2(h1.x, h1.y), cells, image));
}

// The left image, with the depth decoded to metres. A spline smooths across cells,
// so on its own it would lay snow on a bare one: the plain interpolation, exact
// at a cell's centre, bounds it.
vec4 oloSnowCoverAt(vec2 cell, vec2 cells, float maxDepth)
{
    vec4 cover = oloSnowStateSpline(cell, cells, 0.0);
    cover.x = min(cover.x, 1.6 * oloSnowStateTap(cell, cells, 0.0).x);
    cover.x = cover.x * cover.x * maxDepth;
    return cover;
}

// The snow lying in the trees at a plant's foot. One bilinear tap: a tree is a
// point on a grid this coarse.
float oloSnowCanopyLoad(vec2 absXZ, vec4 rowU, vec4 rowV)
{
    vec2 cells = vec2(rowU.w, rowV.w);
    return oloSnowStateTap(oloSnowMapUV(absXZ, rowU, rowV) * cells, cells, 1.0).a;
}

// Share of a tree's visible surface that snow covers, averaged over a crown seen
// from the slope opposite: what the far forest, drawn as a colour on the terrain,
// must show for its trees to match the impostors in front of it. Fitted to
// oloFoliageSnowCover (SnowSurfaceTest.TheFarForestMatchesTheMeanTree).
float oloSnowMeanTreeCover(float load)
{
    return load * load * (0.40 - 0.17 * load);
}

#endif // OLO_SNOW_SURFACE_MAP_GLSL
