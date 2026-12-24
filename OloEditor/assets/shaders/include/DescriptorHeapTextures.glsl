// =============================================================================
// DescriptorHeapTextures.glsl — runtime-indexed material textures for a shader
// that has NO OpenGL twin (ADR 0011 amendment (95); the capability issue #805
// asked for, scoped to the ray-query consumers).
//
// A ray-query hit can land on any material, so shading it from textures needs
// the shader to pick a descriptor at runtime. VK_EXT_descriptor_heap exposes
// the bound resource and sampler heaps to GLSL as `descriptor_heap` arrays.
// Without a `descriptor_stride` the array stride is the device's own descriptor
// size, so an index counts descriptors from the start of the heap. The CPU hands
// those indices out (HeapBinding::ResolveShaderHeapTexture /
// ResolveShaderHeapSampler) and the heap's layout stays the backend's business.
// Never write a literal stride: SPIR-V requires it to be a multiple of the
// descriptor alignment, which only the device knows.
//
// RULES.
//   * TWO CONSUMERS, and they are scoped differently. A shader with no GL twin
//     (the ray-query tracer) may reach ANY texture here — amendment (95). A
//     shader that HAS a GL twin may use only OLO_HEAP_MATERIAL_TEX_2D, and only
//     for the five material-local maps — amendment (96). Everything else in
//     such a shader keeps classic bindings; (50) is reopened exactly that far
//     and no further.
//   * The including shader must put `#extension GL_EXT_descriptor_heap` and
//     `#extension GL_EXT_nonuniform_qualifier` at its top, next to its ray
//     query extension: GLSL requires every #extension to precede all other
//     tokens, which an include mid-file cannot satisfy (BindlessHeap.glsl's
//     note).
//   * Outside OLO_VULKAN the sampler compiles to a constant so the shader
//     still builds through a validator; no backend other than Vulkan runs it.
// =============================================================================

#ifndef OLO_DESCRIPTOR_HEAP_TEXTURES_GLSL
#define OLO_DESCRIPTOR_HEAP_TEXTURES_GLSL

#define OLO_HEAP_OFFSET_INVALID 0xFFFFFFFFu

#ifdef OLO_VULKAN
layout(descriptor_heap) uniform texture2D g_OloHeapTexture2D[];
layout(descriptor_heap) uniform sampler g_OloHeapSampler[];

// One texel fetch at an explicit LOD. A ray hit has no screen-space
// derivatives, so the LOD is the caller's decision (the reference tracer
// samples level 0, as its CPU twin does). Both indices are per-fragment
// divergent (they come from the hit's material), hence nonuniformEXT.
vec4 oloHeapSampleLod(uint textureHeapIndex, uint samplerHeapIndex, vec2 uv, float lod)
{
    return textureLod(sampler2D(g_OloHeapTexture2D[nonuniformEXT(textureHeapIndex)],
                                g_OloHeapSampler[nonuniformEXT(samplerHeapIndex)]),
                      uv, lod);
}

// -----------------------------------------------------------------------------
// THE MATERIAL ARM (amendment (96)): one of the five material-local maps, as a
// combined sampler for the caller to fetch through with normal derivatives.
//
// A MACRO AND NOT A FUNCTION, and that is forced rather than preferred. A
// combined sampler built from a separate texture and sampler must appear at its
// POINT OF USE — it cannot be returned from a function or passed into one, and
// glslc says so as "'call argument' : sampler constructor must appear at point
// of use". So the construction has to land syntactically inside the `texture()`
// call that uses it, which only a macro can arrange. PBRCommon.glsl's
// OLO_MAT_* wrappers are the other half of that arrangement.
//
// BOTH INDICES CARRY nonuniformEXT even though a raster draw's material is
// uniform across the draw. It costs nothing while the index is dynamically
// uniform, and the whole point of (96) is the case where it stops being — a
// merged draw or a GPU-written index. The device feature behind it
// (shaderSampledImageArrayNonUniformIndexing) is what the CPU resolvers check
// and refuse on, so the qualifier and the refusal describe the same guarantee.
#define OLO_HEAP_MATERIAL_TEX_2D(textureHeapIndex, samplerHeapIndex) \
    sampler2D(g_OloHeapTexture2D[nonuniformEXT(textureHeapIndex)],    \
              g_OloHeapSampler[nonuniformEXT(samplerHeapIndex)])

// A material map of the draw being shaded (issue #2168): OLO_HEAP_MATERIAL_TEX_2D with the
// sampler chosen per map. The top bit of the lane (HeapBinding::kShaderHeapIsotropicBit, free
// because no heap holds 2^31 descriptors) says the map has a single mip level and takes the
// isotropic sampler; every other map takes the anisotropic one. It is masked off before the
// lane is an index. Needs the material block and the OLO_MATERIAL_* lane names of BindlessHeap.glsl.
#define OLO_HEAP_ISOTROPIC_BIT 0x80000000u
#define OLO_HEAP_SURFACE_TEX_2D(surfaceLane)                                                                      \
    OLO_HEAP_MATERIAL_TEX_2D((surfaceLane) & ~OLO_HEAP_ISOTROPIC_BIT,                                             \
                             (((surfaceLane) & OLO_HEAP_ISOTROPIC_BIT) != 0u) ? OLO_MATERIAL_ISOTROPIC_SAMPLER_OFFSET \
                                                                              : OLO_MATERIAL_SAMPLER_OFFSET)
#else
vec4 oloHeapSampleLod(uint textureHeapIndex, uint samplerHeapIndex, vec2 uv, float lod)
{
    return vec4(1.0);
}
#endif

#endif // OLO_DESCRIPTOR_HEAP_TEXTURES_GLSL
