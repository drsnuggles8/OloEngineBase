#pragma once

#include "OloEngine/Animation/AnimationClip.h"
#include "OloEngine/Animation/Skeleton.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/Crowd/CrowdClip.h"
#include "OloEngine/Renderer/Instancing/InstanceData.h"

#include <array>
#include <optional>
#include <span>

#include <glm/glm.hpp>

namespace OloEngine
{
    // How the crowd's shared pose store packs its data (#1928, #1748). The unit
    // is InstanceData, because the draws reach the store through instances[]:
    // it lies behind the lists of surviving members in the same buffer. The
    // twin of these numbers is include/SkeletalDeformation.glsl.
    struct CrowdStoreLayout
    {
        // A bone is the upper three rows of its skinning matrix. Row r of bone
        // b is column b % 4 of the record's r-th matrix, so a shader picks the
        // bone with an index and no branch.
        static constexpr u32 kBonesPerRecord = 4;
        // A posed vertex is three words. Word w of vertex v is component
        // v % 4 of column v / 4 of the record's w-th matrix.
        static constexpr u32 kVerticesPerRecord = 16;
        // Tags of a pose address (InstanceData::CrowdPose x and y).
        static constexpr u32 kStoreAddress = 0x40000000u;  // this layout, not CrowdClip's
        static constexpr u32 kVertexAddress = 0x80000000u; // posed vertices, not bones

        [[nodiscard]] static constexpr u32 BoneRecords(u32 bones)
        {
            return (bones + kBonesPerRecord - 1u) / kBonesPerRecord;
        }
        // One frame of a vertex table: a header, then the packed vertices.
        [[nodiscard]] static constexpr u32 VertexRecords(u32 vertices)
        {
            return 1u + (vertices + kVerticesPerRecord - 1u) / kVerticesPerRecord;
        }
    };

    // The matrix must be affine: the fourth row is not stored.
    void PackCrowdBone(InstanceData& record, u32 lane, const glm::mat4& matrix);
    [[nodiscard]] glm::mat4 UnpackCrowdBone(const InstanceData& record, u32 lane);

    // The box all frames of one vertex table lie in. Positions are 19-bit
    // fractions of it: 4 micrometres on a two-metre guest.
    struct CrowdVertexBound
    {
        glm::vec3 Min{ 0.0f };
        glm::vec3 Extent{ 0.0f };
        f32 NormalReach = 1.0f; // the largest component of any normal
    };
    // The distance between two neighbouring packed positions, per axis, and
    // between two neighbouring values of a packed normal's component.
    [[nodiscard]] glm::vec3 CrowdPositionStep(const CrowdVertexBound& bound);
    [[nodiscard]] f32 CrowdNormalStep(const CrowdVertexBound& bound);
    // The normal as skinning leaves it, NOT normalised: a blend of two bones is
    // shorter than one, and its share of an interpolated sample is too.
    struct CrowdPosedVertex
    {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 0.0f, 1.0f };
    };
    // The words are read through float lanes, so each one is a normal, finite
    // float whatever it encodes.
    [[nodiscard]] std::array<u32, 3> PackCrowdVertex(const CrowdPosedVertex& vertex, const CrowdVertexBound& bound);
    [[nodiscard]] CrowdPosedVertex UnpackCrowdVertex(const std::array<u32, 3>& words, const CrowdVertexBound& bound);

    // One clip's skinning matrices as the store holds them.
    struct CrowdStoredClip
    {
        // Every frame of the full clip, then the CrowdCoarseIntervals + 1
        // coarse frames the mid and far tiers sample.
        TArray<InstanceData> Records;
        CrowdClip Coarse; // the same coarse frames unpacked, to pose vertex tables and ray proxies on the CPU
        u32 FrameCount = 0;
        u32 BoneCount = 0;
        u32 References = 0;
        std::optional<u32> Offset; // first record in the GPU store, once it is there

        [[nodiscard]] glm::mat4 Bone(u32 frame, u32 bone) const
        {
            return UnpackCrowdBone(Records[static_cast<i32>(frame * CrowdStoreLayout::BoneRecords(BoneCount) + bone / CrowdStoreLayout::kBonesPerRecord)],
                                   bone % CrowdStoreLayout::kBonesPerRecord);
        }
    };

    template<>
    struct TIsTriviallyRelocatable<CrowdStoredClip>
    {
        using Record = CrowdStoredClip;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::Records)> &&
                                      TIsTriviallyRelocatable_V<decltype(CrowdClip::Atlas)> &&
                                      TIsTriviallyRelocatable_V<decltype(CrowdClip::FrameCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(CrowdClip::BoneCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(CrowdClip::Duration)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::FrameCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::BoneCount)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::References)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Offset)>;
    };

    // The clips every body of a crowd renderer shares, in CPU memory. A skinning
    // matrix depends on the clip and the rig, never on the body, so bodies that
    // import the same rig and clip get one entry. The key is the result: two
    // clips are the same when every matrix of every frame is.
    class CrowdPoseStore
    {
      public:
        static constexpr i32 kNone = -1;

        // The entry of `clip` played on `rig`, with one reference for the
        // caller. kNone for a clip that cannot be sampled, a palette outside the
        // supported size, or a matrix that is not affine.
        [[nodiscard]] i32 Acquire(const Skeleton& rig, const Ref<AnimationClip>& clip);
        // Drops a reference. The last one empties the entry and returns the
        // range its records had in the GPU store, for the caller to free.
        struct Range
        {
            u32 First = 0;
            u32 Count = 0;
        };
        [[nodiscard]] std::optional<Range> Release(i32 index);

        [[nodiscard]] CrowdStoredClip& operator[](i32 index)
        {
            return m_Clips[index];
        }
        [[nodiscard]] const CrowdStoredClip& operator[](i32 index) const
        {
            return m_Clips[index];
        }
        // Entries in use, not the size of the table.
        [[nodiscard]] u32 Num() const;

      private:
        TArray<CrowdStoredClip> m_Clips;
    };
} // namespace OloEngine
