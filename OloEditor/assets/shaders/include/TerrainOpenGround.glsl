// =============================================================================
// Open ground from about a hundred metres to the horizon (issue #2173).
//
// The material layers are photographs of a few square metres. Past a hundred metres
// they average out to one colour, and a slope then shows nothing but its shading.
// Here the ground gets what an alpine slope has at that distance:
//
//   WHAT GROWS WHERE  a map per terrain, by rules measured on the real mountain: how
//                     dry the turf is, and the shares of heath, loose stones and
//                     cattle tracks. Rock and debris come from the form's shares; on
//                     them the last channel is the streaks that run down the slope.
//   ITS GRAIN         a tile of real turf, shrub cushions and broken stones, once as
//                     it is and once turned and 4.3 times finer. A share is cut out of
//                     a field that holds its own rank, so whole cushions and whole
//                     stones appear, as many as the share asks for, with an edge.
//   ITS SHAPE         the slopes of the same tussocks, cushions and stones, and the sky
//                     they take from each other: a stone lies in a dark gap, not on paint.
//
// Every size of detail fades into its mean where a pixel covers it, so the ground
// has the same colour at every distance.
//
// Shared by Terrain_PBR.glsl and Terrain_GBuffer.glsl. It knows nothing of the layers
// or of the virtual texture: it takes the place of what they produced. Include after,
// in the fragment stage:
//   - include/TerrainParamsBlock.glsl (binding 10),
//   - the samplers u_TerrainSharesMap, u_TerrainCoverMap, u_TerrainGroundDetail and
//     u_TerrainAlbedoArray, whose layer u_TerrainOpenGround.w is the turf up close.
// With OLO_TERRAIN_NO_OPEN_GROUND defined the material layers stay at every distance and
// u_TerrainCoverMap and u_TerrainGroundDetail need not exist.
//
// Python twin: open_ground in tools/kestrel-terrain/preview_form.py, which draws the
// previews. C++ twin of the parts a test pins: Terrain/TerrainOpenGround.h.
// =============================================================================

#ifndef OLO_TERRAIN_OPEN_GROUND_GLSL
#define OLO_TERRAIN_OPEN_GROUND_GLSL

#ifdef OLO_TERRAIN_NO_OPEN_GROUND

bool oloTerrainLayersSeen(float viewDistance)
{
    return true;
}

void oloTerrainApplyOpenGround(vec3 place, vec2 placeDx, vec2 placeDy, vec2 uv, vec2 uvDx, vec2 uvDy, float viewDistance,
                               vec3 localNormal, mat3 normalMatrix, inout vec3 albedo, inout vec3 normal,
                               inout float roughness, inout float metallic, inout float ao, inout vec3 footing,
                               inout float stand)
{
}

#else

const float OPEN_GROUND_TILE = 204.8;       // metres one tile covers
const float OPEN_GROUND_FINER = 4.3;        // the second reading of the same tile
const float OPEN_GROUND_COARSER = 0.31;     // and the third, for faces of rock
const float OPEN_GROUND_FAR = 0.05;         // the fourth: ledges and patches of 5 to 60 m
const float OPEN_GROUND_SLOPE_RANGE = 1.5;  // of the slope layer
const float OPEN_GROUND_TRACK_HEIGHT = 1.7; // metres from one cattle track to the next

// Linear colours. The turf's average to OPEN_GROUND_MEAN, and all of it is then brought to
// the mean of the terrain's own turf layer, so nothing changes where one hands over to the other.
const vec3 OPEN_GROUND_STRAW = vec3(0.172, 0.143, 0.068);
const vec3 OPEN_GROUND_GREEN = vec3(0.086, 0.090, 0.036);
const vec3 OPEN_GROUND_DAMP = vec3(0.052, 0.055, 0.025);
const vec3 OPEN_GROUND_MEAN = vec3(0.138, 0.122, 0.055);
const vec3 OPEN_GROUND_HEATH_BROWN = vec3(0.066, 0.054, 0.026);
const vec3 OPEN_GROUND_HEATH_RED = vec3(0.104, 0.054, 0.025);
const vec3 OPEN_GROUND_LEAF = vec3(0.036, 0.041, 0.019);
const vec3 OPEN_GROUND_STONE = vec3(0.215, 0.203, 0.178);
const vec3 OPEN_GROUND_ROCK = vec3(0.128, 0.117, 0.098);
const vec3 OPEN_GROUND_BARE = vec3(0.150, 0.115, 0.070);

