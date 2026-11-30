#include "OloEnginePCH.h"
#include "OloEngine/Groom/GroomPreparedCoatVolume.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace OloEngine
{
    bool PackGroomCoatVolume(const GroomCoatShadow::DensityVolume& volume, std::vector<u16>& halfTexels,
                             std::vector<f32>& floatTexels)
    {
        // ONE RGBA texture: xyz = mean fibre direction * coherence, w = areal
        // density (see GroomRenderPass::BakeCoatVolume). RGBA16F unless the
        // densest voxel would overflow a half.
        const sizet voxels = static_cast<sizet>(volume.Dimensions.x) * static_cast<sizet>(volume.Dimensions.y) *
                             static_cast<sizet>(volume.Dimensions.z);
        constexpr f32 kLargestHalf = 65504.0f;
        f32 densest = 0.0f;
        for (const f32 density : volume.Density)
        {
            densest = std::max(densest, density);
        }
        const bool half = densest < kLargestHalf;
        if (half)
        {
            halfTexels.resize(voxels * 4u);
            for (sizet i = 0; i < voxels; ++i)
            {
                halfTexels[i * 4u + 0u] = glm::packHalf1x16(volume.Direction[i].x);
                halfTexels[i * 4u + 1u] = glm::packHalf1x16(volume.Direction[i].y);
                halfTexels[i * 4u + 2u] = glm::packHalf1x16(volume.Direction[i].z);
                halfTexels[i * 4u + 3u] = glm::packHalf1x16(volume.Density[i]);
            }
        }
        else
        {
            floatTexels.resize(voxels * 4u);
            for (sizet i = 0; i < voxels; ++i)
            {
                floatTexels[i * 4u + 0u] = volume.Direction[i].x;
                floatTexels[i * 4u + 1u] = volume.Direction[i].y;
                floatTexels[i * 4u + 2u] = volume.Direction[i].z;
                floatTexels[i * 4u + 3u] = volume.Density[i];
            }
        }
        return half;
    }

    void WalkGroomRestCoat(const GroomAsset& groom, const GroomStrandBuildSettings& build, const GroomCoatContext* coat,
                           std::vector<GroomRestCentreline>& lineScratch,
                           std::vector<GroomCoatShadow::CoatSegment>& segmentScratch,
                           TArray<GroomCoatShadow::CoatSegment>& outSegments)
    {
        if (coat != nullptr && coat->IsActive())
        {
            (void)BuildGroomRestCentrelines(groom, build, coat, lineScratch);
            outSegments.Reserve(static_cast<i32>(lineScratch.size()));
            for (const GroomRestCentreline& line : lineScratch)
            {
                // The walk's radii carry the coat's width and each role's stride
                // compensation; the request's width scale is applied per bake.
                outSegments.Add(GroomCoatShadow::CoatSegment{ line.P0, line.P1, line.Radius0, line.Radius1 });
            }
            return;
        }
        GroomCoatShadow::CoatSampleSettings sampleSettings;
        sampleSettings.MaxStrands = build.MaxStrands;
        sampleSettings.MaxSegments = build.MaxSegments;
        // COMPENSATED AS THE DRAWN COAT IS (#1428). A bound coat's bake reads
        // the drawn stream, whose radii carry the LOD's width compensation, so
        // it stores the coat's fibre area at every LOD step; this samples the
        // asset at its own uniform stride, so it takes the same compensation
        // for that stride, under the same cap. With no LOD the cap is 1: a coat
        // AUTHORED sparse through m_MaxRenderStrands is drawn sparse and
        // shadows sparse (rule 3 of groom-coat-self-shadowing.md). The
        // request's width scale is applied per bake, not here.
        const u32 curves = groom.GetCurveCount();
        const u32 sampleStride = curves > build.MaxStrands && build.MaxStrands > 0u
                                     ? (curves + build.MaxStrands - 1u) / build.MaxStrands
                                     : 1u;
        sampleSettings.WidthScale = GroomRoleWidthCompensation(curves, sampleStride, build.MaxWidthCompensation);
        sampleSettings.GuidesOnly = build.GuidesOnly;
        // IDENTITY, not the model matrix: the bake is in OBJECT space so a coat
        // that moves reuses it. GroomStrand.glsl transforms the shading point
        // back through u_GroomCoatWorldToObject.
        (void)GroomCoatShadow::BuildCoatSegments(groom, glm::mat4(1.0f), sampleSettings, segmentScratch);
        outSegments.Append(segmentScratch.data(), static_cast<i32>(segmentScratch.size()));
    }

    u64 FPreparedCoatVolume::GetCpuBytes() const noexcept
    {
        return static_cast<u64>(Volume.Density.capacity()) * sizeof(f32) +
               static_cast<u64>(Volume.Direction.capacity()) * sizeof(glm::vec3) +
               static_cast<u64>(Volume.Body.capacity()) * sizeof(glm::u8vec4) +
               static_cast<u64>(HalfTexels.capacity()) * sizeof(u16) +
               static_cast<u64>(FloatTexels.capacity()) * sizeof(f32) + static_cast<u64>(Walk.GetAllocatedSize()) +
               static_cast<u64>(Pose.capacity()) * sizeof(GroomCoatShadow::CoatSegment);
    }

    Ref<FPreparedCoatVolume> PrepareGroomPoseCoatVolume(GroomPoseCoatBakeJob job)
    {
        const auto start = std::chrono::steady_clock::now();
        if (job.Pose.empty() || job.Resolution == 0u || !std::isfinite(job.WidthScale) || !(job.WidthScale > 0.0f))
        {
            return nullptr;
        }
        auto prepared = Ref<FPreparedCoatVolume>::Create();
        std::vector<GroomCoatShadow::CoatSegment> segments;
        prepared->Emitted = GroomCoatShadow::BuildCoatSegmentsFromPose(job.Pose, job.WidthScale, segments);
        if (prepared->Emitted == 0u)
        {
            return nullptr;
        }
        GroomCoatShadow::DensityVolumeSettings settings;
        settings.Resolution = job.Resolution;
        settings.RadiusExtent = job.RadiusExtent;
        GroomCoatShadow::DensityVolumeBuildStats stats;
        if (!GroomCoatShadow::BuildDensityVolume(segments, settings, prepared->Volume, &stats))
        {
            return nullptr;
        }
        prepared->OccupiedVoxels = stats.OccupiedVoxels;
        prepared->Half = PackGroomCoatVolume(prepared->Volume, prepared->HalfTexels, prepared->FloatTexels);
        prepared->RadiusExtent = job.RadiusExtent;
        prepared->Stride = job.PoseStride;
        prepared->FromPose = true;
        prepared->PoseStride = job.PoseStride;
        prepared->FullPoseSegments = job.FullPoseSegments;
        prepared->Pose = std::move(job.Pose);
        prepared->Microseconds = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        return prepared;
    }

    Ref<FPreparedCoatVolume> PrepareGroomRestCoatVolume(const GroomRestCoatBakeJob& job)
    {
        const auto start = std::chrono::steady_clock::now();
        // A width scale that is not a positive finite number bakes nothing, as
        // the inline bake refuses it: zero or NaN radii would bake an empty or
        // poisoned volume rather than none.
        if (!job.Groom || job.Resolution == 0u || !std::isfinite(job.WidthScale) || !(job.WidthScale > 0.0f))
        {
            return nullptr;
        }
        auto prepared = Ref<FPreparedCoatVolume>::Create();
        std::span<const GroomCoatShadow::CoatSegment> walked = job.Walked;
        if (!job.WalkOwner)
        {
            const GroomCoatContext coat{ &job.Coat, job.Groom->GetGroupCoats() };
            std::vector<GroomRestCentreline> lines;
            std::vector<GroomCoatShadow::CoatSegment> scratch;
            WalkGroomRestCoat(*job.Groom, job.Build, &coat, lines, scratch, prepared->Walk);
            prepared->Walked = true;
            walked = { prepared->Walk.GetData(), static_cast<sizet>(prepared->Walk.Num()) };
        }

        // The subset the inline bake takes (AcquireCoatVolume): from the walk's
        // occupancy, scaled to this resolution on the safe side.
        prepared->Stride = GroomCoatShadow::CoatBakeSubsetStride(
            walked.size(),
            GroomCoatShadow::EstimateCoatOccupiedVoxels(job.WalkOccupiedVoxels, job.WalkOccupancyResolution,
                                                        job.Resolution),
            job.SegmentsPerOccupiedVoxel);
        std::vector<GroomCoatShadow::CoatSegment> segments;
        (void)GroomCoatShadow::SubsampleCoatSegments(walked, prepared->Stride, segments);
        for (GroomCoatShadow::CoatSegment& segment : segments)
        {
            segment.RadiusA *= job.WidthScale;
            segment.RadiusB *= job.WidthScale;
        }
        prepared->RadiusExtent = segments.size() < walked.size() && !walked.empty()
                                     ? static_cast<f32>(segments.size()) / static_cast<f32>(walked.size())
                                     : 1.0f;
        prepared->Emitted = static_cast<u32>(segments.size());
        if (segments.empty())
        {
            return nullptr;
        }

        GroomCoatShadow::DensityVolumeSettings settings;
        settings.Resolution = job.Resolution;
        settings.RadiusExtent = prepared->RadiusExtent;
        GroomCoatShadow::DensityVolumeBuildStats stats;
        if (!GroomCoatShadow::BuildDensityVolume(segments, settings, prepared->Volume, &stats))
        {
            return nullptr;
        }
        prepared->OccupiedVoxels = stats.OccupiedVoxels;
        prepared->Half = PackGroomCoatVolume(prepared->Volume, prepared->HalfTexels, prepared->FloatTexels);
        prepared->Microseconds = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
        return prepared;
    }
} // namespace OloEngine
