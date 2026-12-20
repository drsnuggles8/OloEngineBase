// Crowd shadow caster vertex stage (#2085), shared by the fixed-map route
// (CrowdShadowDepth.glsl: cascades and atlas tiles) and the Virtual Shadow
// Map family route (VSM_CrowdShadowDepth.glsl, OLO_VSM_FAMILY).
//
// One instance is one guest in this view: compute/CrowdShadowCull.comp wrote
// its member row and pose into this view's row list. The geometry is the
// guest's mid or far tier and the pose is skinned through the same
// SkeletalDeformation.glsl producer the camera's crowd draws use, from the
// clip palette in the tail of the camera cull's tier output (binding 15).
#ifdef OLO_VSM_FAMILY
#include "VirtualShadowFamilyVertex.glsl"
#endif

#ifdef OLO_VULKAN
// #691 (ADR 0011 §5, decision A3): the skinned two-stream vertex pull, as in
// ShadowDepthSkinned.glsl. Stream 0 is the engine Vertex (binding 57), stream
// 1 the bone influences (binding 63); both strides are eight floats.
layout(std430, binding = 57) readonly buffer OloVertexPull
{
    float v[];
} b_Vertices;
layout(std430, binding = 63) readonly buffer OloBonePull
{
    float v[];
} b_Bones;
#define OLO_PULLED_VERTEX 1
#else
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;   // unused, but present in vertex layout
layout(location = 2) in vec2 a_TexCoord; // unused, but present in vertex layout
layout(location = 3) in ivec4 a_BoneIndices;
layout(location = 4) in vec4 a_BoneWeights;
#endif

#include "CameraCommon.glsl"

// The palette (binding 15) is read through instances[]; this stage never
// forwards an instance index.
#define OLO_INSTANCE_NO_FORWARD 1
#include "InstanceBlock_Vertex.glsl"

// The members as the camera's crowd cull read them: world transforms.
layout(std430, binding = 16) readonly buffer CrowdShadowMembers
{
    InstanceData b_CrowdShadowMembers[];
};
// This view's rows: x member row, y pose address plus one, z weight, w bones.
layout(std430, binding = 21) readonly buffer CrowdShadowRows
{
    uvec4 b_CrowdShadowRows[];
};
// x first row of this draw's list, y nonzero when the list grows downwards
// (the far level fills its part's list from the back).
layout(std140, binding = 8) uniform CrowdShadowDraw
{
    uvec4 u_CrowdShadowDraw;
};

uvec4 s_CrowdShadowPose = uvec4(0u);
#define OLO_CROWD_INSTANCE_POSE s_CrowdShadowPose
#include "SkeletalDeformation.glsl"

void main()
{
#ifdef OLO_PULLED_VERTEX
    int vertBase = gl_VertexIndex * 8;
    vec3 a_Position = vec3(b_Vertices.v[vertBase + 0], b_Vertices.v[vertBase + 1], b_Vertices.v[vertBase + 2]);
    int boneBase = gl_VertexIndex * 8;
    ivec4 a_BoneIndices = ivec4(floatBitsToInt(b_Bones.v[boneBase + 0]), floatBitsToInt(b_Bones.v[boneBase + 1]),
                                floatBitsToInt(b_Bones.v[boneBase + 2]), floatBitsToInt(b_Bones.v[boneBase + 3]));
    vec4 a_BoneWeights = vec4(b_Bones.v[boneBase + 4], b_Bones.v[boneBase + 5], b_Bones.v[boneBase + 6], b_Bones.v[boneBase + 7]);
#endif
    uint list = u_CrowdShadowDraw.y != 0u ? u_CrowdShadowDraw.x - uint(gl_InstanceIndex)
                                          : u_CrowdShadowDraw.x + uint(gl_InstanceIndex);
    uvec4 record = b_CrowdShadowRows[list];
    // The previous pose and its weight are never read: a shadow has no velocity.
    s_CrowdShadowPose = uvec4(record.y, 0u, record.z, record.w);
    mat4 model = b_CrowdShadowMembers[record.x].Transform;
    model[3].xyz -= u_RenderOrigin;
    vec4 animatedPosition = OloDeformSkinnedPosition(a_Position, a_BoneIndices, a_BoneWeights);
    gl_Position = u_ViewProjection * model * animatedPosition;
#ifdef OLO_VSM_FAMILY
    gl_Position = vsmFamilyPosition(gl_Position);
#endif
}
