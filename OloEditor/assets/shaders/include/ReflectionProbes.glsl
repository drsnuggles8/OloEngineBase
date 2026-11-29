// =============================================================================
// ReflectionProbes.glsl — distance-impostor reflection probes (issue #705).
//
// Per-pixel selection + raymarched parallax correction against each probe's
// radial-distance cubemap (Szirmay-Kalos et al., "Approximate Ray-Tracing on
// the GPU with Distance Impostors", Eurographics 2005 — re-derived). The
// ENCODING CONTRACT (units, miss sentinel, max-mips, march budget) lives in
// OloEngine/Renderer/ReflectionProbeDistanceField.h; the constants below
// mirror it and the CPU reference raymarch expression-for-expression.
//
// Usage (fragment stages only — the cluster lookup reads gl_FragCoord):
//   #define OLO_REFLECTION_PROBE_SAMPLERS
//   #include "include/ReflectionProbes.glsl"
//   ...
//   vec4 probe = oloSampleReflectionProbes(worldPos, N, R, lod, viewDepth);
//   prefiltered = mix(prefiltered, probe.rgb, probe.a);
//
// The two samplerCubeArray slots are declared SLOT-BASED on purpose (the
// DDGICommon.glsl shape): ReflectionProbeArray::BindForShading publishes them
// through HeapBinding::PublishTextureOffsetAndBind, which stages the heap
// offset AND always issues a real bind — so bindless-route and slot-route
// consumers both work without per-shader #ifdef branches.
// =============================================================================

#ifndef REFLECTION_PROBES_GLSL
#define REFLECTION_PROBES_GLSL

#ifdef OLO_REFLECTION_PROBE_SAMPLERS

// ---- Contract constants (mirror ReflectionProbeDistanceField.h) ----
#define OLO_PROBE_MARCH_ITERATIONS 8
#define OLO_PROBE_MARCH_TAPS 4
#define OLO_PROBE_REFINE_STEPS 6
#define OLO_PROBE_GAP_REFINE_STEPS 6
// Radians a hidden hit's radiance lookup steps back across the silhouette.
#define OLO_PROBE_INPAINT_MARGIN 0.02
// The ring search for a hidden hit's radiance (kProbeInpaintRingCount & co.).
#define OLO_PROBE_INPAINT_RING_COUNT 4
#define OLO_PROBE_INPAINT_AZIMUTHS 8
#define OLO_PROBE_INPAINT_FIRST_RING 0.03
#define OLO_PROBE_INPAINT_MATCH_ABS 0.1
#define OLO_PROBE_INPAINT_MATCH_REL 0.03
#define OLO_PROBE_INPAINT_MATCH_SLOPE 0.5
#define OLO_PROBE_INSIDE_BIAS_ABS 0.02
#define OLO_PROBE_INSIDE_BIAS_REL 0.01
// The silhouette-aware filter (#1834): the face size the footprint is read
// at, and the spread within which a footprint's four texels count as one
// surface (kProbeFilterAgreeAbs / Rel).
#define OLO_PROBE_DISTANCE_RESOLUTION 128
#define OLO_PROBE_FILTER_AGREE_ABS 0.05
#define OLO_PROBE_FILTER_AGREE_REL 0.125
#define OLO_PROBE_RESOLVE_TIE_DISTANCE 0.0001
// March-range slack: the crossing test carries the inside bias, so the plain
// |p0| + dMax bound ends a bias short of the crossing on head-on rays.
#define OLO_PROBE_MARCH_SLACK_REL 1.05
#define OLO_PROBE_MARCH_SLACK_ABS 0.1
#define OLO_PROBE_REJECT_REL_MARGIN 1.05
#define OLO_PROBE_REJECT_ABS_MARGIN 0.2
#define OLO_PROBE_REJECT_MIP 3.0
// 0.999 * kProbeDistanceFar (1000): stored distances at/above this are sky.
#define OLO_PROBE_MISS_THRESHOLD 999.0
// Start-point offset along the surface normal — keeps the march start
// strictly inside the captured surface (the shading point IS on it).
#define OLO_PROBE_NORMAL_OFFSET 0.05

