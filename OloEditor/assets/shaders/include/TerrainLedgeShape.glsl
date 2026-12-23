#ifndef OLO_TERRAIN_LEDGE_SHAPE_GLSL
#define OLO_TERRAIN_LEDGE_SHAPE_GLSL

// =============================================================================
// TerrainLedgeShape.glsl — the beds and blocks of a rock face as a function of the place
// alone (issue #2166). The evaluation stages push the surface out with it, in the picture
// and in every shadow pass alike, and TerrainLedges.glsl shades with it.
//
// Include after TerrainParamsBlock. The tessellation stages define OLO_TERRAIN_LEDGE_GEOMETRY
// first, after BindlessHeap and the declaration of u_TerrainHeightmap.
// =============================================================================

#include "TerrainValueNoise.glsl"

// C++ twin: TerrainSurfaceShading::PackLedges.
int oloTerrainUnpackLedges(out float height)
{
    height = fract(u_TerrainLayerScale.w) * 64.0;
    return int(floor(u_TerrainLayerScale.w));
}

float oloTerrainLedgeHash(ivec3 p)
{
    uvec3 q = uvec3(p) * uvec3(1597334673u, 3812015801u, 2798796415u);
    uint h = (q.x ^ q.y ^ q.z) * 1597334673u;
    return float((h ^ (h >> 16)) & 0xFFFFu) / 65535.0;
}

// Where a point lies in its bed and block.
struct OloTerrainBed
{
    float Height; // 0 at the foot of the bed, 1 at its top
    float Thickness; // metres
    float Start;  // where the riser ends and the tread begins, in Height
    vec2 Edge;    // to the nearest joints, in block widths
    float Block;  // 0 to 1, two values per block
    float Block2;
};

OloTerrainBed oloTerrainBedAt(vec3 p, float bed, int seed)
{
    // Beds dip a little and are not ruled lines.
    float warp = (oloTerrainValueNoise(p.xz / (bed * 6.0) + float(seed) * 7.3) - 0.5) * 2.4 * bed +
                 (oloTerrainValueNoise(p.xz / (bed * 1.4) + p.y / (bed * 2.0)) - 0.5) * 0.5 * bed +
                 (oloTerrainValueNoise(p.xz / (bed * 0.3)) - 0.5) * 0.16 * bed;
    float y = (p.y + warp) / bed;
    int layer = int(floor(y));
    float f = y - float(layer);
    // Beds differ in thickness: the boundary inside each pair moves.
    float cut = mix(0.16, 0.84, oloTerrainLedgeHash(ivec3(layer, seed, 11)));
    int half_ = f < cut ? 0 : 1;
    f = f < cut ? f / cut : (f - cut) / (1.0 - cut);
    int id = layer * 2 + half_;

    // Joints, turned off the axes and shifted from bed to bed as in a wall.
    float width = bed * mix(0.7, 1.9, oloTerrainLedgeHash(ivec3(id, seed, 3)));
    vec2 q = vec2(0.8192 * p.x - 0.5736 * p.z, 0.5736 * p.x + 0.8192 * p.z) / width;
    q += vec2(oloTerrainLedgeHash(ivec3(id, seed, 5)), oloTerrainLedgeHash(ivec3(id, seed, 7))) * 17.0;
    q += 1.1 * (vec2(oloTerrainValueNoise(p.zy / (1.3 * bed) + 3.1), oloTerrainValueNoise(p.xy / (1.3 * bed) + 8.7)) - 0.5);
    ivec2 cell = ivec2(floor(q));
    vec2 edge = min(q - vec2(cell), 1.0 - (q - vec2(cell)));

    float h0 = oloTerrainLedgeHash(ivec3(cell, id));
    float h1 = oloTerrainLedgeHash(ivec3(cell.yx, id + 4099));
    return OloTerrainBed(f, bed * (half_ == 0 ? cut : 1.0 - cut), mix(0.55, 0.92, h1), edge, h0, h1);
}

// 1 in the clefts that run down a face through all its beds, 0 on the buttresses between.
float oloTerrainCleft(vec3 p, float height)
{
    float wide = abs(oloTerrainValueNoise(p.xz / (2.2 * height) + p.y / (14.0 * height) + 21.0) - 0.5);
    float narrow = abs(oloTerrainValueNoise(p.xz / (0.8 * height) - p.y / (9.0 * height) + 33.0) - 0.5);
    return max(1.0 - smoothstep(0.0, 0.07, wide), 0.55 * (1.0 - smoothstep(0.0, 0.06, narrow)));
}

#ifdef OLO_TERRAIN_LEDGE_GEOMETRY
#include "TerrainHeightUV.glsl"

#ifdef OLO_BINDLESS
#define u_LedgeSplatmap0 OLO_HEAP_TEX_2D(24) // TEX_TERRAIN_SPLATMAP
#define u_LedgeSplatmap1 OLO_HEAP_TEX_2D(28) // TEX_TERRAIN_SPLATMAP_1
#else
layout(binding = 24) uniform sampler2D u_LedgeSplatmap0;
layout(binding = 28) uniform sampler2D u_LedgeSplatmap1;
#endif

