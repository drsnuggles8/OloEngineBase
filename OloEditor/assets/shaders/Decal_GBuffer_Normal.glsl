// Deferred-path normal-map decal. Writes into G-Buffer RT1 (octahedral
// world-space normal + roughness + AO). The caller gates draw-buffers to
// attachment 1 only and disables writes to zw via glColorMaski so the
// underlying surface's roughness / AO are preserved.
//
// Projection + world-position reconstruction mirrors Decal_GBuffer.glsl;
// the only difference is the output: we sample a tangent-space normal map,
// reconstruct a tangent frame from screen-space depth derivatives
// (no per-vertex TBN is available from a decal proxy cube), transform
// the tangent-space normal into world space, and encode it with the
// G-Buffer's one encoder (include/GBufferNormalEncode.glsl).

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

// Writes only RT1 — caller binds only attachment 1 via glNamedFramebufferDrawBuffers.
//
// The location must equal the G-BUFFER RT INDEX, not 0: DecalRenderPass's
// per-mode draw-attachment map routes fragment output LOCATION n to the
// attachment named at slot n, and the Normal mode's map is
// {NoAttachment, 1, NoAttachment, NoAttachment, NoAttachment}. At location 0
// this write landed on GL_NONE / VK_ATTACHMENT_UNUSED and the decal rendered
// nothing at all, on either backend (issue #770). The other three G-Buffer
// decal modes already follow the same rule — Albedo writes location 0 (RT0),
// RMA writes 0 and 1, Emissive writes location 2 (RT2) with no 0 or 1.
layout(location = 1) out vec4 gNormalRoughAO;

#include "include/CameraCommon.glsl"

layout(std140, binding = 21) uniform DecalParams {
    mat4 u_InverseDecalTransform;
    mat4 u_InverseViewProjection;
    vec4 u_DecalColor;
    vec4 u_DecalParams; // x = fadeDistance, y = normalAngleThreshold
    ivec4 u_DecalReceiver; // x = the one entity a ground mark covers, -1 = everything
};

#include "include/BindlessHeap.glsl"
// The decal reconstructs in FRAME uv (its own clip position); the depth it
// reads lives in the [0, bounds) corner under a dynamic render scale (#1537).
#include "include/RenderScaleBounds.glsl"
#ifdef OLO_BINDLESS
#define u_DecalNormal OLO_HEAP_TEX_2D(11)  // TEX_USER_1
#define u_SceneDepth OLO_HEAP_TEX_2D(19)  // TEX_POSTPROCESS_DEPTH
#else
layout(binding = 11) uniform sampler2D u_DecalNormal;
layout(binding = 19) uniform sampler2D u_SceneDepth;
#endif

// RT1 holds a WORLD-space octahedral pair in [-1, 1], the one every reader
// decodes with OctDecodeGB. This shader once wrote a view-space pair remapped
// to [0, 1], which the lighting pass read as a different normal (#1874).
#include "include/GBufferNormalEncode.glsl"

#include "include/DecalReceiverFacing.glsl"