// Slots mirror ShaderBindingLayout::TEX_REFLECTION_PROBE_* — published once
// per frame by ReflectionProbeArray::BindForShading.
layout(binding = 14) uniform samplerCubeArray u_ProbeRadianceArray; // prefilter chains (roughness mips)
layout(binding = 15) uniform samplerCubeArray u_ProbeDistanceArray; // radial d0 / d1 / d2 + max-mips, sampled NEAREST (#1804)

// Mirrors UBOStructures::ReflectionProbeUBO (and ReflectionProbeCull.comp).
struct OloReflectionProbe
{
    vec4 PositionRadius; // xyz = render-relative position, w = influence radius
    vec4 Params;         // x = blend distance, y = intensity, z = dMax, w = array layer
};

layout(std140, binding = 58) uniform ReflectionProbeData
{
    uvec4 u_ProbeCounts;      // x = probe count, y = cluster grid valid, z = clusterCountX, w = clusterCountY
    vec4 u_ProbeTileScale;    // xy = clusterCount / screenSize, z = clusterCountZ, w = unused
    vec4 u_ProbeDepthSlicing; // x = sliceScale, y = sliceBias, z = zNear, w = zFar
    OloReflectionProbe u_Probes[32];
};

layout(std430, binding = 53) readonly buffer ReflectionProbeGridBuf
{
    uint probeGrid[];
};

// Per-cluster probe bitmask for this fragment. Same tile/slice math as
// ForwardPlusCommon.glsl's fplusClusterIndex, driven from the probe UBO's own
// copy of the parameters so probes keep working when Forward+ is inactive.
uint oloProbeClusterMask(float viewDepth)
{
    if (u_ProbeCounts.y == 0u)
    {
        return 0xFFFFFFFFu; // no grid this frame — test every probe
    }
    uvec2 tileCoord = uvec2(gl_FragCoord.xy * u_ProbeTileScale.xy);
    tileCoord = min(tileCoord, uvec2(u_ProbeCounts.z - 1u, u_ProbeCounts.w - 1u));
    float z = max(viewDepth, 1e-4);
    int sliceCount = int(u_ProbeTileScale.z);
    int slice = int(floor(log2(z) * u_ProbeDepthSlicing.x + u_ProbeDepthSlicing.y));
    slice = clamp(slice, 0, sliceCount - 1);
    uint clusterIndex = (uint(slice) * u_ProbeCounts.w + tileCoord.y) * u_ProbeCounts.z + tileCoord.x;
    return probeGrid[clusterIndex];
}

// One texel's three layers. The array is sampled NEAREST (ReflectionProbeArray
// sets it on the texture), so this is the texel covering `d`, as the CPU
// reference's SampleLayersNearest reads it (#1804). The inpainting ring reads
// single texels; the march reads footprints (below).
vec3 oloProbeLayers(vec3 d, float layer)
{
    return textureLod(u_ProbeDistanceArray, vec4(d, layer), 0.0).rgb;
}

// One direction's 2x2 texel footprint (#1834), in textureGather order:
// (x0, y1), (x1, y1), (x1, y0), (x0, y0), with the bilinear weights. Each
// texel is read NEAREST at its own centre direction, not gathered: a centre is
// half a texel from every boundary, so the read is the same texel on every
// device, and a centre past the face edge lands on the adjacent face whether
// or not the API addresses cubes seamlessly. Mirrors SampleLayersFootprint.
struct OloProbeFootprint
{
    vec4 Front;  // d0 of the four texels
    vec4 Back;   // d1
    vec4 Behind; // d2
    vec4 Weights;
};

