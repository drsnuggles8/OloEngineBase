// FoliageTreeTable.glsl — how a plant is read out of the tree table (issue #2092).
//
// C++ twin: OloEngine/src/OloEngine/Terrain/Foliage/FoliageTreeTable.h, which has the layout and
// says why it is this one. A chunk is 8 x 8 generator cells of one layer and holds at most
// 64 plants of 16 bytes each. A plant ref is `chunk << 6 | slot`.
//
// The includer declares the block first, because the cull and the draws bind it at
// different slots, under exactly these names:
//
//     layout(std430, binding = N) readonly buffer OloTreeTable
//     {
//         uvec4 t_Counts;  // layers, chunks, plants, moved poses
//         uvec4 t_Offsets; // where each of the four starts in t_Words
//         uvec4 t_Reserved[2];
//         uint t_Words[];
//     };

#ifndef OLO_FOLIAGE_TREE_TABLE_GLSL
#define OLO_FOLIAGE_TREE_TABLE_GLSL

const float kTreeTurn = 6.28318530718;

uint oloTreeLayer(uint layer)
{
    return t_Offsets.x + 16u * layer;
}

uint oloTreeChunk(uint chunk)
{
    return t_Offsets.y + 16u * chunk;
}

float oloTreeFloat(uint word)
{
    return uintBitsToFloat(t_Words[word]);
}

uint oloTreeChunkLayer(uint chunkWord)
{
    return t_Words[chunkWord + 2u] & 0xffffu;
}

uint oloTreeChunkCount(uint chunkWord)
{
    return t_Words[chunkWord + 2u] >> 16u;
}

// False while the plants of a far chunk are not on the GPU (FFoliageResidentTable): only its box is.
bool oloTreeChunkIsResident(uint chunkWord)
{
    return t_Words[chunkWord + 1u] != 0xffffffffu;
}

float oloTreeUnorm16(uint packed)
{
    return float(packed & 0xffffu) * (1.0 / 65535.0);
}

// FoliagePlacement::HashCell over this plant's own bits, so every stage and the CPU draw the
// same number for the same plant whatever their float arithmetic does.
uint oloTreeHash(uint planXZ, uint chunkCell, uint salt)
{
    uint h = planXZ * 0x9E3779B1u;
    h ^= chunkCell * 0x85EBCA77u;
    h ^= salt * 0xC2B2AE3Du;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

struct FoliageTree
{
    vec3 Position; // terrain-local
    float Scale;
    float Yaw;
    float Height;
    vec3 Tint;
    float WindPhase;
    float Seed; // the plant's own draw in [0, 1): hand-overs and thinning
};

FoliageTree oloTreeDecode(uint chunkWord, uint slot)
{
    uint cell = t_Words[chunkWord];
    uint row = t_Offsets.z + 4u * (t_Words[chunkWord + 1u] + slot);
    uint layer = oloTreeLayer(oloTreeChunkLayer(chunkWord));
    uint plan = t_Words[row];
    uint heightYaw = t_Words[row + 1u];
    uint shape = t_Words[row + 2u];
    uint tintPhase = t_Words[row + 3u];

    float chunkSize = oloTreeFloat(layer + 4u);
    FoliageTree tree;
    tree.Position = vec3((float(cell & 0xffffu) + oloTreeUnorm16(plan)) * chunkSize,
                         oloTreeFloat(chunkWord + 4u) + oloTreeUnorm16(heightYaw) * oloTreeFloat(chunkWord + 5u),
                         (float(cell >> 16u) + oloTreeUnorm16(plan >> 16u)) * chunkSize);
    tree.Yaw = float(heightYaw >> 16u) * (kTreeTurn / 65536.0);
    tree.Scale = oloTreeFloat(layer + 6u) + oloTreeUnorm16(shape) * oloTreeFloat(layer + 7u);
    tree.Height = oloTreeFloat(layer + 8u) + oloTreeUnorm16(shape >> 16u) * oloTreeFloat(layer + 9u);
    tree.Tint = vec3(tintPhase & 0xffu, (tintPhase >> 8u) & 0xffu, (tintPhase >> 16u) & 0xffu) *
                (oloTreeFloat(layer + 5u) / 255.0);
    tree.WindPhase = float(tintPhase >> 24u) * (kTreeTurn / 256.0);
    tree.Seed = float(oloTreeHash(plan, cell, t_Words[layer + 10u]) >> 8u) * (1.0 / 16777216.0);
    return tree;
}

// The normal of one corner of a ground-cover chunk: x | z << 8, each a byte for -1 to 1.
vec3 oloTreeCornerNormal(uint packed)
{
    vec2 side = vec2(packed & 0xffu, (packed >> 8u) & 0xffu) / 127.5 - 1.0;
    return vec3(side.x, sqrt(max(1.0 - dot(side, side), 0.0)), side.y);
}

// The ground's normal under a tuft of ground cover, between the four corners of its chunk.
// Zero for a chunk that has none: a forest's. Twin of FFoliageDecodedTree::GroundNormal.
vec3 oloTreeGroundNormal(uint chunkWord, uint slot)
{
    uint low = t_Words[chunkWord + 13u];
    if (low == 0u)
        return vec3(0.0);
    uint high = t_Words[chunkWord + 14u];
    uint plan = t_Words[t_Offsets.z + 4u * (t_Words[chunkWord + 1u] + slot)];
    float x = oloTreeUnorm16(plan);
    return normalize(mix(mix(oloTreeCornerNormal(low), oloTreeCornerNormal(low >> 16u), x),
                         mix(oloTreeCornerNormal(high), oloTreeCornerNormal(high >> 16u), x), oloTreeUnorm16(plan >> 16u)));
}

// The box plants rooted in [rootMin, rootMax] stay inside. FoliageTreeTable::PlantBounds.
void oloTreePlantBounds(uint layerWord, vec3 rootMin, vec3 rootMax, float maxScale, float maxHeightScale, out vec3 lo, out vec3 hi)
{
    float halfXZ = max(oloTreeFloat(layerWord + 11u) * maxScale, oloTreeFloat(layerWord + 12u) * maxHeightScale);
    float pad = oloTreeFloat(layerWord + 15u);
    lo = rootMin - vec3(halfXZ, -min(oloTreeFloat(layerWord + 13u), 0.0) * maxHeightScale, halfXZ) - vec3(pad);
    hi = rootMax + vec3(halfXZ, max(oloTreeFloat(layerWord + 14u), 0.0) * maxHeightScale, halfXZ) + vec3(pad);
}

void oloTreeChunkBounds(uint chunkWord, out vec3 lo, out vec3 hi)
{
    uint layer = oloTreeLayer(oloTreeChunkLayer(chunkWord));
    float chunkSize = oloTreeFloat(layer + 4u);
    uint cell = t_Words[chunkWord];
    uint box = t_Words[chunkWord + 12u];
    vec2 corner = vec2(cell & 0xffffu, cell >> 16u);
    vec2 low = (corner + vec2(box & 0xffu, (box >> 8u) & 0xffu) / 255.0) * chunkSize;
    vec2 high = (corner + vec2((box >> 16u) & 0xffu, box >> 24u) / 255.0) * chunkSize;
    float yMin = oloTreeFloat(chunkWord + 4u);
    oloTreePlantBounds(layer, vec3(low.x, yMin, low.y), vec3(high.x, yMin + oloTreeFloat(chunkWord + 5u), high.y),
                       oloTreeFloat(chunkWord + 6u), oloTreeFloat(chunkWord + 7u), lo, hi);
}

#endif // OLO_FOLIAGE_TREE_TABLE_GLSL
