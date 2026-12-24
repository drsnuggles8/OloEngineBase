#ifndef OLO_TERRAIN_LEDGES_GLSL
#define OLO_TERRAIN_LEDGES_GLSL

// =============================================================================
// TerrainLedges.glsl — the form of a rock face (issue #2166), for the layers with a
// TerrainLayer::LedgeHeight. Forward and deferred terrain make the same call.
//
// A tiled photograph of rock on a smooth slope is wallpaper: near by its stones lie in
// the slope, and far off it averages to grey or, enlarged, to smears. Rock has beds.
// Here each point of the ground is cut out of a stack of level beds, broken into blocks,
// so the pattern is solid: it has no projection that could stretch, and the same ledge
// stands there from every distance. The big beds are also in the surface
// (oloTerrainLedgeOffset); `worldPosAbs` is the point before that shift.
//
// Include after TerrainParamsBlock, TerrainLayerBlend and TerrainLayerSampling.
// =============================================================================

#include "TerrainLedgeShape.glsl"

struct OloTerrainLedge
{
    vec3 Normal;  // world, of the block face at this point
    float Tone;   // 0 to 1, one value per block
    float Tread;  // 1 on the level top of a bed, where soil and grass hold
    float Shadow; // 1 in the crack under a bed and between two blocks
    float Sky;    // the share of the sky a point sees: least at the foot of a riser
};

// One size of beds. `outward` is the level direction out of the face and `steep` how far there
// is a face: 0 on level rock, which has no such direction and no risers.
OloTerrainLedge oloTerrainLedgeAt(vec3 p, vec3 outward, float steep, float bed, int seed)
{
    OloTerrainBed at = oloTerrainBedAt(p, bed, seed);
    float f = at.Height;
    float h0 = at.Block;
    float h1 = at.Block2;
    vec3 along = vec3(-outward.z, 0.0, outward.x);
    // Never zero: straight up without a face, and with one its level part is.
    vec3 riser = normalize(mix(vec3(0.0, 1.0, 0.0), outward + along * (h1 - 0.5) * 1.1 + vec3(0.0, mix(-0.15, 0.55, h0), 0.0), steep));

    OloTerrainLedge ledge;
    ledge.Tread = smoothstep(at.Start, at.Start + 0.10, f);
    ledge.Normal = normalize(mix(riser, vec3(0.0, 1.0, 0.0), ledge.Tread));
    ledge.Tone = h0;
    // A gap opens here and closes there: unbroken ones draw a brick wall.
    float open = smoothstep(0.35, 0.70, oloTerrainValueNoise(vec2(p.x + p.z, p.z - p.x + 1.7 * p.y) / (1.6 * bed) + float(seed) * 3.7));
    float joint = (1.0 - smoothstep(0.0, 0.06, min(at.Edge.x, at.Edge.y))) * step(0.6, h1);
    ledge.Shadow = max((1.0 - smoothstep(0.0, mix(0.10, 0.30, h0), f)) * mix(0.12, 1.0, open), 0.6 * joint * (1.0 - open));
    ledge.Sky = mix(mix(0.62, 1.0, smoothstep(0.0, at.Start, f)), 1.0, ledge.Tread);
    return ledge;
}

