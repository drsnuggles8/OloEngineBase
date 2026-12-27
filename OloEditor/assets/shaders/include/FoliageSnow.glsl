#ifndef OLO_FOLIAGE_SNOW_GLSL
#define OLO_FOLIAGE_SNOW_GLSL

// =============================================================================
// FoliageSnow.glsl — snow in the trees (issue #2165), ONE definition for the
// authored mesh, the flat card and the impostor, forward and deferred.
//
// WHERE SNOW LIES is the visible side's own normal: up holds snow, a side or an
// underside does not. All three representations have that normal (the impostor
// atlas baked it, turned to its capture camera by the same rule), which is why a
// tree keeps its snow through every hand-over with nothing extra baked.
// HOW MUCH is the canopy load the game published for the plant's place.
//
// Stone (a layer that does not follow the forest) has no boughs for snow to clump on:
// there it settles by slope alone, on every ledge flat enough to hold it.
//
// No extra draw and no extra block: the map's frame rides FoliageParams.
// Include after FoliageParams.glsl.
// =============================================================================

#include "SnowSurfaceMap.glsl"
#include "WetShine.glsl"

float oloFoliageSnowHash(ivec3 p)
{
    uvec3 q = uvec3(p) * uvec3(1597334673u, 3812015801u, 2798796415u);
    uint h = (q.x ^ q.y ^ q.z) * 1597334673u;
    return float((h ^ (h >> 16)) & 0xFFFFu) / 65535.0;
}

float oloFoliageSnowNoise(vec3 p)
{
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    vec4 near = vec4(oloFoliageSnowHash(i), oloFoliageSnowHash(i + ivec3(1, 0, 0)), oloFoliageSnowHash(i + ivec3(0, 1, 0)),
                     oloFoliageSnowHash(i + ivec3(1, 1, 0)));
    vec4 far = vec4(oloFoliageSnowHash(i + ivec3(0, 0, 1)), oloFoliageSnowHash(i + ivec3(1, 0, 1)),
                    oloFoliageSnowHash(i + ivec3(0, 1, 1)), oloFoliageSnowHash(i + ivec3(1, 1, 1)));
    vec4 z = mix(near, far, f.z);
    vec2 y = mix(z.xy, z.zw, f.y);
    return mix(y.x, y.y, f.x);
}

// How thickly snow clumps at a point of a plant, 0 to 1: pads on the boughs, and the
// frost on single twigs. `pixel` is the pixel's size on the plant in metres; what it
// cannot resolve goes to the mean instead of flickering.
float oloFoliageSnowClump(vec3 plantPos, float pixel)
{
    // Wider than tall and drooping outwards, as boughs are: round pads turn a far tree
    // into a spotted one, level ones into a striped one.
    vec3 bough = vec3(plantPos.x, plantPos.y + 0.45 * length(plantPos.xz), plantPos.z) * vec3(0.8, 1.25, 0.8);
    float pads = mix(oloFoliageSnowNoise(bough), 0.5, smoothstep(0.12, 0.50, pixel));
    float frost = mix(oloFoliageSnowNoise(plantPos * 6.3 + 17.0), 0.5, smoothstep(0.35, 1.0, pixel * 6.3));
    return smoothstep(0.24, 0.76, 0.4 * pads + 0.6 * frost);
}

// Lumps a few boughs wide, for a crown too far off to show its pads. 0 to 1, mean 0.5.
float oloFoliageSnowLump(vec3 plantPos, vec2 foot)
{
    float pixel = length(fwidth(plantPos));
    float lump = oloFoliageSnowNoise(plantPos * vec3(0.42, 0.55, 0.42) + vec3(foot.x, 0.0, foot.y));
    return mix(smoothstep(0.25, 0.75, lump), 0.5, smoothstep(0.7, 2.0, pixel));
}

// FoliageLayer::FollowsForest off: rock, not a plant.
bool oloFoliageSnowOnStone()
{
    return u_ImpostorAnchor.w > 0.5;
}

// What rain makes shine here (issue #2266): a rock, hardly a plant, and not the snow on either.
float oloFoliageWetShine(float snowCover)
{
    return oloWetShineUnderSnow(oloFoliageSnowOnStone() ? OLO_WET_SHINE_ROCK : OLO_WET_SHINE_SOAKED, snowCover);
}

// Load in [0, 1] at a plant whose foot is at absolute world `absXZ`. 0 when no
// map is published.
float oloFoliageSnowLoad(vec2 absXZ)
{
    if (u_FoliageSnowTree.a <= 0.0)
        return 0.0;
    return u_FoliageSnowTree.a * oloSnowCanopyLoad(absXZ, u_FoliageSnowMapU, u_FoliageSnowMapV);
}

