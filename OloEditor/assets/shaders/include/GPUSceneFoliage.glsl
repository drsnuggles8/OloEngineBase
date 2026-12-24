#ifndef OLO_GPU_SCENE_FOLIAGE
#define OLO_GPU_SCENE_FOLIAGE

// GPUScenePlantParent. Slot 16 is free once culling has finished. The
// publication is rebound at 19 because 18 belongs to Forward+ area lights.
layout(std430, binding = 16) readonly buffer OloPlantParent
{
    mat4 current;
    mat4 previous;
    mat4 normal;
    uvec4 link; // owner slot, generation, use the prior local pose, reserved
} plantParent;

// The tree table the cull read (FoliageTreeTable.h), immutable for this publication.
layout(std430, binding = 19) readonly buffer OloTreeTable
{
    uvec4 t_Counts;  // layers, chunks, rows, moved poses
    uvec4 t_Offsets; // where each of the four starts in t_Words
    uvec4 t_Reserved[2]; // x of the first: plants
    uint t_Words[];
};
#include "FoliageTreeTable.glsl"

struct PlantMotion
{
    vec4 positionScale;
    vec4 previousPositionScale;
    vec2 rotationHeight;
    vec2 previousRotationHeight;
    mat4 previousModel;
    vec3 tint;
    float windPhase;
    float seed; // the plant's own draw in [0, 1), the one the cull thinned it by
    vec3 groundNormal; // of the ground a tuft of ground cover stands on; zero for other plants
};

// The plant behind a ref of the instance stream. False for a ref this table does not have.
bool resolvePlantMotion(uint plantRef, out PlantMotion plant)
{
    uint chunkIndex = plantRef >> 6u;
    uint slot = plantRef & 63u;
    if (chunkIndex >= t_Counts.y)
        return false;
    uint chunk = oloTreeChunk(chunkIndex);
    if (slot >= oloTreeChunkCount(chunk) || !oloTreeChunkIsResident(chunk))
        return false;
    FoliageTree tree = oloTreeDecode(chunk, slot);
    plant.positionScale = vec4(tree.Position, tree.Scale);
    plant.rotationHeight = vec2(tree.Yaw, tree.Height);
    plant.tint = tree.Tint;
    plant.windPhase = tree.WindPhase;
    plant.seed = tree.Seed;
    plant.groundNormal = oloTreeGroundNormal(chunk, slot);

    // On the frame a new publication replaces the last, a plant that was already there moves
    // from where it was, and a new one starts at rest. A plant without a moved pose of
    // its own stood exactly here.
    plant.previousPositionScale = plant.positionScale;
    plant.previousRotationHeight = plant.rotationHeight;
    plant.previousModel = plantParent.previous;
    if (plantParent.link.z != 0u)
    {
        uint word = slot >> 5u;
        uint bit = 1u << (slot & 31u);
        if ((t_Words[chunk + 8u + word] & bit) == 0u)
            plant.previousModel = plantParent.current;
        else if ((t_Words[chunk + 10u + word] & bit) != 0u)
        {
            uint below = uint(bitCount(t_Words[chunk + 10u + word] & (bit - 1u))) +
                         (word == 1u ? uint(bitCount(t_Words[chunk + 10u])) : 0u);
            // The poses lie among the plants, two rows each.
            uint pose = t_Offsets.w + 4u * t_Words[chunk + 3u] + 8u * below;
            plant.previousPositionScale = uintBitsToFloat(uvec4(t_Words[pose], t_Words[pose + 1u], t_Words[pose + 2u], t_Words[pose + 3u]));
            plant.previousRotationHeight = uintBitsToFloat(uvec2(t_Words[pose + 4u], t_Words[pose + 5u]));
        }
    }
    return true;
}

// The G-buffer reads the owning entity ID from the draw's single picking entry.
#ifndef OLO_INSTANCE_NO_FORWARD
layout(location = 14) flat out int v_InstanceIndex;
#endif
#endif