OloProbeFootprint oloProbeFootprint(vec3 d, float layer)
{
    // GL 4.6 table 8.19 as a basis: d = |ma| * (M + sc * S + tc * T).
    vec3 a = abs(d);
    vec3 M;
    vec3 S;
    vec3 T;
    if (a.x >= a.y && a.x >= a.z)
    {
        float s = d.x >= 0.0 ? 1.0 : -1.0;
        M = vec3(s, 0.0, 0.0);
        S = vec3(0.0, 0.0, -s);
        T = vec3(0.0, -1.0, 0.0);
    }
    else if (a.y >= a.z)
    {
        float s = d.y >= 0.0 ? 1.0 : -1.0;
        M = vec3(0.0, s, 0.0);
        S = vec3(1.0, 0.0, 0.0);
        T = vec3(0.0, 0.0, s);
    }
    else
    {
        float s = d.z >= 0.0 ? 1.0 : -1.0;
        M = vec3(0.0, 0.0, s);
        S = vec3(s, 0.0, 0.0);
        T = vec3(0.0, -1.0, 0.0);
    }
    float ma = dot(d, M);
    const float res = float(OLO_PROBE_DISTANCE_RESOLUTION);
    // Texel coordinates whose integer points are texel centres.
    vec2 texel = (0.5 * (vec2(dot(d, S), dot(d, T)) / ma + 1.0)) * res - 0.5;
    vec2 t0 = floor(texel);
    vec2 w = texel - t0;
    // Face coordinates sc, tc of the two centre columns and rows.
    vec2 c0 = (2.0 * (t0 + 0.5)) / res - 1.0;
    vec2 c1 = c0 + 2.0 / res;

    vec3 x0y1 = textureLod(u_ProbeDistanceArray, vec4(M + c0.x * S + c1.y * T, layer), 0.0).rgb;
    vec3 x1y1 = textureLod(u_ProbeDistanceArray, vec4(M + c1.x * S + c1.y * T, layer), 0.0).rgb;
    vec3 x1y0 = textureLod(u_ProbeDistanceArray, vec4(M + c1.x * S + c0.y * T, layer), 0.0).rgb;
    vec3 x0y0 = textureLod(u_ProbeDistanceArray, vec4(M + c0.x * S + c0.y * T, layer), 0.0).rgb;

    OloProbeFootprint f;
    f.Front = vec4(x0y1.x, x1y1.x, x1y0.x, x0y0.x);
    f.Back = vec4(x0y1.y, x1y1.y, x1y0.y, x0y0.y);
    f.Behind = vec4(x0y1.z, x1y1.z, x1y0.z, x0y0.z);
    f.Weights = vec4((1.0 - w.x) * w.y, w.x * w.y, w.x * (1.0 - w.y), (1.0 - w.x) * (1.0 - w.y));
    return f;
}

float oloProbeMin4(vec4 v)
{
    return min(min(v.x, v.y), min(v.z, v.w));
}
float oloProbeMax4(vec4 v)
{
    return max(max(v.x, v.y), max(v.z, v.w));
}

// The four texels describe one surface arrangement: every layer's spread is
// within max(abs, rel * nearest). Mirrors ProbeFootprintAgrees.
bool oloProbeFootprintAgrees(OloProbeFootprint f)
{
    vec3 lo = vec3(oloProbeMin4(f.Front), oloProbeMin4(f.Back), oloProbeMin4(f.Behind));
    vec3 hi = vec3(oloProbeMax4(f.Front), oloProbeMax4(f.Back), oloProbeMax4(f.Behind));
    return all(lessThanEqual(hi - lo, max(vec3(OLO_PROBE_FILTER_AGREE_ABS), lo * OLO_PROBE_FILTER_AGREE_REL)));
}

vec3 oloProbeBlendFootprint(OloProbeFootprint f)
{
    return vec3(dot(f.Front, f.Weights), dot(f.Back, f.Weights), dot(f.Behind, f.Weights));
}

// Classification of a ray point at radius r along a texel's three layers
// (d0, d1, d2 — the encoding contract, #1804). Mirrors ClassifyProbeRayPoint.
#define OLO_PROBE_KIND_FRONT 0
#define OLO_PROBE_KIND_GAP 1
#define OLO_PROBE_KIND_SOLID 2

int oloProbeClassifyLayers(float r, vec3 layers)
{
    float bias = max(OLO_PROBE_INSIDE_BIAS_ABS, r * OLO_PROBE_INSIDE_BIAS_REL);
    if (r < layers.x + bias)
    {
        return OLO_PROBE_KIND_FRONT;
    }
    if (r > layers.y + bias && r < layers.z + bias)
    {
        return OLO_PROBE_KIND_GAP;
    }
    return OLO_PROBE_KIND_SOLID;
}

