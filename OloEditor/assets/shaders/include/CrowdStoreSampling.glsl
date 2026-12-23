#ifndef OLO_CROWD_STORE_SAMPLING_GLSL
#define OLO_CROWD_STORE_SAMPLING_GLSL

// Which clip a member plays and where its pose lies in the shared pose store
// (#1928), for the camera's cull (compute/CrowdBodyCull.comp) and the shadow
// views' cull (compute/CrowdBodyShadowCull.comp), so a guest's shadow has its
// body's pose. The CPU side is CrowdBodyCull::UploadClips and CrowdStoreLayout.
//
// The includer declares `clipTable`, a buffer of uvec4: three per clip, then
// the clip of every member clip index, four to a vector.
//   +0  first pose record, frames of the full clip, records per frame, unused
//   +1  mid table: first record, records per frame; far table: the same.
//       A zero stride is no table: that tier is posed from the bones.
//   +2  the sphere the posed body stays in, as float bits
// Record numbers count from the start of the buffer the lists and the store share.

// The tags of a pose address: twins of CrowdStoreLayout and of
// SkeletalDeformation.glsl, which decodes them.
const uint kCrowdStoreAddress = 0x40000000u;
const uint kCrowdVertexAddress = 0x80000000u;

// `index` is InstanceData::CrowdPose.w as authored: the member's clip index plus
// one, zero for the owner's clip. An index past the table plays the owner's.
uint oloCrowdClipOf(uint index, uint lookupStart, uint lookupCount)
{
    uint i = index < lookupCount ? index : 0u;
    return clipTable[lookupStart + i / 4u][i % 4u];
}

vec4 oloCrowdClipSphere(uint clip)
{
    return uintBitsToFloat(clipTable[clip * 3u + 2u]);
}

// The tagged record address (plus one) and 16-bit weight of the pose at
// `cycles`, sampled at `tier`'s rate (0 the full clip, otherwise the coarse
// one) for a draw of `drawTier`'s geometry whose instances[0] is record `base`.
uvec2 oloCrowdStorePose(uint clip, float cycles, uint tier, bool loop, uint drawTier, uint base, uint coarseIntervals)
{
    uvec4 poses = clipTable[clip * 3u];
    float phase = loop ? fract(cycles) : clamp(cycles, 0.0, 1.0);
    uint intervals = tier == 0u ? poses.y - 1u : coarseIntervals;
    float scaled = phase * float(intervals);
    uint frame = uint(scaled);
    uint weight = uint(round(fract(scaled) * 65535.0));
    // A table holds the coarse frames of one tier's geometry. A member that was
    // near last frame resolves that pose through the bones, on this draw's
    // vertices, and so does a tier without a table.
    if (tier != 0u && drawTier != 0u)
    {
        uvec4 tables = clipTable[clip * 3u + 1u];
        uvec2 table = drawTier == 1u ? tables.xy : tables.zw;
        if (table.y != 0u)
            return uvec2((table.x + frame * table.y - base + 1u) | kCrowdStoreAddress | kCrowdVertexAddress, weight);
    }
    // The coarse frames follow the full clip. At the held end the phase is one
    // and the weight zero: the vertex stage reads the last frame alone.
    uint start = poses.x + (tier == 0u ? 0u : poses.y * poses.z);
    return uvec2((start + frame * poses.z - base + 1u) | kCrowdStoreAddress, weight);
}

#endif // OLO_CROWD_STORE_SAMPLING_GLSL
