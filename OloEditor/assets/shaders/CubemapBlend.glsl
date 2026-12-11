// =============================================================================
// CubemapBlend.glsl - linear blend of two cubemaps, one face and mip at a time
// Part of OloEngine PBR System
// A time-of-day sky blends the irradiance and prefilter maps of the two
// keyframe bakes that bracket its clock (issue #1993,
// SkyEnvironmentBlend::Present). Drawn through the IBL bake's cube-face loop:
// each face of each mip level of the target is one draw, sampling both sources
// at that level along the texel's direction.
// =============================================================================

#type vertex
#version 460 core

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): V1 engine-vertex pull, as in IBLPrefilter.glsl. The bake
// draws MeshPrimitives::CreateSkyboxCube(), whose stream is the engine `Vertex`
// (32 B: vec3 position @0, vec3 normal @12, vec2 uv @24): stride 8 floats.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
#endif

layout(std140, binding = 0) uniform CameraMatrices {
    mat4 u_ViewProjection;
    mat4 u_View;
    mat4 u_Projection;
    vec3 u_CameraPosition;
    float _padding0;
};

layout(location = 0) out vec3 v_LocalPos;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
#endif
    v_LocalPos = a_Position;
    gl_Position = u_ViewProjection * vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) in vec3 v_LocalPos;
layout(location = 0) out vec4 o_Color;

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_BlendFromCubemap OLO_HEAP_TEX_CUBE(9) // TEX_ENVIRONMENT
#define u_BlendToCubemap OLO_HEAP_TEX_CUBE(10)  // TEX_USER_0
#else
layout(binding = 9) uniform samplerCube u_BlendFromCubemap;
layout(binding = 10) uniform samplerCube u_BlendToCubemap;
#endif

// UBO_USER_0 (binding 7) — must match ShaderBindingLayout::CubemapBlendParamsUBO.
layout(std140, binding = 7) uniform CubemapBlendParams {
    float u_BlendFactor; // 0 = u_BlendFromCubemap, 1 = u_BlendToCubemap
    float u_BlendLod;    // the mip level being written, read from both sources
    float _cubemapBlendPad0;
    float _cubemapBlendPad1;
};

void main()
{
    vec3 dir = normalize(v_LocalPos);
    // Both sources and the target share one size and mip chain, so the face
    // texel's direction lands on the same texel centre of each source at this
    // level: an explicit LOD, never an implicit one off the derivatives.
    vec3 from = textureLod(u_BlendFromCubemap, dir, u_BlendLod).rgb;
    vec3 to = textureLod(u_BlendToCubemap, dir, u_BlendLod).rgb;
    o_Color = vec4(mix(from, to, u_BlendFactor), 1.0);
}
