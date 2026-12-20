#ifndef OLO_CROWD_CULL_COMMON_GLSL
#define OLO_CROWD_CULL_COMMON_GLSL

// What the camera's crowd cull (compute/CrowdCull.comp) and the shadow views'
// crowd cull (compute/CrowdShadowCull.comp) must agree on, so a guest's shadow
// is culled by the same envelope and posed from the same palette addresses as
// its body.

// std430 twin of InstanceData. StableID is two words on both backends,
// including hardware without shaderInt64.
struct OloCrowdMember
{
    mat4 Transform;
    mat4 Normal;
    mat4 PrevTransform;
    vec4 Color;
    int EntityID;
    float Custom;
    uvec2 StableID;
    vec4 LightmapScaleOffset;
    uvec4 GPUSceneRef;
    uvec4 CrowdPose;
};

// True when the member's posed envelope (a local sphere through `model`) lies
// wholly behind `plane`. Projecting the sphere onto the plane normal keeps the
// support radius conservative for a sheared as well as a scaled placement.
bool oloCrowdSphereBehindPlane(mat4 model, vec4 sphere, vec4 plane)
{
    vec3 center = (model * vec4(sphere.xyz, 1.0)).xyz;
    float extent = sphere.w * length(transpose(mat3(model)) * plane.xyz);
    return dot(plane, vec4(center, 1.0)) < -extent;
}

// The palette the culled draws read. `start` is the first record after the
// output's instance prefix, `frameCount` the full clip's frames, the coarse
// clip's `coarseIntervals + 1` samples follow, then the optional baked vertex
// frames, one stride per drawn tier.
struct OloCrowdPalette
{
    uint Start;
    uint FrameCount;
    uint BoneCount;
    uint CoarseIntervals;
    uvec4 VertexFrameStrides;
};

// The record address (plus one) and 16-bit weight of a member's pose at
// `cycles`, sampled at `tier`'s rate (0 the full clip, otherwise the coarse
// one) for a draw of `drawTier`'s geometry.
uvec2 oloCrowdSamplePose(OloCrowdPalette palette, float cycles, uint tier, bool loop, uint drawTier)
{
    float phase = loop ? fract(cycles) : clamp(cycles, 0.0, 1.0);
    uint recordsPerFrame = (palette.BoneCount + 2u) / 3u;
    uint intervals = tier == 0u ? palette.FrameCount - 1u : palette.CoarseIntervals;
    uint start = palette.Start;
    if (tier != 0u)
        start += palette.FrameCount * recordsPerFrame; // contiguous coarse samples after the full clip
    float scaled = phase * float(intervals);
    uint frame = uint(scaled);
    uint weight = uint(round(fract(scaled) * 65535.0));
    // At a handover the previous tier may have used the other sampling rate.
    // Resolve it through the bone palette on this draw's actual topology.
    uint vertexStride = palette.VertexFrameStrides[drawTier];
    if (vertexStride != 0u && ((tier == 0u) == (drawTier == 0u)))
    {
        uint vertexBase = palette.Start + (palette.FrameCount + palette.CoarseIntervals + 1u) * recordsPerFrame;
        return uvec2((vertexBase + frame * vertexStride + 1u) | 0x80000000u, weight);
    }
    // At the held end phase is exactly one and weight is zero. The vertex
    // stage reads the terminal frame alone, without advancing past the tail.
    return uvec2(start + frame * recordsPerFrame + 1u, weight);
}

#endif // OLO_CROWD_CULL_COMMON_GLSL