// The share of the ledged layers in the ground, 0 to 1.
float oloTerrainRockShare(vec2 uv, int mask)
{
    vec4 low = textureLod(u_LedgeSplatmap0, uv, 0.0);
    vec4 high = u_TerrainParams.z > 4.5 ? textureLod(u_LedgeSplatmap1, uv, 0.0) : vec4(0.0);
    vec4 isLow = vec4(notEqual(ivec4(mask) & ivec4(1, 2, 4, 8), ivec4(0)));
    vec4 isHigh = vec4(notEqual(ivec4(mask) & ivec4(16, 32, 64, 128), ivec4(0)));
    return (dot(low, isLow) + dot(high, isHigh)) / max(dot(low, vec4(1.0)) + dot(high, vec4(1.0)), 1e-4);
}

float oloTerrainLedgeGround(vec2 uv, float mip)
{
    return textureLod(u_TerrainHeightmap, oloTerrainHeightUV(uv, float(u_HeightmapResolution)), mip).r * u_WorldSizeAndHeightScale.z;
}

// Pieces for one patch edge: the height map's own spacing cannot hold a ledge. Only the
// edge's own points count, so the patches on both sides agree. Powers of two, so a vertex
// stays where it is when more are added. u_TerrainPatchMorph is (tile-local eye, -metres of
// edge per metre of distance) here; the shadow passes send no eye and stay at the finest.
float oloTerrainLedgeSegments(vec2 a, vec2 b)
{
    float height;
    int mask = oloTerrainUnpackLedges(height);
    if (mask == 0 || u_TerrainPatchMorph.w >= 0.0)
        return 1.0;
    vec2 mid = 0.5 * (a + b);
    if (max(oloTerrainRockShare(mid, mask), max(oloTerrainRockShare(a, mask), oloTerrainRockShare(b, mask))) < 0.1)
        return 1.0;
    vec2 size = u_WorldSizeAndHeightScale.xy;
    vec3 from = vec3(a.x * size.x, oloTerrainLedgeGround(a, 0.0), a.y * size.y);
    vec3 to = vec3(b.x * size.x, oloTerrainLedgeGround(b, 0.0), b.y * size.y);
    float target = max(0.055 * height, -u_TerrainPatchMorph.w * distance(0.5 * (from + to), u_TerrainPatchMorph.xyz));
    return exp2(clamp(round(log2(max(distance(from, to) / target, 1.0))), 0.0, 4.0));
}

// How far one size of beds stands out of the slope, in metres: a riser leans less than the
// slope, so it comes forward as it climbs, and the tread leads back.
float oloTerrainBedRelief(vec3 p, float bed, int seed, float run)
{
    OloTerrainBed b = oloTerrainBedAt(p, bed, seed);
    float forward = min(b.Height / b.Start, 1.0) * (1.0 - smoothstep(b.Start, 1.0, b.Height));
    return min(0.9 * b.Thickness * run, 0.32 * bed) * (forward - 0.45) + 0.40 * bed * (b.Block - 0.5);
}

// The level shift of a surface point, in world space; zero off the rock. `p` is absolute.
// Level, so that a point keeps its bed.
vec3 oloTerrainLedgeOffset(vec2 uv, vec3 p)
{
    float height;
    int mask = oloTerrainUnpackLedges(height);
    if (mask == 0 || u_TerrainPatchMorph.w >= 0.0) // Scene.cpp switches the shape on with w
        return vec3(0.0);
    float share = smoothstep(0.35, 0.75, oloTerrainRockShare(uv, mask));
    if (share <= 0.0)
        return vec3(0.0);
    // One fixed scale: a patch's own mip would part it from its neighbour.
    const float kRun = 8.0;
    vec2 d = kRun / max(u_WorldSizeAndHeightScale.xy, vec2(1.0));
    float mip = max(log2(d.x * float(u_HeightmapResolution)), 0.0);
    vec2 rise = vec2(oloTerrainLedgeGround(uv + vec2(d.x, 0.0), mip) - oloTerrainLedgeGround(uv - vec2(d.x, 0.0), mip),
                     oloTerrainLedgeGround(uv + vec2(0.0, d.y), mip) - oloTerrainLedgeGround(uv - vec2(0.0, d.y), mip)) / (2.0 * kRun);
    float slope = length(rise);
    float rim = min(min(uv.x, uv.y), min(1.0 - uv.x, 1.0 - uv.y));
    // Level rock has no face, and tiles meet at an unmoved edge.
    share *= smoothstep(0.45, 0.80, slope) * smoothstep(0.0, 4.0 * d.x, rim);
    if (share <= 0.0)
        return vec3(0.0);
    float run = min(1.0 / slope, 1.0);
    float bay = (oloTerrainValueNoise(p.xz / (2.6 * height) + 5.0) - 0.5) * 0.35 * height;
    float relief = bay - 0.35 * height * oloTerrainCleft(p, height) + oloTerrainBedRelief(p, height, 1, run) + oloTerrainBedRelief(p, 0.27 * height, 2, run);
    return vec3(-rise.x, 0.0, -rise.y) * (relief * share / slope);
}
#endif // OLO_TERRAIN_LEDGE_GEOMETRY

#endif // OLO_TERRAIN_LEDGE_SHAPE_GLSL
