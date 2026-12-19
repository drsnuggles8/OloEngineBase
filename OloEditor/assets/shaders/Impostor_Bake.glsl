// =============================================================================
// Impostor_Bake.glsl — bakes one octahedral view-angle slice of a mesh into an
// impostor atlas tile. Rendered with an ORTHOGRAPHIC camera per tile (view-proj
// supplied on the CPU). Two MRT outputs:
//   RT0 = albedo.rgb, coverage.a
//   RT1 = object-space normal (rgb, *0.5+0.5), card-relative depth (a, 0.5 = card plane)
// Object space, +Y up. See issue #433 / ImpostorBaker.cpp.
// =============================================================================

#type vertex
#version 460 core

#ifdef OLO_VULKAN
// The Vulkan backend deliberately declares no fixed-function vertex input.
// ImpostorBaker draws an ordinary engine MeshSource vertex stream, so consume
// the canonical 32-byte Vertex layout through the engine-wide pull binding:
// vec3 position @ 0, vec3 normal @ 12, vec2 UV @ 24. This is the same V1
// contract as PBR_MultiLight/PBR_GBuffer and preserves the mesh data used by
// the OpenGL attribute route below.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;
layout(location = 2) in vec2 a_TexCoord;
#endif

layout(std140, binding = 55) uniform ImpostorBakeParams
{
    mat4 u_BakeViewProjection;
    vec4 u_BakeCenterRadius; // xyz = object-space bounding-sphere center, w = radius
    vec4 u_BakeDirCutoff;    // xyz = capture view dir (object -> camera), w = alpha cutoff
    vec4 u_BakeTint;         // rgb = tint colour, a = unused
};

layout(location = 0) out vec3 v_ObjPos;
layout(location = 1) out vec3 v_Normal;
layout(location = 2) out vec2 v_TexCoord;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
    vec3 a_Normal = vec3(b_Vertices.v[vertBase + 3], b_Vertices.v[vertBase + 4], b_Vertices.v[vertBase + 5]);
    vec2 a_TexCoord = vec2(b_Vertices.v[vertBase + 6], b_Vertices.v[vertBase + 7]);
#endif
    v_ObjPos = a_Position;
    v_Normal = a_Normal; // object space
    v_TexCoord = a_TexCoord;
    gl_Position = u_BakeViewProjection * vec4(a_Position, 1.0);
}

#type fragment
#version 460 core

layout(location = 0) out vec4 o_Albedo;      // rgb = albedo, a = coverage
layout(location = 1) out vec4 o_NormalDepth; // rgb = obj normal encoded, a = depth

layout(location = 0) in vec3 v_ObjPos;
layout(location = 1) in vec3 v_Normal;
layout(location = 2) in vec2 v_TexCoord;

layout(std140, binding = 55) uniform ImpostorBakeParams
{
    mat4 u_BakeViewProjection;
    vec4 u_BakeCenterRadius;
    vec4 u_BakeDirCutoff;
    vec4 u_BakeTint;
};

#include "include/BindlessHeap.glsl"
#ifdef OLO_BINDLESS
#define u_AlbedoTexture OLO_HEAP_TEX_2D(0)  // TEX_DIFFUSE
#else
layout(binding = 0) uniform sampler2D u_AlbedoTexture;
#endif

void main()
{
    vec4 tex = texture(u_AlbedoTexture, v_TexCoord);
    vec3 albedo = tex.rgb * u_BakeTint.rgb;
    float coverage = tex.a;

    // Hard cutout so only opaque fragments write depth into the tile — a
    // transparent leaf quad in front must not occlude opaque geometry behind it.
    float cutoff = u_BakeDirCutoff.w;
    if (coverage < cutoff)
        discard;

    // Object-space normal, two-sided (leaves are single-sided quads; face the
    // capture camera so the baked normal always has a sensible hemisphere).
    vec3 n = normalize(v_Normal);
    vec3 viewDir = normalize(u_BakeDirCutoff.xyz);
    if (dot(n, viewDir) < 0.0)
        n = -n;

    // Card-relative depth: signed distance from the card plane (through the
    // bounding-sphere centre, normal = viewDir) toward the camera, normalized so
    // 0.5 == card plane, < 0.5 == closer to camera.
    vec3 center = u_BakeCenterRadius.xyz;
    float radius = max(u_BakeCenterRadius.w, 1e-4);
    float signedDist = dot(v_ObjPos - center, viewDir); // toward camera positive
    float depth = clamp(0.5 - signedDist / (2.0 * radius), 0.0, 1.0);

    // Premultiply RGB and normal/depth by coverage so bilinear filtering and
    // tile-safe mip downsampling against the transparent (0,0,0,0) background
    // never bleed black or (-1,-1,-1) normals into silhouette edges. On opaque
    // fragments (coverage == 1) this is bit-identical; FoliageImpostorSampling
    // un-premultiplies by the accumulated coverage after filtering.
    o_Albedo = vec4(albedo * coverage, coverage);
    o_NormalDepth = vec4((n * 0.5 + 0.5) * coverage, depth * coverage);
}
