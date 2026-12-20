#ifndef OLO_GPU_SCENE_FOLIAGE
#define OLO_GPU_SCENE_FOLIAGE

// GPUScenePlantParent. Slot 16 is free once culling has finished. The
// publication is rebound at 19 because 18 belongs to Forward+ area lights.
layout(std430, binding = 16) readonly buffer OloPlantParent
{
    mat4 current;
    mat4 previous;
    mat4 normal;
    uvec4 link;
} plantParent;

// FoliageCullLayerHeader followed by group bounds, row-to-group indices,
// then GPUScenePlant records. The tail need not start on a vec4 boundary.
layout(std430, binding = 19) readonly buffer OloPlantTable
{
    uvec4 header;
    vec4 bounds0;
    vec4 bounds1;
    uint words[];
} plantTable;

struct PlantMotion
{
    vec4 positionScale;
    vec4 previousPositionScale;
    vec2 rotationHeight;
    vec2 previousRotationHeight;
    mat4 previousModel;
};

vec4 plantVector(uint start)
{
    return uintBitsToFloat(uvec4(plantTable.words[start], plantTable.words[start + 1u],
                                 plantTable.words[start + 2u], plantTable.words[start + 3u]));
}

PlantMotion plantMotion(uint slot)
{
    // A row is local to this immutable publication. Never index the table
    // with an indirect draw's compacted instance index.
    uint base = plantTable.header.z + plantTable.header.y + 16u * slot;
    vec4 position = plantVector(base);
    vec4 shape = plantVector(base + 8u);
    bool replaced = plantParent.link.z != 0u;
    bool survived = !replaced || plantTable.words[base + 14u] != 0u;
    bool usePrior = replaced && survived;
    return PlantMotion(position, usePrior ? plantVector(base + 4u) : position,
                       shape.xy, usePrior ? shape.zw : shape.xy,
                       survived ? plantParent.previous : plantParent.current);
}

// The G-buffer reads the owning entity ID from the draw's single picking
// entry. All pose data comes from the plant and parent tables above.
#ifndef OLO_INSTANCE_NO_FORWARD
layout(location = 14) flat out int v_InstanceIndex;
#endif
#endif
