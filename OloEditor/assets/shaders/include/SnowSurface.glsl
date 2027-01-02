#ifndef OLO_SNOW_SURFACE_GLSL
#define OLO_SNOW_SURFACE_GLSL

// =============================================================================
// SnowSurface.glsl — what the snow on the ground looks like, from the state the
// game published (issue #2165). ONE evaluation for Terrain_PBR (Forward,
// Forward+) and Terrain_GBuffer (Deferred).
//
//   WHERE it lies   depth per cell, broken up by ground roughness, shed by steep
//                   rock. A patch has an outline, not a fade.
//   WHAT it is      powder, packed, groomed, tracked, ice or wet: a colour, a
//                   roughness and a relief each, mixed by the cell's shares and
//                   by whether the pixel lies in a run.
//   ITS SHAPE       tileable reliefs (OloEngine/Snow/SnowRelief.h) sampled with
//                   mip chains whose lost slope comes back as roughness, and the
//                   comb lines of a groomer, computed from the run map.
//
// Everything the deferred light pass needs travels in what the G-Buffer already
// has: colour, roughness, normal and the weight in RT3.a. Sparkle is derived
// from the roughness on every path (include/SnowLayer.glsl).
//
// Include after include/SnowLayer.glsl. Fragment stage only. Needs u_CameraPosition and
// u_RenderOrigin declared, and a perspective camera (u_SnowMapInfo.y is an angle).
// =============================================================================

#include "SnowSurfaceMap.glsl"

#ifdef OLO_BINDLESS
#define u_SnowRunMap OLO_HEAP_TEX_2D(4)          // TEX_AMBIENT
#define u_SnowReliefMap OLO_HEAP_TEX_2D_ARRAY(5) // TEX_EMISSIVE
#else
layout(binding = 4) uniform sampler2D u_SnowRunMap;         // lateral, half width, edge, seed (metres)
layout(binding = 5) uniform sampler2DArray u_SnowReliefMap; // slope xy, height, squared slope
#endif

// C++ twins: SnowRelief::kTileMetres and kMaxSlope (SnowSurfaceTest pins them).
const float OLO_SNOW_TILE_SOFT = 24.0;
const float OLO_SNOW_TILE_WIND = 16.0;
const float OLO_SNOW_TILE_TRACKS = 32.0;
const float OLO_SNOW_TILE_PITS = 8.0;
const float OLO_SNOW_MAX_SLOPE = 0.8;
// C++ twin: SnowSurfaceMap::kOutsideBlendCells.
const float OLO_SNOW_OUTSIDE_BLEND_CELLS = 3.0;

struct OloSnowGround
{
    float Depth;
    float Powder;
    float Wet;
    float Ice;
    float Groomed;
    float Worn;
    float Wind;
    float Canopy;
};

// Where on a slope the snow stays (issue #2173), for the simulation knows a depth per cell
// and no rib or gully. It spreads that depth and never adds to a bare place.
struct OloSnowPlace
{
    vec3 Footing; // the height map's normal: snow slides off by it. Nothing that changes with the camera's distance
    float Drift;  // 0 blown bare, 0.5 as much as fell, 1 filled
};

// Doublings of the depth from a bare rib to a full gully. Python twin: snow_cover in
// tools/kestrel-terrain/preview_form.py.
const float OLO_SNOW_DRIFT_DOUBLINGS = 4.6;

struct OloSnowSurface
{
    float Weight;
    vec3 Albedo;
    float Roughness;
    vec3 Normal;
    // Share of the ground's own small relief that is buried.
    float Buried;
    float Canopy;
};

float oloSnowOutsideDepth(float absY)
{
    float t = clamp((absY - u_SnowWindAndOutside.z) / max(u_SnowWindAndOutside.w - u_SnowWindAndOutside.z, 1e-3), 0.0, 1.0) * 7.0;
    int i = min(int(t), 6);
    float low = u_SnowOutsideDepth[i >> 2][i & 3];
    float high = u_SnowOutsideDepth[(i + 1) >> 2][(i + 1) & 3];
    return mix(low, high, t - float(i));
}