// The part of a ranked field a share asks for: over the whole field the mean is the
// share, exactly, because the edge narrows where there is little to take or to leave.
// `crisp` is 0 where a pixel covers many edges: the share itself is then the answer.
// C++ twin: TerrainOpenGround::Cut.
float oloOpenGroundCut(float share, float field, float soft, float crisp)
{
    float width = max(min(soft, min(share, 1.0 - share)), 0.0001);
    // Pulled in from its ends, so no share takes nothing and a whole one takes all.
    float edge = clamp((0.001 + 0.998 * field - 1.0 + share) / (2.0 * width) + 0.5, 0.0, 1.0);
    return mix(share, edge, crisp);
}

// The rank of a mean of two fields, which is no longer spread evenly: near its middle there is more.
float oloOpenGroundEven(float mean)
{
    return mean < 0.5 ? 2.0 * mean * mean : 1.0 - 2.0 * (1.0 - mean) * (1.0 - mean);
}

vec3 oloOpenGroundTurf(float dry)
{
    return OPEN_GROUND_DAMP + (OPEN_GROUND_GREEN - OPEN_GROUND_DAMP) * clamp(dry / 0.35, 0.0, 1.0) +
           (OPEN_GROUND_STRAW - OPEN_GROUND_GREEN) * smoothstep(0.25, 1.0, dry);
}

vec4 oloOpenGroundFields(vec2 at, vec2 dx, vec2 dy)
{
    return textureGrad(u_TerrainGroundDetail, vec3(at, 0.0), dx, dy);
}

vec4 oloOpenGroundSlopes(vec2 at, vec2 dx, vec2 dy)
{
    return (textureGrad(u_TerrainGroundDetail, vec3(at, 1.0), dx, dy) * 2.0 - 1.0) * OPEN_GROUND_SLOPE_RANGE;
}

// Whether anything of the material layers shows at this distance.
bool oloTerrainLayersSeen(float viewDistance)
{
    return u_TerrainOpenGround.x < 0.5 || viewDistance < u_TerrainOpenGround.z;
}