// A ray point against a footprint (#1834). Where the texels agree, the
// blend's classification: a smooth surface reads smooth instead of in
// texel-sized steps. Across a silhouette distances are never blended (the
// blend is a solid shell where neither surface is, #1804): each texel
// classifies the point with its own layers and the weights vote, so the
// silhouette runs between texel centres. Solid wins at half the weight.
// Mirrors ClassifyProbeRayPointFiltered.
int oloProbeClassifyFootprint(float r, OloProbeFootprint f)
{
    if (oloProbeFootprintAgrees(f))
    {
        return oloProbeClassifyLayers(r, oloProbeBlendFootprint(f));
    }
    float bias = max(OLO_PROBE_INSIDE_BIAS_ABS, r * OLO_PROBE_INSIDE_BIAS_REL);
    vec4 front = vec4(lessThan(vec4(r), f.Front + bias));
    vec4 gap = (1.0 - front) * vec4(greaterThan(vec4(r), f.Back + bias)) * vec4(lessThan(vec4(r), f.Behind + bias));
    float frontWeight = dot(front, f.Weights);
    float gapWeight = dot(gap, f.Weights);
    float solidWeight = dot((1.0 - front) * (1.0 - gap), f.Weights);
    if (solidWeight >= 0.5)
    {
        return OLO_PROBE_KIND_SOLID;
    }
    return gapWeight > frontWeight ? OLO_PROBE_KIND_GAP : OLO_PROBE_KIND_FRONT;
}

// The layers a hit at surfaceRadius lies on: the blend where the texels
// agree, otherwise the texel with a layer closest to the surface radius, the
// heavier one on a tie. Mirrors ResolveProbeFootprintLayers.
vec3 oloProbeResolveFootprint(float surfaceRadius, OloProbeFootprint f)
{
    if (oloProbeFootprintAgrees(f))
    {
        return oloProbeBlendFootprint(f);
    }
    vec4 surfaceGap = min(abs(f.Front - surfaceRadius), min(abs(f.Back - surfaceRadius), abs(f.Behind - surfaceRadius)));
    int best = 0;
    float bestDistance = surfaceGap.x;
    for (int i = 1; i < 4; ++i)
    {
        bool closer = surfaceGap[i] < bestDistance - OLO_PROBE_RESOLVE_TIE_DISTANCE;
        bool tieButHeavier =
            abs(surfaceGap[i] - bestDistance) <= OLO_PROBE_RESOLVE_TIE_DISTANCE && f.Weights[i] > f.Weights[best];
        if (closer || tieButHeavier)
        {
            best = i;
            bestDistance = surfaceGap[i];
        }
    }
    return vec3(f.Front[best], f.Back[best], f.Behind[best]);
}

int oloProbeClassify(vec3 originProbeSpace, vec3 dir, float t, float layer)
{
    vec3 p = originProbeSpace + dir * t;
    float r = length(p);
    if (r <= 0.0)
    {
        return OLO_PROBE_KIND_FRONT; // the ray passes through the probe centre
    }
    return oloProbeClassifyFootprint(r, oloProbeFootprint(p, layer));
}