OloSnowGround oloSnowGroundAt(vec3 absPos, vec2 uv)
{
    vec2 cells = vec2(u_SnowMapU.w, u_SnowMapV.w);
    // Ground beyond the map has a depth by height only. The map's edge cells go on for
    // three cells past it and fade into that, so the border between them is no line.
    // Never on the map itself: a bare cell there is bare. C++ twin: SnowSurfaceMap::SampleDepth.
    vec2 beyond = max(max(-uv, uv - 1.0), vec2(0.0)) * cells;
    float inside = 1.0 - smoothstep(0.0, OLO_SNOW_OUTSIDE_BLEND_CELLS, length(beyond));
    vec4 cover = vec4(0.0);
    vec4 use = vec4(0.0);
    if (inside > 0.0)
    {
        cover = oloSnowCoverAt(uv * cells, cells, u_SnowMapInfo.x);
        use = oloSnowStateSpline(uv * cells, cells, 1.0);
    }
    if (inside < 1.0)
    {
        vec3 typical = u_SnowSurfaceShape2.yzw; // powder, wet, canopy
        float depth = oloSnowOutsideDepth(absPos.y);
        cover = mix(vec4(depth, typical.x, typical.y, 0.0), cover, inside);
        use = mix(vec4(0.0, 0.0, 0.5, typical.z * smoothstep(0.0, 0.3, depth)), use, inside);
    }
    return OloSnowGround(cover.x, cover.y, cover.z, cover.w, use.x, use.y, use.z, use.w);
}

// One relief at `p` metres, its tile's +x along `axis`. Returns the slope in
// world xz, the height in [0, 1] and the slope variance the mips averaged away.
vec4 oloSnowRelief(float layer, float tile, vec2 p, vec2 dx, vec2 dy, vec2 axis)
{
    vec2 side = vec2(-axis.y, axis.x);
    vec4 texel = textureGrad(u_SnowReliefMap, vec3(vec2(dot(p, axis), dot(p, side)) / tile, layer),
                             vec2(dot(dx, axis), dot(dx, side)) / tile, vec2(dot(dy, axis), dot(dy, side)) / tile);
    vec2 slope = texel.rg;
    float lost = max(texel.a - dot(slope, slope), 0.0);
    return vec4((axis * slope.x + side * slope.y) * OLO_SNOW_MAX_SLOPE, texel.b, lost * OLO_SNOW_MAX_SLOPE * OLO_SNOW_MAX_SLOPE);
}

// The same without the repeat. A small tile laid side by side shows as a grid of
// squares on smooth snow, so each patch of ground reads it from another place and
// neighbours cross-fade. `where` in [0, 1] is any slower noise: it draws the patches.
vec4 oloSnowReliefScattered(float layer, float tile, vec2 p, vec2 dx, vec2 dy, vec2 axis, float where)
{
    float patches = where * 9.0;
    float first = floor(patches);
    float blend = smoothstep(0.15, 0.85, patches - first);
    vec4 a = oloSnowRelief(layer, tile, p + tile * sin(vec2(3.0, 7.0) * first), dx, dy, axis);
    vec4 b = oloSnowRelief(layer, tile, p + tile * sin(vec2(3.0, 7.0) * (first + 1.0)), dx, dy, axis);
    return mix(a, b, blend);
}

