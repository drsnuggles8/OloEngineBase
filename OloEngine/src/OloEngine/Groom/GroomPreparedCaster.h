#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Groom/GroomBinding.h"
#include "OloEngine/Groom/GroomCasterPose.h"
#include "OloEngine/Groom/GroomGuideInfluence.h"
#include "OloEngine/Groom/GroomStrandMesh.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <vector>

namespace OloEngine
{
    // The CPU half of a stream's shadow caster (#1839): its order and, for a
    // bound coat, its pose. Pure CPU, so a worker can build it beside the
    // stream it describes; GroomRenderPass::CreateCasterStream adds the GPU
    // half (the index buffer and its vertex array) on the main thread.
    struct GroomPreparedCaster
    {
        GroomCasterOrder Order;
        GroomCasterPose Pose;
        /// What the pose was built from beside the order, kept for a rest
        /// stream so the pose can be built again for another guide influence
        /// table (RepositionGroomCaster) without the stream's vertices.
        TArray<u32> StrandOrder;
        TArray<GroomCasterLocalBox> LocalBoxes;
        /// The longest strand's length along it (#1615).
        f32 MaxStrandLength = 0.0f;

        /// False when the stream gave no caster order: the stream then casts
        /// whole, as every caller did before the runs.
        [[nodiscard]] bool IsUsable() const noexcept
        {
            return !Order.Runs.empty();
        }

        [[nodiscard]] u64 CpuBytes() const noexcept
        {
            return static_cast<u64>(Order.Indices.capacity()) * sizeof(u32) +
                   static_cast<u64>(Order.Runs.capacity()) * sizeof(GroomCasterRun) + Pose.CpuBytes() +
                   static_cast<u64>(StrandOrder.GetAllocatedSize()) + LocalBoxes.GetAllocatedSize();
        }
    };

    /// The caster of a stream just built (BuildGroomStrandMesh or a rest build):
    /// its order, one run per group of `strands`, and for a bound coat its runs'
    /// pose from `strandCurves` and `binding`. `restStream` says the vertices
    /// are in each root's bind frame. `measures`, for a rest stream built
    /// streamed (#1608), is read in place of `vertices`. Not usable when the
    /// order does not cover `indices`.
    [[nodiscard]] inline GroomPreparedCaster PrepareGroomCaster(std::span<const GroomStrandVertex> vertices,
                                                                std::span<const u32> indices,
                                                                std::span<const u32> strandFirstIndex,
                                                                std::span<const GroomCasterStrand> strands,
                                                                std::span<const u32> strandCurves,
                                                                const GroomBindingAsset* binding, bool restStream,
                                                                const GroomGuideInfluenceTable* influence,
                                                                const GroomRestStreamMeasures* measures)
    {
        GroomPreparedCaster prepared;
        std::vector<u32> strandOrder; // the builder's own type, kept below as a TArray
        prepared.Order = measures != nullptr
                             ? BuildGroomCasterOrder(std::span<const GroomCasterSegment>(measures->CasterSegments), indices,
                                                     strandFirstIndex, strands, &strandOrder)
                             : BuildGroomCasterOrder(vertices, indices, strandFirstIndex, strands, &strandOrder);
        if (prepared.Order.Indices.size() != indices.size() || prepared.Order.Runs.empty())
        {
            return {};
        }
        // What a bound coat's runs are re-posed from (#1533): each run's
        // strands by root triangle, empty where nothing describes them.
        if (binding != nullptr)
        {
            // A rest stream's vertices are each strand's points in its bind
            // frame: its boxes there are exact. A posed stream's are not.
            std::vector<GroomCasterLocalBox> collected;
            if (restStream && measures == nullptr)
            {
                collected = CollectGroomCasterLocalBoxes(vertices, indices, strandFirstIndex);
            }
            const std::span<const GroomCasterLocalBox> localBoxes =
                !restStream           ? std::span<const GroomCasterLocalBox>{}
                : measures != nullptr ? std::span<const GroomCasterLocalBox>(measures->LocalBoxes)
                                      : std::span<const GroomCasterLocalBox>(collected);
            prepared.Pose = BuildGroomCasterPose(prepared.Order.Runs, strandOrder, strands, strandCurves, *binding,
                                                 localBoxes, influence);
            // A bound coat's rest stream keeps what its pose was built from.
            if (restStream)
            {
                prepared.StrandOrder.Append(strandOrder.data(), static_cast<i32>(strandOrder.size()));
                prepared.LocalBoxes.Append(localBoxes.data(), static_cast<i32>(localBoxes.size()));
            }
        }
        for (const GroomCasterStrand& strand : strands)
        {
            if (std::isfinite(strand.Length))
            {
                prepared.MaxStrandLength = std::max(prepared.MaxStrandLength, strand.Length);
            }
        }
        return prepared;
    }

    /// The pose of a prepared rest-stream caster built again for `influence`
    /// (#1839): per strand, from the order and boxes it kept, so a request
    /// whose guide influence table differs from the one the worker had need
    /// not walk the stream's vertices. False when the caster kept nothing to
    /// build it from.
    [[nodiscard]] inline bool RepositionGroomCaster(GroomPreparedCaster& prepared,
                                                    std::span<const GroomCasterStrand> strands,
                                                    std::span<const u32> strandCurves,
                                                    const GroomBindingAsset& binding,
                                                    const GroomGuideInfluenceTable* influence)
    {
        if (!prepared.IsUsable() || prepared.StrandOrder.IsEmpty())
        {
            return false;
        }
        prepared.Pose = BuildGroomCasterPose(
            prepared.Order.Runs,
            std::span<const u32>(prepared.StrandOrder.GetData(), static_cast<sizet>(prepared.StrandOrder.Num())), strands,
            strandCurves, binding,
            std::span<const GroomCasterLocalBox>(prepared.LocalBoxes.GetData(), static_cast<sizet>(prepared.LocalBoxes.Num())),
            influence);
        return true;
    }
} // namespace OloEngine