// Raymarch one probe's layered distance field. Mirrors the CPU reference
// (RaymarchProbeDistanceField): a ray point is solid in [d0, d1] or beyond
// d2 of its direction, free in front of d0 or in the d1..d2 gap. March t over
// (0, dMax + |p0|], bracket the first free->solid transition (searching for
// a thin occluder between free samples of different kinds), bisect, and
// return the hit direction and the radiance lookup direction: the last
// point seen in front of d0 for a hit the probe cannot see. Returns false on
// a miss (the ray leaves through sky, or hits a hidden surface without ever
// having seen the probe's side of its occluder).
bool oloProbeRaymarch(vec3 originProbeSpace, vec3 dir, float dMax, float layer, out vec3 hitDirection,
                      out vec3 radianceDirection)
{
    hitDirection = vec3(0.0);
    radianceDirection = vec3(0.0);
    float tMax = (dMax + length(originProbeSpace)) * OLO_PROBE_MARCH_SLACK_REL + OLO_PROBE_MARCH_SLACK_ABS;
    float stepT = tMax / float(OLO_PROBE_MARCH_ITERATIONS * OLO_PROBE_MARCH_TAPS);

    // The origin is classified first, and a free origin seeds the bracket
    // whatever the first coarse tap is. An origin that reads Solid counts as
    // free only if the first tap is: a shading point the probe cannot see,
    // and no gap explains, starts inside an occluder's radial cone, and
    // accepting the first solid sample there reports a bogus hit ON the
    // occluder's shell — leading solid samples are skipped instead (mirrors
    // the CPU reference).
    float tFree = -1.0;
    int freeKind = OLO_PROBE_KIND_FRONT;
    float tVisible = -1.0;
    float tSolid = -1.0;

    // One loop, one classification per iteration, one call site (#1834). The
    // nested coarse / gap / refine loops the CPU reference spells out unroll
    // into hundreds of inlined footprint reads, and the GL driver's compile of
    // the MSAA deferred lighting shader then needed over 6 GB. This visits the
    // same sample sequence as RaymarchProbeDistanceField: the origin (and,
    // from a solid origin, the first tap), the coarse taps, a gap bisection
    // between two free samples of different kinds, then the refinement.
    const int kPhaseOrigin = 0;
    const int kPhaseOriginRetry = 1;
    const int kPhaseCoarse = 2;
    const int kPhaseGap = 3;
    const int kPhaseRefine = 4;
    const int kCoarseSteps = OLO_PROBE_MARCH_ITERATIONS * OLO_PROBE_MARCH_TAPS;
    const int kMaxSamples = 2 + kCoarseSteps * (1 + OLO_PROBE_GAP_REFINE_STEPS) + OLO_PROBE_REFINE_STEPS;
    int phase = kPhaseOrigin;
    int coarse = 0; // coarse taps taken
    int steps = 0;  // bisection steps taken in the current gap or refine phase
    float lo = 0.0;
    float hi = 0.0;
    float tCoarse = 0.0; // the coarse tap that opened the gap search
    int kindCoarse = OLO_PROBE_KIND_FRONT;
    bool refined = false;
    for (int n = 0; n < kMaxSamples; ++n)
    {
        float t;
        if (phase == kPhaseOrigin)
        {
            t = 0.0;
        }
        else if (phase == kPhaseOriginRetry)
        {
            t = stepT;
        }
        else if (phase == kPhaseCoarse)
        {
            t = stepT * float(coarse + 1);
        }
        else if (phase == kPhaseGap)
        {
            t = 0.5 * (lo + hi);
        }
        else
        {
            t = 0.5 * (tFree + tSolid);
        }
        int kind = oloProbeClassify(originProbeSpace, dir, t, layer);

        if (phase == kPhaseOrigin || phase == kPhaseOriginRetry)
        {
            if (kind == OLO_PROBE_KIND_SOLID && phase == kPhaseOrigin)
            {
                phase = kPhaseOriginRetry;
                continue;
            }
            if (kind != OLO_PROBE_KIND_SOLID)
            {
                tFree = 0.0;
                freeKind = kind;
                if (kind == OLO_PROBE_KIND_FRONT)
                {
                    tVisible = 0.0;
                }
            }
            phase = kPhaseCoarse;
            continue;
        }

        if (phase == kPhaseCoarse)
        {
            if (kind == OLO_PROBE_KIND_SOLID)
            {
                if (tFree >= 0.0)
                {
                    tSolid = t;
                    phase = kPhaseRefine;
                    steps = 0;
                    continue;
                }
            }
            else if (tFree >= 0.0 && kind != freeKind)
            {
                // In front of d0 on one side, in the gap on the other: the
                // ray crossed an occluder's silhouette or went through a
                // thin one a coarse step jumped over.
                lo = tFree;
                hi = t;
                tCoarse = t;
                kindCoarse = kind;
                steps = 0;
                phase = kPhaseGap;
                continue;
            }
            else
            {
                tFree = t;
                freeKind = kind;
                if (kind == OLO_PROBE_KIND_FRONT)
                {
                    tVisible = t;
                }
            }
            if (++coarse == kCoarseSteps)
            {
                break; // no crossing within tMax: the ray leaves through sky
            }
            continue;
        }

        if (phase == kPhaseGap)
        {
            if (kind == OLO_PROBE_KIND_SOLID)
            {
                tSolid = t;
                tFree = lo;
                phase = kPhaseRefine;
                steps = 0;
                continue;
            }
            if (kind == freeKind)
            {
                lo = t;
            }
            else
            {
                hi = t;
            }
            if (++steps == OLO_PROBE_GAP_REFINE_STEPS)
            {
                // No thin occluder: the coarse tap stands.
                if (freeKind == OLO_PROBE_KIND_FRONT)
                {
                    tVisible = lo; // the edge of the shadow the ray enters
                }
                tFree = tCoarse;
                freeKind = kindCoarse;
                if (kindCoarse == OLO_PROBE_KIND_FRONT)
                {
                    tVisible = tCoarse;
                }
                phase = kPhaseCoarse;
                if (++coarse == kCoarseSteps)
                {
                    break;
                }
            }
            continue;
        }

        // Refinement of the bracket [tFree, tSolid].
        if (kind == OLO_PROBE_KIND_SOLID)
        {
            tSolid = t;
        }
        else
        {
            tFree = t;
            if (kind == OLO_PROBE_KIND_FRONT)
            {
                tVisible = t;
            }
        }
        if (++steps == OLO_PROBE_REFINE_STEPS)
        {
            refined = true;
            break;
        }
    }
    if (!refined)
    {
        return false;
    }

    vec3 hitPoint = originProbeSpace + dir * (0.5 * (tFree + tSolid));
    float hitRadius = length(hitPoint);
    if (hitRadius <= 0.0)
    {
        return false;
    }
    hitDirection = hitPoint / hitRadius;

    // Past the middle of a gap the hit is on the d2 surface, hidden from the
    // probe; otherwise it is on the d0 shell (or the occluder's far side).
    // The crossing sits a bias past its layer, so the bias comes off first.
    float hitSurfaceRadius = hitRadius - max(OLO_PROBE_INSIDE_BIAS_ABS, hitRadius * OLO_PROBE_INSIDE_BIAS_REL);
    vec3 layers = oloProbeResolveFootprint(hitSurfaceRadius, oloProbeFootprint(hitDirection, layer));
    bool occluded = layers.z > layers.y && hitSurfaceRadius > 0.5 * (layers.y + layers.z);

    // A crossing whose stored distance is the miss sentinel is the ray
    // leaving through SKY, not a surface hit — report a miss so the caller
    // falls back to the live global sky (mirrors the CPU reference).
    if ((occluded ? layers.z : layers.x) >= OLO_PROBE_MISS_THRESHOLD)
    {
        return false;
    }

    radianceDirection = hitDirection;
    bool inpainted = false;
    if (occluded)
    {
        // The hit surface itself, just outside the occluder: the nearest ring
        // direction whose front distance matches the hit (mirrors the CPU
        // reference).
        vec3 axis = abs(hitDirection.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        vec3 tangent = normalize(cross(hitDirection, axis));
        vec3 bitangent = cross(hitDirection, tangent);
        for (int ring = 0; ring < OLO_PROBE_INPAINT_RING_COUNT && !inpainted; ++ring)
        {
            float angle = OLO_PROBE_INPAINT_FIRST_RING * exp2(float(ring));
            // An oblique wall's distance changes with the angle off the hit.
            float tolerance =
                max(OLO_PROBE_INPAINT_MATCH_ABS, hitRadius * (OLO_PROBE_INPAINT_MATCH_REL + OLO_PROBE_INPAINT_MATCH_SLOPE * angle));
            for (int k = 0; k < OLO_PROBE_INPAINT_AZIMUTHS; ++k)
            {
                float phi = float(k) * (6.28318530718 / float(OLO_PROBE_INPAINT_AZIMUTHS));
                vec3 candidate = hitDirection * cos(angle) + (tangent * cos(phi) + bitangent * sin(phi)) * sin(angle);
                float candidateFront = oloProbeLayers(candidate, layer).x; // never a sky texel
                if (candidateFront < OLO_PROBE_MISS_THRESHOLD && abs(candidateFront - hitRadius) <= tolerance)
                {
                    radianceDirection = candidate;
                    inpainted = true;
                    break;
                }
            }
        }
    }
    if (occluded && !inpainted)
    {
        if (tVisible < 0.0)
        {
            return false; // never saw the probe's side of the occluder: nothing to show
        }
        vec3 visiblePoint = originProbeSpace + dir * tVisible;
        float visibleRadius = length(visiblePoint);
        if (visibleRadius <= 0.0)
        {
            return false;
        }
        // Step the lookup a fixed angle back across the occluder's silhouette
        // (mirrors the CPU reference): the visible point is one bisection step
        // from it, inside the radiance cube's filter footprint.
        vec3 visibleDirection = visiblePoint / visibleRadius;
        radianceDirection = visibleDirection;
        vec3 ahead = originProbeSpace + dir * (tVisible + stepT / 64.0);
        float aheadRadius = length(ahead);
        if (aheadRadius > 0.0)
        {
            vec3 drift = ahead / aheadRadius - visibleDirection;
            float driftLength = length(drift);
            if (driftLength > 1.0e-7)
            {
                radianceDirection = normalize(visibleDirection - drift * (OLO_PROBE_INPAINT_MARGIN / driftLength));
            }
        }
    }
    return true;
}

// Blended parallax-corrected specular radiance from every probe covering the
// shading point. Returns rgb = intensity-weighted radiance, a = coverage in
// [0,1] — the caller mixes toward the global prefilter map by (1 - a), which
// is the "falls back cleanly to sky" half of the #705 acceptance criteria.
//
//   worldPos    — render-relative world position (G-Buffer reconstruction)
//   N           — shading normal (world)
//   R           — unit reflection direction (world)
//   radianceLod — prefilter mip to sample (roughness * MAX_REFLECTION_LOD)
//   viewDepth   — positive view-space depth for the cluster lookup
vec4 oloSampleReflectionProbes(vec3 worldPos, vec3 N, vec3 R, float radianceLod, float viewDepth)
{
    uint count = min(u_ProbeCounts.x, 32u);
    if (count == 0u)
    {
        return vec4(0.0);
    }

    uint validBits = (count >= 32u) ? 0xFFFFFFFFu : ((1u << count) - 1u);
    uint mask = oloProbeClusterMask(viewDepth) & validBits;

    vec3 radianceSum = vec3(0.0);
    float weightSum = 0.0;

    while (mask != 0u)
    {
        int i = findLSB(mask);
        mask &= mask - 1u;

        OloReflectionProbe probe = u_Probes[i];
        vec3 toPoint = worldPos - probe.PositionRadius.xyz;
        float pointDistance = length(toPoint);
        float radius = probe.PositionRadius.w;
        if (pointDistance >= radius)
        {
            continue;
        }

        // Influence weight: 1 deep inside, fading to 0 across BlendDistance
        // at the sphere edge (m_BlendDistance finally consumed — it was
        // authored but unread before #705).
        float weight = clamp((radius - pointDistance) / probe.Params.x, 0.0, 1.0);
        if (weight <= 0.0)
        {
            continue;
        }

        // Cheap reject (max-mip = conservative upper bound): if even the
        // largest distance in the cone toward the point is closer than the
        // point, the probe cannot see it — occluded, skip before marching.
        // d2 (.b), not d0: a receiver in an occluder's gap (a wall behind a
        // pillar) is past d0 but in front of d2, and the march handles it
        // (#1804). d2 = d1 >= d0 where there is no gap, so this stays an upper
        // bound and can only admit more.
        float coneMax = textureLod(u_ProbeDistanceArray, vec4(toPoint, probe.Params.w), OLO_PROBE_REJECT_MIP).b;
        if (pointDistance > coneMax * OLO_PROBE_REJECT_REL_MARGIN + OLO_PROBE_REJECT_ABS_MARGIN)
        {
            continue;
        }

        vec3 origin = (worldPos + N * OLO_PROBE_NORMAL_OFFSET) - probe.PositionRadius.xyz;
        vec3 hitDirection;
        vec3 radianceDirection;
        if (!oloProbeRaymarch(origin, R, probe.Params.z, probe.Params.w, hitDirection, radianceDirection))
        {
            continue; // miss — this probe defers to the sky fallback
        }

        vec3 radiance = textureLod(u_ProbeRadianceArray, vec4(radianceDirection, probe.Params.w), radianceLod).rgb;
        radianceSum += radiance * probe.Params.y * weight;
        weightSum += weight;
    }

    if (weightSum <= 0.0)
    {
        return vec4(0.0);
    }
    return vec4(radianceSum / weightSum, min(weightSum, 1.0));
}

#endif // OLO_REFLECTION_PROBE_SAMPLERS

#endif // REFLECTION_PROBES_GLSL