// The signed distance from the run's centre line and its gradient per metre, at
// full precision. The filtering hardware places a sample to 1/256 of a texel,
// which is two centimetres here: half a comb line.
vec3 oloSnowRunLateral(vec2 uv)
{
    ivec2 size = textureSize(u_SnowRunMap, 0);
    vec2 texel = uv * vec2(size) - 0.5;
    ivec2 base = ivec2(floor(texel));
    vec2 f = texel - vec2(base);
    ivec2 last = size - 1;
    float a = texelFetch(u_SnowRunMap, clamp(base, ivec2(0), last), 0).r;
    float b = texelFetch(u_SnowRunMap, clamp(base + ivec2(1, 0), ivec2(0), last), 0).r;
    float c = texelFetch(u_SnowRunMap, clamp(base + ivec2(0, 1), ivec2(0), last), 0).r;
    float d = texelFetch(u_SnowRunMap, clamp(base + ivec2(1, 1), ivec2(0), last), 0).r;
    float perU = mix(b - a, d - c, f.y) * float(size.x);
    float perV = mix(c - a, d - b, f.x) * float(size.y);
    return vec3(mix(mix(a, b, f.x), mix(c, d, f.x), f.y), perU * u_SnowMapU.xy + perV * u_SnowMapV.xy);
}

// Between two runs the texels belong to different centre lines, and the distance read from them
// means nothing. A distance changes by a metre a metre, so the length of its gradient tells.
// SnowSurfaceMap::SampleRun does the same.
float oloSnowRunTrust(float gradient)
{
    return 1.0 - smoothstep(0.1, 0.35, abs(gradient - 1.0));
}

// The way people ski along the run here, as a vector of twice its angle: a track has no
// sign, and twice the angle can be averaged. xy is as long as the directions around agree,
// z says how much of a run there is to read one from.
//
// Between four texels the lateral distance has one gradient, and the next four have another:
// taken as it is, the direction jumps every texel (KESTREL: 4.9 m) where a run bends. Where two
// runs meet, the gradient means nothing (oloSnowRunTrust). This is a quadratic spline over the
// nine gradients around, those left out.
vec3 oloSnowRunTravel(vec2 uv)
{
    vec2 size = vec2(textureSize(u_SnowRunMap, 0));
    vec2 texel = uv * size - 0.5;
    vec2 base = floor(texel);
    vec2 f = texel - base;
    mat4 rows; // [z][x]: the four by four laterals around
    for (int z = 0; z < 2; ++z)
    {
        for (int x = 0; x < 2; ++x)
        {
            // The corner the four gathered texels share, so no rounding picks others.
            vec2 corner = clamp(base + vec2(2 * x, 2 * z), vec2(1.0), size - 1.0);
            vec4 four = textureGather(u_SnowRunMap, corner / size, 0);
            rows[2 * z][2 * x] = four.w;
            rows[2 * z][2 * x + 1] = four.z;
            rows[2 * z + 1][2 * x] = four.x;
            rows[2 * z + 1][2 * x + 1] = four.y;
        }
    }
    // At the map's edge both gathers of a pair took the same texels. Its last texel goes on beyond it.
    for (int i = 0; i < 4; ++i)
    {
        if (base.x < 1.0)
            rows[i][1] = rows[i][0];
        if (base.x > size.x - 3.0)
            rows[i][2] = rows[i][3];
    }
    if (base.y < 1.0)
        rows[1] = rows[0];
    if (base.y > size.y - 3.0)
        rows[2] = rows[3];
    vec3 wx = vec3(0.5 * (1.0 - f.x) * (1.0 - f.x), 0.75 - (f.x - 0.5) * (f.x - 0.5), 0.5 * f.x * f.x);
    vec3 wz = vec3(0.5 * (1.0 - f.y) * (1.0 - f.y), 0.75 - (f.y - 0.5) * (f.y - 0.5), 0.5 * f.y * f.y);
    vec3 sum = vec3(0.0);
    for (int z = 0; z < 3; ++z)
    {
        for (int x = 0; x < 3; ++x)
        {
            float a = rows[z][x];
            float b = rows[z][x + 1];
            float c = rows[z + 1][x];
            float d = rows[z + 1][x + 1];
            vec2 g = 0.5 * size.x * (b - a + d - c) * u_SnowMapU.xy + 0.5 * size.y * (c - a + d - b) * u_SnowMapV.xy;
            float len = length(g);
            float trust = wx[x] * wz[z] * oloSnowRunTrust(len);
            if (trust > 0.0)
            {
                g /= len;
                // Along the run, at right angles to the gradient: twice the angle is turned half round.
                sum += trust * vec3(g.y * g.y - g.x * g.x, -2.0 * g.x * g.y, 1.0);
            }
        }
    }
    return sum;
}

