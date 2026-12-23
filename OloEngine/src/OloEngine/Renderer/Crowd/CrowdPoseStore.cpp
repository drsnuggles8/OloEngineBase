#include "OloEnginePCH.h"
#include "OloEngine/Renderer/Crowd/CrowdPoseStore.h"

#include "OloEngine/Renderer/Crowd/CrowdCull.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace OloEngine
{
    namespace
    {
        constexpr std::array<glm::mat4 InstanceData::*, 3> kLanes{
            &InstanceData::Transform, &InstanceData::Normal, &InstanceData::PrevTransform
        };
        constexpr u32 kPositionMax = (1u << 19u) - 1u;
        constexpr i32 kNormalMax = (1 << 9) - 1; // either side of zero, which is exact
        // Bit 29 set and bit 30 clear keep a word's float exponent in 64..127:
        // no zero, denormal, infinity or NaN for a driver to flush or quieten.
        constexpr u32 kFloatGuard = 0x20000000u;
        constexpr u32 kPayload = kFloatGuard - 1u;
        // Below what a vertex of a two-metre body can show: 0.01 mm of
        // translation, and as much again from a rotation at one metre.
        constexpr f32 kSamePose = 1.0e-5f;

        [[nodiscard]] bool IsAffine(const glm::mat4& matrix)
        {
            constexpr f32 kTolerance = 1.0e-5f;
            return std::abs(matrix[0][3]) <= kTolerance && std::abs(matrix[1][3]) <= kTolerance &&
                   std::abs(matrix[2][3]) <= kTolerance && std::abs(matrix[3][3] - 1.0f) <= kTolerance;
        }

        [[nodiscard]] bool SamePoses(const CrowdStoredClip& a, const CrowdStoredClip& b)
        {
            if (a.FrameCount != b.FrameCount || a.BoneCount != b.BoneCount)
                return false;
            for (u32 frame = 0; frame < a.FrameCount; ++frame)
                for (u32 bone = 0; bone < a.BoneCount; ++bone)
                {
                    const glm::mat4 left = a.Bone(frame, bone);
                    const glm::mat4 right = b.Bone(frame, bone);
                    for (i32 column = 0; column < 4; ++column)
                        for (i32 row = 0; row < 3; ++row)
                            if (!(std::abs(left[column][row] - right[column][row]) <= kSamePose))
                                return false;
                }
            return true;
        }

        // `frames` of `clip` in the store's layout, appended to `out`.
        [[nodiscard]] bool AppendFrames(const CrowdClip& clip, TArray<InstanceData>& out)
        {
            const u32 stride = CrowdStoreLayout::BoneRecords(clip.BoneCount);
            const i32 first = out.Num();
            out.SetNum(first + static_cast<i32>(clip.FrameCount * stride));
            for (u32 frame = 0; frame < clip.FrameCount; ++frame)
                for (u32 bone = 0; bone < clip.BoneCount; ++bone)
                {
                    const glm::mat4& matrix = clip.Bone(frame, bone);
                    if (!IsAffine(matrix))
                        return false;
                    PackCrowdBone(out[first + static_cast<i32>(frame * stride + bone / CrowdStoreLayout::kBonesPerRecord)],
                                  bone % CrowdStoreLayout::kBonesPerRecord, matrix);
                }
            return true;
        }
    } // namespace

    void PackCrowdBone(InstanceData& record, u32 lane, const glm::mat4& matrix)
    {
        for (i32 row = 0; row < 3; ++row)
            (record.*kLanes[static_cast<sizet>(row)])[static_cast<i32>(lane)] = glm::vec4(matrix[0][row], matrix[1][row], matrix[2][row], matrix[3][row]);
    }

    glm::mat4 UnpackCrowdBone(const InstanceData& record, u32 lane)
    {
        glm::mat4 matrix(1.0f);
        for (i32 row = 0; row < 3; ++row)
        {
            const glm::vec4& values = (record.*kLanes[static_cast<sizet>(row)])[static_cast<i32>(lane)];
            for (i32 column = 0; column < 4; ++column)
                matrix[column][row] = values[column];
        }
        return matrix;
    }

    glm::vec3 CrowdPositionStep(const CrowdVertexBound& bound)
    {
        return bound.Extent / static_cast<f32>(kPositionMax);
    }

    f32 CrowdNormalStep(const CrowdVertexBound& bound)
    {
        return bound.NormalReach / static_cast<f32>(kNormalMax);
    }

    std::array<u32, 3> PackCrowdVertex(const CrowdPosedVertex& vertex, const CrowdVertexBound& bound)
    {
        u64 position = 0;
        for (i32 axis = 0; axis < 3; ++axis)
        {
            const f32 fraction = bound.Extent[axis] > 0.0f ? (vertex.Position[axis] - bound.Min[axis]) / bound.Extent[axis] : 0.0f;
            const auto step = static_cast<u64>(std::lround(std::clamp(fraction, 0.0f, 1.0f) * static_cast<f32>(kPositionMax)));
            position |= step << static_cast<u32>(19 * axis);
        }
        const auto encode = [&bound](f32 value)
        {
            const f32 fraction = bound.NormalReach > 0.0f ? std::clamp(value / bound.NormalReach, -1.0f, 1.0f) : 0.0f;
            return static_cast<u32>(static_cast<i32>(std::lround(fraction * static_cast<f32>(kNormalMax))) + kNormalMax);
        };
        // Thirty bits in a word with 29 free ones below the guard: the last of
        // them is the float's sign.
        const u32 z = encode(vertex.Normal.z);
        return { kFloatGuard | static_cast<u32>(position & kPayload),
                 kFloatGuard | static_cast<u32>((position >> 29u) & kPayload),
                 kFloatGuard | encode(vertex.Normal.x) | (encode(vertex.Normal.y) << 10u) | ((z & 0x1FFu) << 20u) | ((z & 0x200u) << 22u) };
    }

    // The twin of OloCrowdStoreVertex in include/SkeletalDeformation.glsl.
    CrowdPosedVertex UnpackCrowdVertex(const std::array<u32, 3>& words, const CrowdVertexBound& bound)
    {
        const glm::uvec3 position{ words[0] & kPositionMax,
                                   ((words[0] >> 19u) & 0x3FFu) | ((words[1] & 0x1FFu) << 10u),
                                   (words[1] >> 9u) & kPositionMax };
        const glm::ivec3 normal = glm::ivec3(glm::uvec3{ words[2] & 0x3FFu, (words[2] >> 10u) & 0x3FFu, ((words[2] >> 20u) & 0x1FFu) | ((words[2] >> 22u) & 0x200u) }) - kNormalMax;
        return { bound.Min + glm::vec3(position) * CrowdPositionStep(bound), glm::vec3(normal) * CrowdNormalStep(bound) };
    }

    i32 CrowdPoseStore::Acquire(const Skeleton& rig, const Ref<AnimationClip>& clip)
    {
        CrowdClip full;
        if (!BakeCrowdClip(rig, clip, full))
            return kNone;
        CrowdStoredClip baked;
        baked.FrameCount = full.FrameCount;
        baked.BoneCount = full.BoneCount;
        baked.Coarse = SampleCoarseCrowdClip(full);
        if (baked.Coarse.FrameCount != CrowdCoarseIntervals + 1u)
            return kNone;
        baked.Records.Reserve(static_cast<i32>((full.FrameCount + baked.Coarse.FrameCount) * CrowdStoreLayout::BoneRecords(full.BoneCount)));
        if (!AppendFrames(full, baked.Records) || !AppendFrames(baked.Coarse, baked.Records))
            return kNone;

        i32 vacant = kNone;
        for (i32 i = 0; i < m_Clips.Num(); ++i)
        {
            if (m_Clips[i].References == 0u)
            {
                if (vacant == kNone)
                    vacant = i;
            }
            else if (SamePoses(m_Clips[i], baked))
            {
                ++m_Clips[i].References;
                return i;
            }
        }
        baked.References = 1u;
        if (vacant == kNone)
            return m_Clips.Add(MoveTemp(baked));
        m_Clips[vacant] = MoveTemp(baked);
        return vacant;
    }

    std::optional<CrowdPoseStore::Range> CrowdPoseStore::Release(i32 index)
    {
        if (index < 0 || index >= m_Clips.Num() || m_Clips[index].References == 0u || --m_Clips[index].References != 0u)
            return std::nullopt;
        CrowdStoredClip clip = MoveTemp(m_Clips[index]);
        m_Clips[index] = CrowdStoredClip{};
        if (!clip.Offset)
            return std::nullopt;
        return Range{ *clip.Offset, static_cast<u32>(clip.Records.Num()) };
    }

    u32 CrowdPoseStore::Num() const
    {
        return static_cast<u32>(std::ranges::count_if(m_Clips, [](const CrowdStoredClip& clip)
                                                      { return clip.References != 0u; }));
    }
} // namespace OloEngine
