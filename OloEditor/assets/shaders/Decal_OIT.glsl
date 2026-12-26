//--------------------------
// Decal_OIT.glsl
//
// Weighted-blended OIT variant of Decal.glsl. Shares the vertex stage
// verbatim and the scene-depth projection math; the fragment stage
// emits accum + revealage into the OITBuffer attachments so overlapping
// forward-path decals composite without back-to-front sorting.
//
// Selected by DecalRenderPass when `RendererSettings::OITEnabled` is true.
// In the Deferred path, opaque decals are routed through the G-Buffer decal
// variants instead (re-lit through DeferredLightingPass); only translucent
// decals reach this shader. In Forward / Forward+ all decals participate
// in OIT when enabled.
//--------------------------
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
layout(location = 1) out flat int v_EntityID;

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
#endif
    OLO_INSTANCE_FORWARD();
    vec4 worldPos = instances[gl_InstanceIndex].Transform * vec4(a_Position, 1.0);
    v_ClipPos = u_ViewProjection * worldPos;
    v_EntityID = instances[gl_InstanceIndex].EntityID;
    gl_Position = v_ClipPos;
}

#type fragment
#version 450 core

layout(location = 0) in vec4 v_ClipPos;
layout(location = 1) in flat int v_EntityID;

// OIT attachments — must match OITBuffer layout + per-attachment blend
// funcs configured by DecalRenderPass in OIT mode.
layout(location = 0) out vec4 o_Accum;     // RGBA32F: sum(C*a*w, a*w)
layout(location = 1) out vec4 o_Revealage; // RG16F:   alpha into .r

#include "include/CameraCommon.glsl"
#include "include/OITCommon.glsl"

layout(std140, binding = 21) uniform DecalParams {
    mat4 u_InverseDecalTransform;
    mat4 u_InverseViewProjection;
    vec4 u_DecalColor;
    vec4 u_DecalParams; // x = fadeDistance, y = normalAngleThreshold, z = receiver query, w = class pattern spacing (DecalPattern.glsl)
    ivec4 u_DecalReceiver; // x = the one entity it covers, y = the plants it leaves out, -1 = no such rule (DecalReceiverEntity.glsl)
};

#include "include/BindlessHeap.glsl"
// The decal reconstructs in FRAME uv (its own clip position); the depth it
// reads lives in the [0, bounds) corner under a dynamic render scale (#1537).
#include "include/RenderScaleBounds.glsl"
#ifdef OLO_BINDLESS
#define u_DecalAlbedo OLO_HEAP_TEX_2D(10)  // TEX_USER_0
#define u_SceneDepth OLO_HEAP_TEX_2D(19)  // TEX_POSTPROCESS_DEPTH
#define u_DecalSceneEntity OLO_HEAP_TEX_2D_INT(12) // TEX_USER_2, the entity IDs before the first decal
#else
layout(binding = 10) uniform sampler2D u_DecalAlbedo;
layout(binding = 19) uniform sampler2D u_SceneDepth;
layout(binding = 12) uniform isampler2D u_DecalSceneEntity;
#endif

#include "include/DecalReceiverFacing.glsl"
#include "include/DecalPattern.glsl"
#include "include/DecalReceiverEntity.glsl"

void main()
{
    // Reconstruct screen UV from clip-space position.
    vec2 screenUV = (v_ClipPos.xy / v_ClipPos.w) * 0.5 + 0.5;

    // Sample scene depth and reconstruct world position.
    float depth = texture(u_SceneDepth, oloTextureUV(screenUV)).r;
    vec4 clipPos = vec4(screenUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 worldPos4 = u_InverseViewProjection * clipPos;
    vec3 worldPos = worldPos4.xyz / worldPos4.w;

    // Screen-space derivatives BEFORE any discard or return (DecalReceiverFacing.glsl).
    vec3 dpdx = dFdx(worldPos);
    vec3 dpdy = dFdy(worldPos);

    // Transform into decal local space.
    vec3 localPos = (u_InverseDecalTransform * vec4(worldPos, 1.0)).xyz;
    vec2 decalUV = localPos.xz + 0.5;
    // The map is sampled BEFORE any discard too: texture() takes its mip level from the
    // quad's four UVs, and a lane outside the box that already left has none. Mesa on
    // Radeon then read the smallest mip and drew a line of its colour along the box's edge.
    vec4 decalColor = texture(u_DecalAlbedo, decalUV) * u_DecalColor;

    if (abs(localPos.x) > 0.5 || abs(localPos.y) > 0.5 || abs(localPos.z) > 0.5)
        discard;

    if (u_DecalParams.z > 0.5)
        return;

    // What belongs to the ground stays on the ground: the box reaches up through whoever stands
    // on it. Nothing asks for the entity IDs, and the slot holds none, without such a rule.
    bool besidePlants = false;
    if (u_DecalReceiver.x != -1 || u_DecalReceiver.y != -1)
    {
        ivec2 entityPixel = ivec2(gl_FragCoord.xy);
        int entity = texelFetch(u_DecalSceneEntity, entityPixel, 0).r;
        if (!oloDecalPaintsEntity(entity))
            discard;
        besidePlants = oloDecalBesidePlants(entity, entityPixel);
    }

    // NormalAngleThreshold (u_DecalParams.y): receivers turned too far from the
    // projection axis, such as walls under a top-down decal, are not covered.
    // Beside a plant the quad spans a gap, so neither its direction nor its mip level counts.
    if (besidePlants)
        decalColor = textureLod(u_DecalAlbedo, decalUV, 0.0) * u_DecalColor;
    else if (!oloDecalCoversReceiver(dpdx, dpdy, worldPos, u_InverseDecalTransform, u_DecalParams.y))
        discard;

    // A terrain data overlay's class pattern, in the pixels of the frame (DecalPattern.glsl).
    // Only texelFetch and textureSize after the discards: neither takes a mip level from the quad.
    if (u_DecalParams.w > 0.0)
    {
        ivec2 patternSize = textureSize(u_DecalAlbedo, 0);
        ivec2 patternTexel = clamp(ivec2(decalUV * vec2(patternSize)), ivec2(0), patternSize - 1);
        int pattern = oloDecalPatternCode(texelFetch(u_DecalAlbedo, patternTexel, 0).a);
        vec2 frameSize = vec2(textureSize(u_SceneDepth, 0)) * oloRenderScaleBounds();
        vec2 pixel = oloDecalPatternPixel(screenUV, frameSize, u_Projection[1][1]);
        decalColor = oloDecalPatterned(decalColor, oloDecalPatternMark(pattern, pixel, oloDecalPatternPeriod(u_DecalParams.w, frameSize.y)));
    }

    // Edge fade (matches forward Decal.glsl).
    float fadeDistance = max(u_DecalParams.x, 0.001);
    float fadeX = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.x));
    float fadeY = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.y));
    float fadeZ = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.z));
    decalColor.a *= fadeX * fadeY * fadeZ;

    if (decalColor.a < 0.001)
        discard;

    // WB-OIT pack. v_ClipPos.w is the perspective-projected view-space
    // depth (approximately linear z in front of the camera) — exactly
    // what ComputeOITWeight expects.
    float weight = ComputeOITWeight(decalColor.a, max(v_ClipPos.w, 1e-3));
    OITPack(decalColor.rgb, decalColor.a, weight, o_Accum, o_Revealage);
}
