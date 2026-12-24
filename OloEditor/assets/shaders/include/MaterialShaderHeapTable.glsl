#ifndef OLO_MATERIAL_SHADER_HEAP_TABLE_GLSL
#define OLO_MATERIAL_SHADER_HEAP_TABLE_GLSL

// std430 twin of MaterialShaderHeapRecord (32 bytes). Included only on Vulkan.
struct OloMaterialShaderHeapRecord
{
    uvec4 Textures;
    uint Emissive;
    uint Generation;
    uint Flags;
    uint _padding0;
};

layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer OloMaterialShaderHeapTable
{
    OloMaterialShaderHeapRecord Records[];
};

bool oloMaterialShaderHeapRecord(uvec4 reference, uvec3 addressAndCount, out OloMaterialShaderHeapRecord record)
{
    if (reference.w == 0u || reference.z >= addressAndCount.z || all(equal(addressAndCount.xy, uvec2(0u))))
        return false;
    OloMaterialShaderHeapTable table = OloMaterialShaderHeapTable(addressAndCount.xy);
    OloMaterialShaderHeapRecord candidate = table.Records[reference.z];
    if (candidate.Generation != reference.w || (candidate.Flags & OLO_GPU_SCENE_MATERIAL_ACTIVE) == 0u)
        return false;
    record = candidate;
    return true;
}

// The record's offsets for a RASTER draw: the plain byte offsets (which the ray-query
// readers index with as they are), plus the isotropic bit OLO_HEAP_SURFACE_TEX_2D reads
// on every map that has a single mip level.
uvec4 oloHeapSurfaceTextures(OloMaterialShaderHeapRecord record)
{
    uvec4 singleLevel = (uvec4(record.Flags) >> (uvec4(0u, 1u, 2u, 3u) + OLO_GPU_SCENE_MATERIAL_SINGLE_LEVEL_SHIFT)) & 1u;
    return record.Textures | (singleLevel << 31u); // OLO_HEAP_ISOTROPIC_BIT
}

uint oloHeapSurfaceEmissive(OloMaterialShaderHeapRecord record)
{
    return record.Emissive | (((record.Flags >> (OLO_GPU_SCENE_MATERIAL_SINGLE_LEVEL_SHIFT + 4u)) & 1u) << 31u);
}

#endif
