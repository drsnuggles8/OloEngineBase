#pragma once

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
        /// std::vector, like Order and Pose: the caster builders write and read
        /// these types, and a TArray would be a copy at each hand-over.
        std::vector<u32> StrandOrder;
        std::vector<GroomCasterLocalBox> LocalBoxes;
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
                   static_cast<u64>(StrandOrder.capacity()) * sizeof(u32) +
                   static_cast<u64>(LocalBoxes.capacity()) * sizeof(GroomCasterLocalBox);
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
        std::vector<u32>& strandOrder = prepared.StrandOrder;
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
            if (restStream)
            {
                prepared.LocalBoxes = measures != nullptr
                                          ? measures->LocalBoxes
                                          : CollectGroomCasterLocalBoxes(vertices, indices, strandFirstIndex);
            }
            prepared.Pose = BuildGroomCasterPose(prepared.Order.Runs, strandOrder, strands, strandCurves, *binding,
                                                 prepared.LocalBoxes, influence);
        }
        if (binding == nullptr || !restStream)
        {
            // Nothing re-poses a stream that is not a bound coat's rest stream.
            std::vector<u32>().swap(prepared.StrandOrder);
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
        if (!prepared.IsUsable() || prepared.StrandOrder.empty())
        {
            return false;
        }
        prepared.Pose = BuildGroomCasterPose(prepared.Order.Runs, prepared.StrandOrder, strands, strandCurves, binding,
                                             prepared.LocalBoxes, influence);
        return true;
    }
} // namespace OloEngine