void main()
{
    vec2 screenUV = (v_ClipPos.xy / v_ClipPos.w) * 0.5 + 0.5;
    float depth = texture(u_SceneDepth, oloTextureUV(screenUV)).r;

    vec4 clipPos = vec4(screenUV * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    vec4 worldPos4 = u_InverseViewProjection * clipPos;
    vec3 worldPos = worldPos4.xyz / worldPos4.w;

    // Screen-space derivatives BEFORE any discard or return: in a quad that
    // straddles the decal's edge, a lane that already left makes dFdx
    // undefined on a driver that does not keep it as a helper.
    vec3 dpdx = dFdx(worldPos);
    vec3 dpdy = dFdy(worldPos);

    vec3 localPos = (u_InverseDecalTransform * vec4(worldPos, 1.0)).xyz;

    vec2 decalUV = localPos.xz + 0.5;
    // The map is sampled BEFORE any discard too: texture() takes its mip level from the
    // quad's four UVs, and a lane outside the box that already left has none. Mesa on
    // Radeon then read the smallest mip and drew a line of its colour along the box's edge.
    // Tangent-space normal (two-channel encoding safe even if blue channel is present).
    vec3 tangentNormal = texture(u_DecalNormal, decalUV).rgb * 2.0 - 1.0;

    if (abs(localPos.x) > 0.5 || abs(localPos.y) > 0.5 || abs(localPos.z) > 0.5)
        discard;

    if (u_DecalParams.z > 0.5)
        return;

    // NormalAngleThreshold (u_DecalParams.y): receivers turned too far from the
    // projection axis, such as walls under a top-down decal, are not covered.
    if (!oloDecalCoversReceiver(dpdx, dpdy, worldPos, u_InverseDecalTransform, u_DecalParams.y))
        discard;

    // The receiving surface's normal, from the screen-space derivatives of
    // worldPos (the decal cube's own normals are its faces, not the surface).
    vec3 surfaceNormalWS = normalize(cross(dpdx, dpdy));
    // The cross product's sign follows the framebuffer's y axis, which points
    // down on Vulkan: there the normal came out facing away from the camera
    // and the decal flipped the surface (measured 180 degrees). A surface the
    // decal lands on is visible, so its normal faces back along this pixel's
    // view ray: toward the ray's near-plane point, which holds for an
    // orthographic camera too, and lies in worldPos's space.
    vec4 nearPoint = u_InverseViewProjection * vec4(clipPos.xy, -1.0, 1.0);
    if (dot(surfaceNormalWS, nearPoint.xyz / nearPoint.w - worldPos) < 0.0)
        surfaceNormalWS = -surfaceNormalWS;

    // The tangent frame is the DECAL's: U runs along its local X and V along
    // its local Z (decalUV = localPos.xz + 0.5), projected onto the surface.
    // A frame from the screen's x axis turned the map with the camera.
    mat3 decalToWorld = inverse(mat3(u_InverseDecalTransform));
    // Unit axes: the decal's size scales these columns, and the edge-on test
    // below must not depend on it.
    // V is made perpendicular to U: a decal under a sheared parent has skewed
    // axes, and the edge-on rule below needs U and V perpendicular.
    vec3 decalU = normalize(decalToWorld[0]);
    vec3 decalV = normalize(decalToWorld[2] - decalU * dot(decalToWorld[2], decalU));
    vec3 decalW = normalize(decalToWorld[1]);
    // The decal's own handedness, +1 for an unmirrored transform (U x W = V).
    float handedness = dot(cross(decalU, decalW), decalV) >= 0.0 ? 1.0 : -1.0;
    // A decal axis can lie along the surface normal (a surface the decal sees
    // edge-on), and its projection is then zero or rounding noise. U and V are
    // perpendicular unit vectors, so their squared projections sum to at least
    // 1 and at most one of them can vanish: the frame is built from the other,
    // and a vanished axis is never consulted, so neither NaN nor a sign that
    // follows rounding reaches the bump.
    // Where the surface normal lies along U, U's projection has no direction,
    // and around that point its direction turns through a full circle, so no
    // single fallback frame matches it from every side. The threshold is
    // therefore kept small: a squared sine of 1e-8 (about 0.006 degrees) is
    // a projection of length 1e-4, still about a thousand times the rounding
    // error of the subtraction above, so its direction is reliable.
    const float kEdgeOn = 1.0e-8;
    vec3 uOnSurface = decalU - surfaceNormalWS * dot(decalU, surfaceNormalWS);
    vec3 vOnSurface = decalV - surfaceNormalWS * dot(decalV, surfaceNormalWS);
    vec3 tangentWS;
    vec3 bitangentWS;
    if (dot(uOnSurface, uOnSurface) > kEdgeOn)
    {
        tangentWS = normalize(uOnSurface);
        bitangentWS = cross(tangentWS, surfaceNormalWS) * handedness;
        // +V where V has a direction on the surface (a surface facing away
        // from the decal's W sees the map from behind and keeps V's sense).
        if (dot(vOnSurface, vOnSurface) > kEdgeOn && dot(bitangentWS, vOnSurface) < 0.0)
            bitangentWS = -bitangentWS;
    }
    else
    {
        bitangentWS = normalize(vOnSurface);
        tangentWS = cross(surfaceNormalWS, bitangentWS) * handedness;
    }

    vec3 perturbedWS = normalize(
        tangentNormal.x * tangentWS +
        tangentNormal.y * bitangentWS +
        tangentNormal.z * surfaceNormalWS);

    vec2 octEncoded = octEncodeGB(perturbedWS);

    // Hard fade threshold: blending oct-encoded normals is mathematically
    // wrong, so discard outside the falloff region instead of blending.
    float fadeDistance = max(u_DecalParams.x, 0.001);
    float fadeX = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.x));
    float fadeY = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.y));
    float fadeZ = smoothstep(0.0, fadeDistance, 0.5 - abs(localPos.z));
    float fade = fadeX * fadeY * fadeZ * u_DecalColor.a;

    if (fade < 0.5)
        discard;

    // Write encoded normal into xy; zw (roughness/AO) preserved via colorMask.
    gNormalRoughAO = vec4(octEncoded, 0.0, 1.0);
}
