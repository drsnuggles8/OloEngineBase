#pragma once

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <string>

namespace Kestrel::Construction
{
    // The steepest ground a building stands on, also the slope overlay's note. The
    // validator compares the cell normal against its cosine (kMinimumUp in the .cpp).
    inline constexpr f64 kMaximumBuildableSlopeDegrees = 18.0;

    // The ground under a footprint. Ground is the parcel's authored height field
    // plus the terrain delta of every present grade-kind record; a query may leave
    // one record's own delta out (Exclude), so a record's foundation is the ground
    // it was built on.
    struct GroundSample
    {
        // World height of the ground at the query's anchor point.
        f32 Height = 0.0f;
        // A hash of the mapping and every height the covered cells read.
        u64 Signature = 0;
        // The present grade-kind records whose offset reaches a sample the
        // covered cells read, and the clear-kind records that clear a sample
        // whose nearest-sample region the footprint overlaps, ascending by Id.
        OloEngine::TArray<u64> Grades;
        OloEngine::TArray<u64> Clears;
    };

    struct FootprintQuery
    {
        const Footprint* Shape = nullptr;
        glm::vec2 Anchor{ 0.0f };
        // Buildings: every covered cell must be buildable (kMaximumBuildableSlopeDegrees).
        bool CheckSlope = false;
        // The record whose own terrain delta the ground leaves out, or 0.
        u64 Exclude = 0;
    };

    enum class TerrainRead : u8
    {
        VerifySource,
        Preview,
    };

    // Validates and reads the ground under a footprint: inside the parcel, finite
    // heights, buildable when asked, on the terrain pinned at world start.
    [[nodiscard]] OloEngine::GameCommandVerdict SampleFootprint(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                const FootprintQuery& query, GroundSample& result,
                                                                TerrainRead read = TerrainRead::VerifySource);

    // The present records (not `exclude`) whose covered cells read any of the
    // ascending `samples`, in Id order: one verified read of the parcel for all.
    [[nodiscard]] OloEngine::GameCommandVerdict RecordsOnSamples(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                 const OloEngine::TArray<u32>& samples, u64 exclude,
                                                                 OloEngine::TArray<u64>& records, TerrainRead read = TerrainRead::VerifySource);

    // A grade-kind record's delta: every sample strictly inside the footprint is
    // brought to the world height `target`. `moved` is the cut plus fill in cubic
    // metres; `changed` the samples whose height it changes, ascending. `exclude`
    // is the record's own id (its delta is not part of the ground it grades).
    [[nodiscard]] OloEngine::GameCommandVerdict BuildGrade(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                           const Footprint& footprint, f32 target, u64 exclude, TerrainDelta& delta,
                                                           f64& moved, OloEngine::TArray<u32>& changed,
                                                           TerrainRead read = TerrainRead::VerifySource);

    // A clear-kind record's delta: every sample strictly inside the footprint.
    // `area` is the cleared area in square metres (one cell per sample).
    [[nodiscard]] OloEngine::GameCommandVerdict BuildClear(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                           const Footprint& footprint, ForestDelta& delta, f64& area,
                                                           TerrainRead read = TerrainRead::VerifySource);

    // The world height of the ground at a point, present grades applied; empty
    // outside the parcel or without readable terrain.
    [[nodiscard]] std::optional<f32> ReadGroundHeight(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point,
                                                      TerrainRead read = TerrainRead::Preview);

    // Many ground heights under one read of the parcel: `body` gets a height query
    // (empty outside the parcel) valid only during the call, which holds the
    // ground cache, so it must not read the ground any other way. A command's
    // read verifies the terrain source once, not once a point: the lift
    // engineering's profile (#1741). Refused when the parcel cannot be read.
    // `cells` adds the distances from `from` along the straight line to `to` where
    // it crosses a cell line of the parcel's height field: between two of them
    // the ground is one bilinear patch.
    using GroundHeightQuery = std::function<std::optional<f32>(glm::vec2)>;
    using GroundCellCrossings = std::function<void(glm::dvec2 from, glm::dvec2 to, OloEngine::TArray<f64>& distances)>;
    // The band ceiling also covers terrain away from either centre line.
    using GroundVisitor = std::function<void(const GroundHeightQuery&, const GroundCellCrossings&, const LiftLine::BandCeiling&)>;
    [[nodiscard]] OloEngine::GameCommandVerdict WithGroundHeights(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                  TerrainRead read,
                                                                  const GroundVisitor& body);

    // The same query over the authored heights alone: what the valley was before anybody
    // graded it, so an answer built from it holds for the whole game (Arrival, #2209).
    [[nodiscard]] OloEngine::GameCommandVerdict WithAuthoredHeights(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                    const std::function<void(const GroundHeightQuery&)>& body);

    // Whether a named trail covers the point or a clearing covers its nearest sample.
    [[nodiscard]] bool ReadForestCleared(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point);

    // Project the present designs onto the foliage exclusion splat channel.
    void ProjectTrails(const OloEngine::Scene& scene, KestrelConstructionComponent& site);
    inline constexpr u32 kTrailExclusionChannel = 7;
    [[nodiscard]] bool BuildTrailExclusion(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, u32 resolution,
                                           OloEngine::TArray<u8>& weights);

    void InitializeParcel(const OloEngine::Scene& scene, KestrelConstructionComponent& site);

    // The fingerprint of the ground: the parcel terrain's height field, its source
    // re-checked through the same throttled preview read placement uses (at most
    // every 250 ms) so a replaced height map shows without a placement first, and
    // the present grades; 0 without a height field.
    [[nodiscard]] u64 ReadHeightFingerprint(const OloEngine::Scene& scene, const KestrelConstructionComponent& site);

    // The parcel ground's gradient in percent (100 x rise over run) for each cell of
    // its height field, present grades applied, row-major, row 0 along the terrain's local z = 0
    // edge. `cells` is the side of the square grid (the height field's resolution
    // minus one). False, with `reason`, when the parcel has no readable terrain.
    [[nodiscard]] bool ReadParcelGradients(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                           OloEngine::TArray<f32>& percent, u32& cells, std::string& reason);
} // namespace Kestrel::Construction
