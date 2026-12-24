// Deferred-path decal. Writes into the G-Buffer albedo attachment
// (RT0, RGBA8) **before** the lighting pass runs, so the subsequent
// DeferredLightingPass will re-light the decal texels the same way
// it lights any other surface. Only RT0 is written; the caller must
// gate draw-buffers to attachment 0 to leave RT1/RT2/RT3 untouched.

#type vertex
#version 450 core

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5): V1 engine-vertex pull. On the Vulkan route the
// vertex data is READ, not fetched -- binding 57 is the engine-wide vertex-pull
// binding and the root struct carries this buffer's device address. The stream
// is the engine `Vertex` (32 B: vec3 position @0, vec3 normal @12, vec2 uv @24),
// so the per-vertex stride is 8 floats. Pulled locals below main() carry the
// ATTRIBUTE NAMES, which keeps the body identical on both routes; the GL
// attribute branch is untouched.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
#endif

#include "include/CameraCommon.glsl"

// This shader's consuming stage never reads v_InstanceIndex — declare no
// varying (a written-but-unconsumed output is a per-pipeline Vulkan
// validation interface warning).
#define OLO_INSTANCE_NO_FORWARD 1
#include "include/InstanceBlock_Vertex.glsl"

layout(location = 0) out vec4 v_ClipPos;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
#endif
    OLO_INSTANCE_FORWARD();
    vec4 worldPos = instances[gl_InstanceIndex].Transform * vec4(a_Position, 1.0);
    v_ClipPos = u_ViewProjection * worldPos;
    gl_Position = v_ClipPos;
}

#type fragment
#version 450 core

layout(location = 0) in vec4 v_ClipPos;

// Only RT0 (albedo + metallic). Other G-Buffer attachments are
// disabled by the caller via glNamedFramebufferDrawBuffers so the
// shader does not need to redundantly write them.
layout(location = 0) out vec4 gAlbedo;

#include "include/CameraCommon.glsl"

layout(std140, binding = 21) uniform DecalParams {
    mat4 u_InverseDecalTransform;
    mat4 u_InverseViewProjection; // Precomputed on CPU to avoid per-fragment inverse()
    vec4 u_DecalColor;
    vec4 u_DecalParams; // x = fadeDistance, y = normalAngleThreshold, z = unused, w = unused
    ivec4 u_DecalReceiver; // x = the one entity a ground mark covers, -1 = everything
};

#include "include/BindlessHeap.glsl"
// The decal reconstructs in FRAME uv (its own clip position); the depth it
// reads lives in the [0, bounds) corner under a dynamic render scale (#1537).
#include "include/RenderScaleBounds.glsl"
#ifdef OLO_BINDLESS
#define u_DecalAlbedo OLO_HEAP_TEX_2D(10)  // TEX_USER_0
#define u_SceneDepth OLO_HEAP_TEX_2D(19)  // TEX_POSTPROCESS_DEPTH
#else
layout(binding = 10) uniform sampler2D u_DecalAlbedo;
layout(binding = 19) uniform sampler2D u_SceneDepth;
#endif

#include "include/DecalReceiverFacing.glsl"

void main()
{
    // Reconstruct screen UV from clip-space position of the decal cube fragment.
    vec2 screenUV = (v_ClipPos.xy / v_ClipPos.w) * 0.5 + 0.5;

    // Sample underlying scene depth (G-Buffer depth attachment).
    float depth = texture(u_SceneDepth, oloTextureUV(screenUV)).r;

    // Reconstruct world position from depth.
    vec4 clipPos = vec4(screenUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 worldPos4 = u_InverseViewProjection * clipPos;
    vec3 worldPos = worldPos4.xyz / worldPos4.w;

    // Screen-space derivatives BEFORE any discard or return (DecalReceiverFacing.glsl).
    vec3 dpdx = dFdx(worldPos);
    vec3 dpdy = dFdy(worldPos);

    // Transform world position into decal local space.
    vec3 localPos = (u_InverseDecalTransform * vec4(worldPos, 1.0)).xyz;

    // Use XZ as UV (remap [-0.5, 0.5] -> [0, 1]).
    vec2 decalUV = localPos.xz + 0.5;
    // The map is sampled BEFORE any discard too: texture() takes its mip level from the
    // quad's four UVs, and a lane outside the box that already left has none. Mesa on
    // Radeon then read the smallest mip and drew a line of its colour along the box's edge.
    vec4 decalColor = texture(u_DecalAlbedo, decalUV) * u_DecalColor;

    // Discard fragments outside the unit cube [-0.5, 0.5].
    if (abs(localPos.x) > 0.5 || abs(localPos.y) > 0.5 || abs(localPos.z) > 0.5)
        discard;

    if (u_DecalParams.z > 0.5)
        return;

    // NormalAngleThreshold (u_DecalParams.y): receivers turned too far from the
    // projection axis, such as walls under a top-down decal, are not covered.
    if (!oloDecalCoversReceiver(dpdx, dpdy, worldPos, u_InverseDecalTransform, u_DecalParams.y))
        discard;

    // Edge fade based on distance from box boundaries.
    float fadeDistance = max(u_DecalParams.x, 0.001);
    float fadeX = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.x));
    float fadeY = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.y));
    float fadeZ = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.z));
    float fade = fadeX * fadeY * fadeZ;

    decalColor.a *= fade;

    if (decalColor.a < 0.001)
        discard;

    // RT0 is RGBA8 — .rgb is albedo, .a doubles as metallic in the G-Buffer
    // layout (see PBR_GBuffer.glsl). A decal adjusts the albedo but must not
    // clobber the metallic channel of the underlying surface; we rely on
    // alpha blending (glBlendFunc SRC_ALPHA, ONE_MINUS_SRC_ALPHA) on the
    // colour channels only. The alpha component written here is consumed by
    // blending and then overwritten back to whatever the underlying surface
    // stored via a write mask (see DecalRenderPass::ExecuteOnGBuffer).
    gAlbedo = vec4(decalColor.rgb, decalColor.a);
}