// Replaces albedo, normal and roughness by the open ground's, as far as this pixel's
// distance asks for it. `place` is the absolute world position, so the pattern runs on
// from one terrain tile to the next; `placeDx` / `placeDy` are the gradients of its x
// and z. `localNormal` is the ground's own normal, relief included, before any layer's.
// For the snow: `footing` becomes the world normal with these small shapes in it, `stand` how
// far they stand out of the ground, in metres.
void oloTerrainApplyOpenGround(vec3 place, vec2 placeDx, vec2 placeDy, vec2 uv, vec2 uvDx, vec2 uvDy, float viewDistance,
                               vec3 localNormal, mat3 normalMatrix, inout vec3 albedo, inout vec3 normal,
                               inout float roughness, inout float metallic, inout float ao, inout vec3 footing,
                               inout float stand)
{
    // A UBO value: the branch is uniform over the draw.
    if (u_TerrainOpenGround.x < 0.5)
        return;

    vec4 grown = textureGrad(u_TerrainCoverMap, uv, uvDx, uvDy); // dry, heath, stone, track
    vec2 bare = textureGrad(u_TerrainSharesMap, uv, uvDx, uvDy).rg; // rock, scree
    float share = smoothstep(u_TerrainOpenGround.y, u_TerrainOpenGround.z, viewDistance);

    // Up close the layers stay, in the colour this place has.
    if (share < 1.0)
        albedo *= mix(oloOpenGroundTurf(grown.x) / OPEN_GROUND_MEAN, vec3(1.0), clamp(bare.x + bare.y, 0.0, 1.0));
    if (share <= 0.0)
        return;

    // Metres of ground under this pixel: the mean of its two sides, so a slope seen
    // from the side does not lose its detail for its length.
    float foot = sqrt(abs(placeDx.x * placeDy.y - placeDx.y * placeDy.x));

    vec2 tile = place.xz / OPEN_GROUND_TILE;
    vec2 tileDx = placeDx / OPEN_GROUND_TILE;
    vec2 tileDy = placeDy / OPEN_GROUND_TILE;
    // Turned by the angle of a 3-4-5 triangle.
    const mat2 turn = mat2(0.8, 0.6, -0.6, 0.8);
    vec4 wide = oloOpenGroundFields(tile, tileDx, tileDy); // turf tone, shrubs, stones, patches
    vec4 bumps = oloOpenGroundSlopes(tile, tileDx, tileDy); // cushions xz, stones xz
    vec2 finer = turn * tile * OPEN_GROUND_FINER;
    vec2 finerDx = turn * tileDx * OPEN_GROUND_FINER;
    vec2 finerDy = turn * tileDy * OPEN_GROUND_FINER;
    vec4 fine = oloOpenGroundFields(finer, finerDx, finerDy);
    vec4 tufts = oloOpenGroundSlopes(finer, finerDx, finerDy);
    float crisp = 1.0 - smoothstep(0.5, 4.0, foot);
    // Rock and debris have no cattle on them: there the track channel holds their streaks.
    float stony = smoothstep(0.02, 0.15, bare.x + bare.y);

    // Turf.
    float grain = 0.72 * (2.0 * wide.r - 1.0) + 0.48 * (2.0 * fine.r - 1.0);
    // The layer's last mip is its mean colour.
    vec3 turfLayer = textureLod(u_TerrainAlbedoArray, vec3(0.5, 0.5, u_TerrainOpenGround.w), 16.0).rgb;
    vec3 ground = oloOpenGroundTurf(grown.x + 0.34 * (wide.a - 0.5) + 0.22 * (fine.a - 0.5)) * (turfLayer / OPEN_GROUND_MEAN) * exp(grain);
    // Tussocks are the cushions at a quarter of the size, turned back into the world.
    vec2 added = 0.50 * (transpose(turn) * tufts.xy) + 0.30 * bumps.xy;

    // Cattle tracks run along the slope: treads at even heights, bent by the patches.
    vec2 slope = -localNormal.xz / max(localNormal.y, 0.0001);
    float run = length(slope);
    float worn = grown.w * (1.0 - stony) * (1.0 - smoothstep(0.12, 0.45, foot * run / OPEN_GROUND_TRACK_HEIGHT)) *
                 smoothstep(0.30, 0.75, 0.6 * wide.a + 0.4 * fine.a) * step(0.1, run);
    float along = fract(place.y / OPEN_GROUND_TRACK_HEIGHT + 2.2 * (wide.a - 0.5) + 0.5 * (fine.a - 0.5));
    float tread = smoothstep(0.0, 0.10, along) * (1.0 - smoothstep(0.20, 0.38, along));
    ground = mix(ground * (1.0 - 0.45 * smoothstep(0.80, 0.98, along) * worn), OPEN_GROUND_BARE, 0.45 * tread * worn);
    added += slope * worn * (0.17 - 0.7 * tread);

    // Heath: mats with ragged edges, in them the darker cushions of alpenrose and juniper.
    float ragged = smoothstep(0.36, 0.64, grown.y + 0.55 * (wide.a - 0.5) + 0.45 * (fine.a - 0.5));
    float mats = mix(grown.y, ragged, crisp);
    vec3 heath = mix(OPEN_GROUND_HEATH_BROWN, OPEN_GROUND_HEATH_RED, smoothstep(0.35, 0.75, 0.45 * wide.b + 0.55 * fine.b));
    ground = mix(ground, heath * exp(1.2 * grain), 0.82 * mats);
    float bush = oloOpenGroundCut(0.20 * grown.y, wide.g, 0.06, crisp);
    ground = mix(ground, OPEN_GROUND_LEAF * exp(0.7 * grain), bush);
    added = added * (1.0 + 0.5 * mats) + bumps.xy * bush;

    // Loose stones. A stone's own flanks see less sky, and it darkens the turf it lies in.
    float stone = oloOpenGroundCut(grown.z, wide.b, 0.03, crisp);
    float contact = oloOpenGroundCut(min(1.6 * grown.z, 1.0), wide.b, 0.10, crisp) - stone;
    ground *= 1.0 - 0.45 * max(contact, 0.0);
    ground = mix(ground, OPEN_GROUND_STONE * (0.62 + 0.45 * fine.a), stone);
    added = mix(added, 1.3 * bumps.zw, stone);
    float bumpiness = dot(bumps.zw, bumps.zw);
    float seenSky = 1.0 - stone * (1.0 - 1.0 / (1.0 + 1.1 * bumpiness));

    float tall = 0.05 + 0.12 * mats + 0.35 * bush + 0.30 * stone;

    // Faces and debris: the stones once more, three times larger, so a face is made of
    // blocks, with the rock's own layers dipping through it.
    if (bare.x + bare.y > 0.01)
    {
        vec4 large = oloOpenGroundFields(tile * OPEN_GROUND_COARSER, tileDx * OPEN_GROUND_COARSER, tileDy * OPEN_GROUND_COARSER);
        vec4 blocks = oloOpenGroundSlopes(tile * OPEN_GROUND_COARSER, tileDx * OPEN_GROUND_COARSER, tileDy * OPEN_GROUND_COARSER);
        float blockiness = dot(blocks.zw, blocks.zw);
        float streak = mix(0.5, grown.w, stony);
        float largeCrisp = 1.0 - smoothstep(1.5, 9.0, foot);
        float face = oloOpenGroundCut(bare.x, oloOpenGroundEven(0.55 * large.b + 0.45 * wide.a), 0.10, 1.0 - smoothstep(2.0, 12.0, foot));

        // The mountains around are surveyed every few dozen metres. There the tile, twenty
        // times its size, breaks a face up into ledges for a pixel too large to show stones.
        float cell = foot / max(sqrt(abs(uvDx.x * uvDy.y - uvDx.y * uvDy.x)) * float(textureSize(u_TerrainSharesMap, 0).x), 0.000001);
        float ledgeShare = smoothstep(12.0, 30.0, cell) * smoothstep(2.0, 6.0, foot);
        vec2 ledgeSlope = vec2(0.0);
        if (ledgeShare > 0.0)
        {
            const mat2 across = mat2(0.28, -0.96, 0.96, 0.28);
            vec2 far = across * tile * OPEN_GROUND_FAR;
            vec2 farDx = across * tileDx * OPEN_GROUND_FAR;
            vec2 farDy = across * tileDy * OPEN_GROUND_FAR;
            vec4 ledges = oloOpenGroundFields(far, farDx, farDy);
            float broken = oloOpenGroundCut(bare.x, oloOpenGroundEven(0.6 * ledges.b + 0.4 * ledges.a), 0.10,
                                            ledgeShare * (1.0 - smoothstep(20.0, 90.0, foot)));
            face = mix(face, broken, ledgeShare);
            ledgeSlope = 0.7 * ledgeShare * (transpose(across) * oloOpenGroundSlopes(far, farDx, farDy).zw);
        }

        // Debris ends in fingers down the slope, with clumps of turf in its edge. Fresh
        // gravel runs light down the middle, stones lie in it, and the big blocks rolled
        // farthest: the more of them, the less there is of the rest.
        float lies = clamp(bare.y / max(1.0 - bare.x, 0.05) + 0.9 * (streak - 0.5) * smoothstep(0.03, 0.25, bare.y), 0.0, 1.0);
        float heap = oloOpenGroundCut(lies, oloOpenGroundEven(0.5 * (1.0 - wide.g) + 0.5 * wide.a), 0.05, 1.0 - smoothstep(1.0, 7.0, foot));
        float coarse = 1.0 - smoothstep(0.30, 0.65, streak);
        float stones = oloOpenGroundCut(0.30 + 0.38 * coarse, wide.b, 0.05, crisp);
        float big = oloOpenGroundCut(0.04 + 0.30 * coarse * (1.0 - 0.6 * bare.y), large.b, 0.03, largeCrisp);
        vec3 fresh = OPEN_GROUND_STONE * (0.56 + 0.62 * smoothstep(0.25, 0.75, streak));
        vec3 loose = mix(fresh * exp(0.6 * grain), fresh * (0.80 + 0.30 * wide.a), stones);
        loose = mix(loose, fresh * (0.72 + 0.30 * wide.a), big);
        // Between blocks it is dark, in the sun and out of it.
        float gaps = 1.0 / (1.0 + 1.6 * mix(bumpiness * stones, 1.3 * blockiness, big));
        gaps *= 1.0 - 0.45 * max(oloOpenGroundCut(0.06 + 0.45 * coarse, large.b, 0.08, largeCrisp) - big, 0.0);
        float ledgeSky = 1.0 / (1.0 + 0.9 * blockiness);
        float dip = place.y + 0.23 * place.x - 0.11 * place.z;
        float bands = 0.5 * sin(dip * 2.9 + 6.0 * fine.a) * (1.0 - smoothstep(0.6, 2.2, foot)) +
                      0.7 * sin(dip * 0.47 + 4.0 * wide.a) * (1.0 - smoothstep(4.0, 14.0, foot));
        vec3 rock = OPEN_GROUND_ROCK * (0.80 + 0.36 * (large.b - 0.5) + 0.26 * bands) * exp(1.1 * grain);
        ground = mix(ground, loose * (0.55 + 0.45 * gaps), heap);
        ground = mix(ground, rock * (0.60 + 0.40 * ledgeSky) * (0.86 + 0.28 * streak), face);
        added = mix(added, mix(0.25 * blocks.zw + 0.9 * bumps.zw * stones, 1.4 * blocks.zw, big), heap);
        added = mix(added, blocks.zw + 0.4 * bumps.zw, face) + ledgeSlope * face;
        seenSky = mix(mix(seenSky, gaps, heap), ledgeSky, face);
        tall = mix(mix(tall, 0.10 + 0.22 * stones + 0.90 * big, heap), 0.12, face);
    }

    vec2 whole = slope + added;
    vec3 groundN = normalize(normalMatrix * vec3(-whole.x, 1.0, -whole.y));
    albedo = mix(albedo, ground, share);
    normal = normalize(mix(normal, groundN, share));
    roughness = mix(roughness, 0.92, share);
    metallic *= 1.0 - share;
    ao = mix(ao, seenSky, share);
    footing = normalize(mix(footing, groundN, share));
    stand = tall * share;
}

#endif // OLO_TERRAIN_NO_OPEN_GROUND

#endif // OLO_TERRAIN_OPEN_GROUND_GLSL