// A bank or groove of the given height and width across `distance`: its slope.
float oloSnowRidgeSlope(float across, float height, float width)
{
    float t = across / width;
    return -2.0 * t * height / width * exp(-t * t);
}

// GLSL twin of SnowSurfaceMap::Coverage.
float oloSnowCoverage(float depth, float halfCover, float noise01)
{
    float middle = max(halfCover, 1e-4) * mix(0.15, 1.85, clamp(noise01, 0.0, 1.0));
    return smoothstep(0.88, 1.12, depth / middle);
}

// `geoN` is the height map's normal, `layerN` the ground material's on top of it.
// `canopy` is how much of the pixel the far forest's crowns cover.
OloSnowSurface oloSnowSurfaceEvaluate(vec3 absPos, vec3 posDx, vec3 posDy, vec3 geoN, OloSnowPlace place, vec3 layerN, float layerAO, float canopy)
{
    OloSnowSurface result = OloSnowSurface(0.0, vec3(0.9), 0.8, layerN, 0.0, 0.0);
    vec2 uv = oloSnowMapUV(absPos.xz, u_SnowMapU, u_SnowMapV);
    OloSnowGround ground = oloSnowGroundAt(absPos, uv);
    result.Canopy = ground.Canopy;
    if (ground.Depth <= 0.0)
        return result;
    // A machine spreads what the wind piled up: on a groomed run lies what the simulation says.
    ground.Depth *= exp2(OLO_SNOW_DRIFT_DOUBLINGS * (place.Drift - 0.5) * (1.0 - smoothstep(0.23, 0.46, ground.Groomed)));
    float halfCover = u_SnowSurfaceShape.z;

    vec2 p = absPos.xz;
    vec2 dx = posDx.xz;
    vec2 dy = posDy.xz;
    float footprint = max(length(dx), length(dy));
    int detail = int(u_SnowMapInfo.z + 0.5);

    // Two scales of the same swells: 24 m, and 151 m turned well away from it.
    vec4 broad = oloSnowRelief(0.0, OLO_SNOW_TILE_SOFT * 6.3, p, dx, dy, vec2(-0.28, 0.96));
    vec4 soft = oloSnowReliefScattered(0.0, OLO_SNOW_TILE_SOFT, p, dx, dy, vec2(0.8, 0.6), broad.z);
    float swell = soft.z - 0.5;
    float wide = broad.z - 0.5;

    // Thin snow stays in the hollows the ground's own occlusion marks.
    float roughGround = 0.5 + 0.9 * swell + 1.3 * wide - 0.35 * (1.0 - layerAO);
    // Along the edge itself, a hand's breadth of the same noise: tufts and stones.
    vec4 fine = oloSnowReliefScattered(0.0, OLO_SNOW_TILE_SOFT * 0.13, p, dx, dy, vec2(0.51, -0.86), soft.z);
    if (ground.Depth < 4.0 * halfCover)
        roughGround += 0.5 * (fine.z - 0.5);
    // Never at the ends of its range: snow as deep as the clamped end asks for would lie
    // over the ground as one even grey film.
    roughGround = 0.5 + (roughGround - 0.5) / (1.0 + 2.0 * abs(roughGround - 0.5));
    // Between the two slopes the snow holds in places and has slid off in others. Rock
    // stands out of it with an outline: a share of snow over the whole face is a grey smear.
    float footing = 0.9 * swell + 0.9 * wide + 0.45 * (fine.z - 0.5);
    footing = 0.5 + footing / (1.0 + 2.0 * abs(footing)); // inside (0, 1)
    float holds = mix(u_SnowSurfaceShape.y, u_SnowSurfaceShape.x, footing);
    float outline = min(0.012 + 0.03 * smoothstep(0.3, 3.0, footprint), 0.25 * max(u_SnowSurfaceShape.x - u_SnowSurfaceShape.y, 0.0) + 1e-4);
    float shed = smoothstep(holds - outline, holds + outline, place.Footing.y);
    // From kilometres away a rock face is more ledges than a pixel can show, and they hold
    // snow. Bare it is a black speckled hole in a white mountain. By the size of a pixel at this
    // distance, never by derivatives: they depend on the angle, and explode at a silhouette.
    float pixel = distance(absPos, u_CameraPosition + u_RenderOrigin) * u_SnowMapInfo.y;
    shed = max(shed, 0.5 * smoothstep(0.8, 2.5, pixel));
    result.Weight = oloSnowCoverage(ground.Depth, halfCover, roughGround) * shed * (1.0 - canopy);
    if (result.Weight <= 0.0)
        return result;

    // ---- Which snow -------------------------------------------------------
    // A run ends with the map: its edge texels must not go on beyond it.
    bool onMap = all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)));
    vec4 run = vec4(0.0, 0.0, -1.0e6, 0.0); // further than any texel's rounding below
    if (u_SnowMapInfo.w > 0.5 && onMap)
    {
        // At its texel centres: the texture repeats, and the far side's runs are not here.
        vec2 halfTexel = 0.5 / vec2(textureSize(u_SnowRunMap, 0));
        run = textureLod(u_SnowRunMap, clamp(uv, halfTexel, 1.0 - halfTexel), 0.0);
    }
    // SnowSurfaceMap::SampleRun explains the two distances.
    float runDiagonal = u_SnowMapInfo.w > 0.5 ? 1.41421356 / (length(u_SnowMapU.xy) * u_SnowMapInfo.w) : 1.0;
    float runKink = max(runDiagonal - abs(run.x), 0.0);
    if (runKink > 0.0 && run.z > -runDiagonal && run.z < 0.5 * runDiagonal)
    {
        // Four texels of one seed are one run, and this is its end: nothing to distrust.
        vec2 runSize = vec2(textureSize(u_SnowRunMap, 0));
        vec4 seeds = textureGather(u_SnowRunMap, clamp(floor(uv * runSize - 0.5) + 1.0, vec2(1.0), runSize - 1.0) / runSize, 3);
        if (max(max(seeds.x, seeds.y), max(seeds.z, seeds.w)) - min(min(seeds.x, seeds.y), min(seeds.z, seeds.w)) > 1e-3)
            runKink *= oloSnowRunTrust(length(oloSnowRunLateral(uv).yz));
    }
    float edge = min(run.y - abs(run.x), run.z + runKink * runKink / (2.0 * runDiagonal));
    float inRun = smoothstep(-0.4, 0.4, edge + 0.7 * swell);
    // A cell is far wider than its run, and the spline smooths its neighbours into it, so a
    // fully groomed run reads as a half. The run map knows the place; the cell only has to say
    // that the combed snow still lies open. A cell the crew left out, between two it groomed,
    // reads 2/9: none. A negative seed: no machine works here.
    float groomed = run.w >= 0.0 ? smoothstep(0.23, 0.46, ground.Groomed) * inRun : 0.0;
    if (u_SnowCombFront.w > 0.0 && groomed > 0.0 && abs(run.w - u_SnowCombFront.w) < 0.002)
    {
        // A machine combs this run (SnowSurfaceMap::SetCombFront). Ahead of it nothing is combed yet, and
        // beside its own lane the crews behind it follow.
        vec2 from = absPos.xz - u_SnowCombFront.xy;
        vec2 heading = vec2(sin(u_SnowCombFront.z), cos(u_SnowCombFront.z));
        float ahead = dot(from, heading) + 1.6 * max(abs(from.x * heading.y - from.y * heading.x) - 1.2, 0.0);
        groomed *= 1.0 - smoothstep(-0.1, 0.1, ahead) * (1.0 - smoothstep(110.0, 150.0, length(from)));
    }
    // A lift's track, two more in the seed: everybody goes up in the same metre or two, so it
    // is firm whatever lies on the cell around it.
    float trodden = smoothstep(1.2, 1.9, run.w) * inRun;
    groomed *= 1.0 - trodden;
    // For the same reason what was skied was mostly the run.
    float worn = ground.Worn * mix(0.3, 1.0, inRun) * (1.0 - trodden);
    float powder = ground.Powder * (1.0 - groomed) * (1.0 - worn) * (1.0 - trodden);
    float wind = ground.Wind * (1.0 - groomed) * (1.0 - trodden) * (1.0 - 0.8 * worn) * (1.0 - 0.7 * powder);
    float wet = ground.Wet;
    // Ice shows in patches, more of them as its share grows.
    float ice = ground.Ice <= 0.0 ? 0.0
                                  : smoothstep(1.0 - ground.Ice - 0.12, 1.0 - ground.Ice + 0.12,
                                               clamp(0.5 + 0.8 * swell + 0.9 * wide, 0.02, 0.98)) *
                                        (1.0 - 0.6 * powder);

    vec4 look = u_SnowLook[1];
    look = mix(look, u_SnowLook[0], powder);
    look = mix(look, u_SnowLook[2], max(groomed, trodden));
    look = mix(look, u_SnowLook[3], worn * (1.0 - 0.5 * groomed));
    look = mix(look, u_SnowLook[4], ice);
    look = mix(look, u_SnowLook[5], wet);
    vec3 albedo = look.rgb * (1.0 + 0.05 * wide + 0.03 * swell);
    float roughness = look.a;

    // ---- Its shape --------------------------------------------------------
    vec2 slope = vec2(0.0);
    float lost = 0.0;
    if (detail > 0)
    {
        float softness = mix(0.55, 1.0, powder) * (1.0 - 0.85 * max(groomed, trodden)) * mix(u_SnowLookRelief[0].y, u_SnowLookRelief[0].x, powder);
        // Every tile goes before its repeat is small enough on screen to read as a grid of
        // squares, and the swells calm down with distance. Not too much: in a low sun they are
        // the only shape a snowfield has.
        float fineShare = 0.80 * (1.0 - smoothstep(0.02, 0.08, footprint));
        float softShare = mix(1.5, 0.70, smoothstep(0.05, 0.50, footprint));
        slope += softness * (softShare * soft.xy + 1.3 * broad.xy + fineShare * fine.xy);
        // The squares of the strengths above, near ones: what the distance takes off comes back as roughness.
        lost += softness * softness * (2.25 * soft.w + 1.69 * broad.w + 0.64 * fine.w);
        // A hand's breadth: without it fresh snow at one's feet has no surface at all.
        if (detail > 1 && footprint < 0.12)
        {
            vec4 grain = oloSnowReliefScattered(0.0, OLO_SNOW_TILE_SOFT * 0.021, p, dx, dy, vec2(-0.77, 0.64), fine.z);
            // Gone before its half-metre tile is small enough on screen to read as a weave.
            float near = 1.0 - smoothstep(0.012, 0.045, footprint);
            slope += 0.40 * softness * near * grain.xy;
            lost += 0.16 * softness * softness * grain.w;
        }

        float gusts = wind * u_SnowLookRelief[0].y;
        if (gusts > 0.02)
        {
            vec4 r = oloSnowReliefScattered(1.0, OLO_SNOW_TILE_WIND, p, dx, dy, u_SnowWindAndOutside.xy, broad.z);
            slope += gusts * (1.0 - smoothstep(0.04, 0.2, footprint)) * r.xy;
            lost += gusts * gusts * r.w;
        }

        float melt = max(wet * u_SnowLookRelief[1].y, 0.35 * ice * u_SnowLookRelief[1].x);
        if (melt > 0.02 && detail > 1)
        {
            vec4 r = oloSnowReliefScattered(3.0, OLO_SNOW_TILE_PITS, p, dx, dy, vec2(0.6, 0.8), soft.z);
            slope += melt * (1.0 - smoothstep(0.03, 0.15, footprint)) * r.xy;
            lost += melt * melt * r.w;
            albedo *= 1.0 - 0.10 * melt * (1.0 - r.z);
        }

        vec3 lateral = vec3(run.x, 0.0, 0.0);
        bool combed = groomed > 0.02 && footprint < 5.0;
        if (inRun > 0.01 && combed)
            lateral = oloSnowRunLateral(uv);
        float lateralLength = length(lateral.yz);

        vec3 along = vec3(0.0, 0.0, -1.0); // oloSnowRunTravel, read once at most
        float chop = worn * u_SnowLookRelief[0].w * (1.0 - 0.5 * groomed);
        if (chop > 0.02)
        {
            // Which way people ski here: along the run inside one, down the slope elsewhere.
            // As twice the angle, so the two pass over into each other; the run takes over
            // across its edge.
            vec2 down = geoN.xz + vec2(1e-4, 0.0);
            vec2 travel = vec2(down.x * down.x - down.y * down.y, 2.0 * down.x * down.y) / dot(down, down);
            if (inRun > 0.01)
            {
                along = oloSnowRunTravel(uv);
                travel = mix(travel, along.xy / max(along.z, 1e-4), inRun * smoothstep(0.05, 0.3, along.z));
            }
            // A tile turned by a direction that changes across the ground would
            // smear. Two fixed directions out of eight, cross-faded, do not.
            // They go half round, and the ninth is the first again: same tile, same place.
            float turn = atan(travel.y, travel.x + 1e-5) * 1.2732395 + 4.0; // 4 / pi: eight to the whole turn of twice the angle
            float first = floor(turn);
            float blend = smoothstep(0.25, 0.75, turn - first);
            float way0 = mod(first, 8.0);
            float way1 = mod(first + 1.0, 8.0);
            float angle0 = (way0 - 4.0) / 2.5464791; // 8 / pi
            float angle1 = (way1 - 4.0) / 2.5464791;
            // Neighbours read the tile from two places. The place belongs to the direction, not
            // to its turn in this pair: the second of one pair is the first of the next, and must
            // look the same there.
            float place0 = 11.3 * mod(way0, 2.0);
            float place1 = 11.3 - place0;
            // The tile's tracks run along its +y, which is `side` of the axis.
            vec4 r0 = oloSnowRelief(2.0, OLO_SNOW_TILE_TRACKS, p + place0, dx, dy, vec2(sin(angle0), -cos(angle0)));
            vec4 r1 = oloSnowRelief(2.0, OLO_SNOW_TILE_TRACKS, p + place1, dx, dy, vec2(sin(angle1), -cos(angle1)));
            vec4 r = mix(r0, r1, blend);
            slope += chop * r.xy;
            lost += chop * chop * r.w;
            // Snow thrown out of a track is bright, the scraped bed is not.
            albedo *= 1.0 + 0.16 * chop * (r.z - 0.6);
        }

        if (trodden > 0.02)
        {
            // Packed snow between higher, untouched snow: seen from afar as a faint grey line.
            albedo *= 1.0 - 0.07 * trodden;
            vec3 across = footprint < 1.0 ? oloSnowRunLateral(uv) : vec3(0.0);
            float len = length(across.yz);
            if (len > 0.5)
            {
                vec2 aside = across.yz / len;
                float width = abs(dot(dx, aside)) + abs(dot(dy, aside));
                // Each rider's two skis run in two grooves; on a T-bar two stand side by side.
                float rider = abs(across.x) - (run.y > 0.9 ? 0.42 : 0.0);
                float groove = abs(rider) - 0.11;
                float turned = (rider < 0.0 ? -1.0 : 1.0) * (across.x < 0.0 ? -1.0 : 1.0);
                slope += aside * (turned * trodden * oloSnowRidgeSlope(groove, -0.018, 0.05) * (1.0 - smoothstep(0.03, 0.12, width)));
                // The snow beside it stands higher.
                slope -= aside * (sign(across.x) * trodden * oloSnowRidgeSlope(edge + 0.15, 0.10, 0.30) * (1.0 - smoothstep(0.2, 0.8, width)));
            }
        }

        if (combed && lateralLength > 0.5)
        {
            vec2 across = lateral.yz / lateralLength;
            float width = abs(dot(dx, across)) + abs(dot(dy, across));
            // All of it is gone before `combed` ends, its roughness too.
            float relief = groomed * u_SnowLookRelief[0].z * (1.0 - smoothstep(2.0, 5.0, footprint));
            // Comb lines, until a pixel spans one; then only their roughness.
            float spacing = u_SnowSurfaceShape2.x;
            float seen = 1.0 - smoothstep(0.25, 0.6, width / spacing);
            float comb = 0.42 * relief;
            slope += across * (comb * seen * cos(6.2831853 * lateral.x / spacing));
            lost += 0.5 * comb * comb * (1.0 - seen * seen);
            // Where two passes meet a low ridge stays, and every other pass was
            // combed the other way, which is what stripes a run from far off.
            float lane = lateral.x / u_SnowSurfaceShape.w + run.w;
            float toSeam = (fract(lane + 0.5) - 0.5) * u_SnowSurfaceShape.w;
            slope += across * (relief * clamp(0.55 + 2.2 * swell, 0.0, 1.0) * oloSnowRidgeSlope(toSeam, 0.024, 0.16) * (1.0 - smoothstep(0.08, 0.3, width)));
            albedo *= 1.0 + 0.05 * relief * (mod(floor(lane + 0.5), 2.0) * 2.0 - 1.0) * (1.0 - smoothstep(1.2, 3.5, footprint));
            // The bank the blade leaves along the edge. Not where another run begins: there it
            // would come and go with the texels that know only one of the two.
            if (edge < 3.0 + width)
                relief *= smoothstep(0.55, 0.9, along.z < 0.0 ? oloSnowRunTravel(uv).z : along.z);
            slope -= across * (sign(lateral.x) * relief * oloSnowRidgeSlope(edge + 0.2, 0.20, 0.55) * (1.0 - smoothstep(0.3, 1.2, width)));
            // Its shaded foot outlines the run from further off, where the slope no longer shows.
            float foot = (edge - 0.2) / (0.7 + 0.5 * width);
            albedo *= 1.0 - 0.14 * relief * exp(-foot * foot);
        }
    }

    // Deep snow buries the ground's small relief. It does NOT level the mountain:
    // the height map's own normal stays, which is what keeps far slopes readable.
    result.Buried = clamp(ground.Depth / 0.35, 0.0, 1.0);
    vec3 base = normalize(mix(layerN, geoN, result.Buried));
    vec3 tilt = vec3(slope.x, 0.0, slope.y);
    result.Normal = normalize(base - (tilt - base * dot(tilt, base)));
    result.Albedo = clamp(albedo, 0.0, 0.97);
    // The slope a pixel averages away widens the highlight.
    float alpha = roughness * roughness;
    result.Roughness = clamp(sqrt(sqrt(alpha * alpha + min(2.0 * lost, 0.5))), 0.05, 1.0);
    return result;
}

#endif // OLO_SNOW_SURFACE_GLSL
