#pragma once

#include "OloEngine/Asset/AssetSystem/RepresentationStreaming.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomStrandMesh.h"

#include <span>
#include <vector>

namespace OloEngine
{
    // =========================================================================
    // A coat's self-shadow volume baked at rest, prepared off the main thread
    // (#1895).
    //
    // A coat that changes tier gets a new cache entry and so a new rest bake:
    // the walk through the coat authoring, the binning and the packing were
    // 83-152 ms of one frame on the acceptance scene, after #1839 moved the
    // tier's strand stream off it. Everything here reads only the immutable
    // asset and the settings copied into the job, so a task worker runs it;
    // the pass keeps the main-thread half -- the body it marks (cached per
    // body), the textures and the upload -- and draws the coat's previous
    // tier's volume until this lands.
    // =========================================================================

    /// Packs a density volume into the texels the pass uploads: RGBA16F, or
    /// RGBA32F for a density a half would overflow. Returns true for half.
    /// The pass's inline bake packs through this too, so the two cannot differ.
    bool PackGroomCoatVolume(const GroomCoatShadow::DensityVolume& volume, std::vector<u16>& halfTexels,
                             std::vector<f32>& floatTexels);

    /// The segments a rest bake samples from: with coat authoring (`coat`
    /// active), the drawn strands' walk; without, the asset sampled at the
    /// strand budget's stride, width-compensated as the drawn coat is (#1428).
    /// Object space, the request's width scale not yet applied. The pass's
    /// own walk (AcquireRestWalk) is this function.
    void WalkGroomRestCoat(const GroomAsset& groom, const GroomStrandBuildSettings& build, const GroomCoatContext* coat,
                           std::vector<GroomRestCentreline>& lineScratch,
                           std::vector<GroomCoatShadow::CoatSegment>& segmentScratch,
                           TArray<GroomCoatShadow::CoatSegment>& outSegments);

    /// What a worker needs to bake a rest volume: copies and reference-counted
    /// immutable assets only.
    struct GroomRestCoatBakeJob
    {
        Ref<GroomAsset> Groom;
        GroomStrandBuildSettings Build;
        GroomCoatSettings Coat;
        /// The walk the pass already keeps for this budget, or empty (then the
        /// worker walks, and hands the walk back to be kept). `WalkOwner`
        /// keeps those segments alive; the pass never rewrites a kept walk's
        /// segments.
        Ref<RefCounted> WalkOwner;
        std::span<const GroomCoatShadow::CoatSegment> Walked;
        /// The kept walk's occupancy, which the subset stride comes from
        /// (rules 2-4 and 7 of groom-coat-bake-cost.md); 0 for none yet.
        u32 WalkOccupiedVoxels = 0;
        u32 WalkOccupancyResolution = 0;
        u32 Resolution = 0;
        f32 WidthScale = 1.0f;
        f32 SegmentsPerOccupiedVoxel = 0.0f;
    };

    /// The worker's output: the binned volume (whose body the pass marks), its
    /// packed texels, and what the pass records of the bake.
    struct FPreparedCoatVolume final : public FRepresentationPayload
    {
        GroomCoatShadow::DensityVolume Volume;
        bool Half = true;
        std::vector<u16> HalfTexels;
        std::vector<f32> FloatTexels;
        u32 OccupiedVoxels = 0;
        u32 Emitted = 0;
        /// The subset the bake took of the walk, and its share of it.
        u32 Stride = 1;
        f32 RadiusExtent = 1.0f;
        /// The walk made here (empty when the job carried one), for the pass to keep.
        TArray<GroomCoatShadow::CoatSegment> Walk;
        bool Walked = false;
        /// A pose bake's: the drawn pose it was binned from (the pass captures
        /// it as the baked pose, so drift is measured against what was baked),
        /// its subset stride and the full pose's segment count.
        std::vector<GroomCoatShadow::CoatSegment> Pose;
        bool FromPose = false;
        u32 PoseStride = 1;
        u64 FullPoseSegments = 0;
        u64 Microseconds = 0;

        [[nodiscard]] const void* Texels() const noexcept
        {
            return Half ? static_cast<const void*>(HalfTexels.data()) : static_cast<const void*>(FloatTexels.data());
        }
        [[nodiscard]] sizet TexelBytes() const noexcept
        {
            return Half ? HalfTexels.size() * sizeof(u16) : FloatTexels.size() * sizeof(f32);
        }
        [[nodiscard]] u64 GetCpuBytes() const noexcept override;
    };

    /// Walks (when the job carries no walk), subsamples, bins and packs. Null
    /// when there is nothing to bake: no segments, a width scale that is not a
    /// positive finite number, or a volume that could not be binned.
    [[nodiscard]] Ref<FPreparedCoatVolume> PrepareGroomRestCoatVolume(const GroomRestCoatBakeJob& job);

    /// A posed coat's first bake on a new tier (#1895): the drawn pose, copied
    /// the frame it was asked for, with what the inline pose bake reads beside
    /// it (GroomRenderPass::AcquireCoatVolume).
    struct GroomPoseCoatBakeJob
    {
        std::vector<GroomCoatShadow::CoatSegment> Pose;
        f32 WidthScale = 1.0f;
        u32 Resolution = 0;
        /// The subset's share of the full pose's segments (rule 7 of
        /// groom-coat-bake-cost.md), 1 for a full bake.
        f32 RadiusExtent = 1.0f;
        u32 PoseStride = 1;
        u64 FullPoseSegments = 0;
    };

    /// Turns the pose into segments at the width scale, bins and packs, as the
    /// inline pose bake does. Null when nothing is emitted or binned.
    [[nodiscard]] Ref<FPreparedCoatVolume> PrepareGroomPoseCoatVolume(GroomPoseCoatBakeJob job);
} // namespace OloEngine