// `faceN` is the normal of the side the eye sees (oloFoliageFaceNormal), before
// any normal map; only stone reads `mappedN`, the normal after it. By its height alone here, so a test can integrate it.
float oloFoliageSnowCoverFromUp(float load, float up, float clump)
{
    float held = smoothstep(-0.05, 0.90, up);
    // A dusting whitens clumps on the flattest boughs. Even a full load leaves dark
    // needles between its clumps: a crown that turns solid white reads as a cone.
    float start = mix(1.45, 0.52, load);
    return 0.92 * smoothstep(0.0, 0.10, load) * smoothstep(0.02, 0.30, held) *
           smoothstep(start - 0.22, start + 0.22, held + 0.9 * (clump - 0.5));
}

// Snow on stone by the height of its normal, normal map included: the first dusting keeps
// to the level ledges, a deep winter leaves only what is steeper than about 50 degrees bare.
float oloStoneSnowCoverFromUp(float load, float up, float drift)
{
    float hold = mix(1.02, 0.62, load);
    return smoothstep(0.0, 0.10, load) * smoothstep(hold - 0.09, hold + 0.09, up + 0.16 * (drift - 0.5));
}

// Where wind left a little more or less of it, 0 to 1, a metre or two across.
float oloStoneSnowDrift(vec3 plantPos, float pixel)
{
    return mix(oloFoliageSnowNoise(plantPos * 0.7 + 5.0), 0.5, smoothstep(0.5, 1.4, pixel));
}

// `plantPos` is the point relative to the plant's foot, in metres, so clumps stay
// on their bough. `snowCatch` is 1 unless a leaf map says otherwise.
float oloFoliageSnowCover(float load, vec3 faceN, vec3 V, vec3 plantPos, float snowCatch, vec3 mappedN)
{
    float pixel = length(fwidth(plantPos)); // before any branch
    if (load <= 0.004)
        return 0.0;
    if (oloFoliageSnowOnStone())
        return oloStoneSnowCoverFromUp(load, mappedN.y, oloStoneSnowDrift(plantPos, pixel));
    // Fades out where the side turns edge-on, so nothing pops as a card turns over.
    float facing = smoothstep(0.0, 0.12, dot(faceN, V));
    // The map moves snow onto the twigs that hold it. It must not take any away: a leaf
    // atlas catches about 0.36 on average, and the impostor, which has no such map,
    // would then stand whiter than the same tree near by.
    float share = snowCatch >= 1.0 ? 1.0 : mix(0.5, 1.9, snowCatch);
    return min(share * oloFoliageSnowCoverFromUp(load, faceN.y, oloFoliageSnowClump(plantPos, pixel)), 0.92) * facing;
}

// The same for one texel of a distance impostor, which holds many sides at once: its
// baked normal is their mean, and `normalLength`, the length the averaging left of it,
// says how far they spread. By the mean alone a crown seen from above turns solid white.
float oloFoliageSnowCoverSpread(float load, vec3 meanN, float normalLength, vec3 V, vec3 plantPos)
{
    float pixel = length(fwidth(plantPos)); // before any branch
    if (load <= 0.004)
        return 0.0;
    float kept = clamp(normalLength, 0.0, 1.0);
    float spread = sqrt((1.0 - kept * kept) / 3.0) * 0.35; // less than its full variance: frame blending shortens it too
    if (oloFoliageSnowOnStone())
    {
        float drift = oloStoneSnowDrift(plantPos, pixel);
        float sides = 2.0 * spread; // stone shows its ledges, so more of the spread
        return (oloStoneSnowCoverFromUp(load, meanN.y - sides, drift) + oloStoneSnowCoverFromUp(load, meanN.y, drift) +
                oloStoneSnowCoverFromUp(load, meanN.y + sides, drift)) / 3.0;
    }
    float up = meanN.y * kept;
    float clump = oloFoliageSnowClump(plantPos, pixel);
    float facing = smoothstep(0.0, 0.12, dot(meanN, V));
    float cover = (oloFoliageSnowCoverFromUp(load, up - spread, clump) + oloFoliageSnowCoverFromUp(load, up, clump) +
                   oloFoliageSnowCoverFromUp(load, up + spread, clump)) / 3.0;
    // A pixel that holds many boughs has one level normal, which holds no snow, and a forest
    // seen from the side lost its winter as it receded. There the crown's own share is the
    // least it shows, still in patches: the plain mean would turn it one flat grey.
    float share = oloSnowMeanTreeCover(load) * mix(0.2, 1.8, clump);
    return facing * max(cover, share * smoothstep(0.25, 0.70, pixel));
}

void oloFoliageSnowApply(float cover, float load, inout vec3 albedo, inout vec3 normal, inout float roughness, inout float thickness)
{
    // Sun behind a loaded crown meets the snow on every bough before it gets here.
    thickness *= 1.0 - 0.75 * load;
    if (cover <= 0.0)
        return;
    albedo = mix(albedo, u_FoliageSnowTree.rgb, cover);
    roughness = mix(roughness, 0.88, cover);
    // Snow rounds off the needles under it and stops the light through them.
    normal = normalize(mix(normal, normalize(normal + vec3(0.0, 0.7, 0.0)), 0.6 * cover));
    thickness *= 1.0 - 0.85 * cover;
}

#endif // OLO_FOLIAGE_SNOW_GLSL