// `worldPosAbs` is absolute, `pixel` the pixel's size on the ground in metres, taken
// before any branch. `ground` is the normal without the layers' maps.
void oloTerrainApplyLedges(OloTerrainLayerCoords c, vec3 worldPosAbs, float pixel, vec3 ground, int layerCount,
                           inout vec3 albedo, inout vec3 normal, inout float ao)
{
    float height;
    int mask = oloTerrainUnpackLedges(height);
    if (mask == 0)
        return;
    vec4 splat0 = textureLod(u_TerrainSplatmap0, c.P.Top, 0.0);
    vec4 splat1 = layerCount > 4 ? textureLod(u_TerrainSplatmap1, c.P.Top, 0.0) : vec4(0.0);
    float total = 0.0;
    float rock = 0.0;
    float most = 0.0;
    int soil = -1; // the layer beside the rock, which its ledges carry
    int face = 0;
    for (int i = 0; i < min(layerCount, 8); ++i)
    {
        float weight = i < 4 ? splat0[i] : splat1[i - 4];
        total += weight;
        if ((mask & (1 << i)) != 0)
        {
            rock += weight;
            face = i;
        }
        else if (weight > most || soil < 0)
        {
            most = weight;
            soil = i;
        }
    }
    rock /= max(total, 1e-4);
    if (rock <= 0.02)
        return;

    float lean = length(ground.xz);
    vec2 level = ground.xz / max(lean, 1e-3);
    float steep = smoothstep(0.05, 0.25, lean); // 3 to 14 degrees
    vec3 outward = vec3(level.x, 0.0, level.y);
    float large = 1.0 - smoothstep(0.30, 0.90, pixel / height);
    float small = 1.0 - smoothstep(0.30, 0.90, pixel / (0.27 * height));
    OloTerrainLedge a = oloTerrainLedgeAt(worldPosAbs, outward, steep, height, 1);
    OloTerrainLedge b = oloTerrainLedgeAt(worldPosAbs, outward, steep, 0.27 * height, 2);
    float fine = 1.0 - smoothstep(0.30, 0.90, pixel / (0.075 * height));
    OloTerrainLedge d = OloTerrainLedge(ground, 0.5, 0.0, 0.0, 1.0);
    if (fine > 0.0)
        d = oloTerrainLedgeAt(worldPosAbs, outward, steep, 0.075 * height, 3);

    float close = 1.0 - smoothstep(0.15, 0.60, pixel); // a pixel can show single tufts and cracks
    // Ragged where a pixel can show it: tufts and bare stone, not a painted stripe.
    float ragged = oloTerrainValueNoise(worldPosAbs.xz / 0.9) + 0.6 * oloTerrainValueNoise(worldPosAbs.xz / 0.23 + 4.0) - 0.8;
    // Rock ends at a block, not in a haze: the soft splat border decides block by block.
    float share = smoothstep(0.42, 0.58, rock + large * (0.5 * (a.Tone - 0.5) - 0.18 * a.Tread) + small * 0.16 * (b.Tone - 0.5) + 0.22 * ragged * close);
    vec3 rockMean = textureLod(u_TerrainAlbedoArray, vec3(0.5, 0.5, float(face)), 16.0).rgb;
    vec3 soilMean = soil >= 0 ? textureLod(u_TerrainAlbedoArray, vec3(0.5, 0.5, float(soil)), 16.0).rgb : rockMean;
    // Turf on some of the ledges, more where the face is less steep.
    float turf = large * smoothstep(0.30, 0.55, a.Tread * smoothstep(0.35, 0.75, oloTerrainValueNoise(worldPosAbs.xz / (3.0 * height)) + 0.6 * (ground.y - 0.55)) +
                                                    1.1 * ragged * close * a.Tread);
    turf *= smoothstep(0.30, 0.60, rock); // grass beside the rock is not a ledge
    share *= 1.0 - 0.85 * turf;
    // The blend keeps only the light and dark of what is there; its own hue would tint the turf.
    vec3 mixed = mix(soilMean, rockMean, rock);
    const vec3 kLuma = vec3(0.2126, 0.7152, 0.0722);
    float detail = clamp(dot(albedo, kLuma) / max(dot(mixed, kLuma), 1e-3), 0.3, 2.0);
    // Ground that takes the place of rock is that ground, with its own texture and without the cracks.
    vec3 soilHere = soilMean;
    if (soil >= 0)
    {
        float tiling = soil < 4 ? u_LayerTilingScales0[soil] : u_LayerTilingScales1[soil - 4];
        soilHere = textureGrad(u_TerrainAlbedoArray, vec3(c.P.Top * tiling, float(soil)), c.TopDx * tiling, c.TopDy * tiling).rgb;
    }
    float replaced = clamp(3.0 * abs(share - rock) + 1.5 * turf, 0.0, 1.0);
    albedo = mix(albedo, mix(soilHere * mix(1.0, 0.70, turf), rockMean * detail, share), replaced);
    normal = normalize(mix(normal, ground, replaced * (1.0 - share)));

    // One kind of stone: the photograph's pink and blue corners, enlarged, are patches of paint.
    albedo = mix(albedo, rockMean * (dot(albedo, kLuma) / max(dot(rockMean, kLuma), 1e-3)), 0.75 * share);
    // The photograph's own cracks lie flat in the slope and argue with the beds.
    albedo = mix(albedo, albedo / max(detail, 0.3), 0.20 * share * close);
    normal = normalize(mix(normal, ground, 0.25 * share * close));

    // Buttresses and bays a few beds wide, which carry the face when single beds are too small to see.
    float bay = oloTerrainValueNoise(worldPosAbs.xz / (2.6 * height) + 5.0) - 0.5;
    vec3 along = vec3(-outward.z, 0.0, outward.x);
    float tone = mix(1.0, mix(0.76, 1.18, a.Tone), large) * mix(1.0, mix(0.84, 1.14, b.Tone), small) * mix(1.0, mix(0.88, 1.12, d.Tone), fine) * (1.0 + 0.5 * bay);
    float dark = max(a.Shadow * large, max(0.85 * b.Shadow * small, 0.6 * d.Shadow * fine));
    albedo *= mix(1.0, tone * (1.0 - 0.35 * dark), share);
    float cleft = oloTerrainCleft(worldPosAbs, height) * large;
    float sky = mix(1.0, a.Sky, large) * mix(1.0, b.Sky, 0.6 * small) * (1.0 - 0.45 * cleft);
    ao *= mix(1.0, sky * (1.0 - 0.6 * dark), share);
    vec3 form = along * (1.6 * bay * steep) + (a.Normal - ground) * large + 0.6 * (b.Normal - ground) * small * (1.0 - 0.7 * a.Tread * large) +
                0.35 * (d.Normal - ground) * fine;
    normal = normalize(normal + 0.95 * share * form);
}

#endif // OLO_TERRAIN_LEDGES_GLSL
