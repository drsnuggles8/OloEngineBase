#pragma once

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionPad.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <glm/glm.hpp>

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace Kestrel::Construction
{
    // The steepest ground a building stands on, also the slope overlay's note. The
    // validator compares the cell normal against its cosine (kMinimumUp in the .cpp).
    inline constexpr f64 kMaximumBuildableSlopeDegrees = 18.0;

    // The ground a query reads when one record's deltas are not the ones it holds:
    // the ground without them (a foundation, an undo), or with others in their
    // place (a placement being quoted). Empty, it is the ground as it is. The deltas are borrowed for the query.
    struct GroundChange
    {
        u64 Record = 0;
        const OloEngine::TArray<TerrainDelta>* Deltas = nullptr;
        // A second record whose deltas are left out: another record's foundation
        // on the changed ground.
        u64 Without = 0;
        // Not zero: every record after this one is left out, as the ground was when it was built.
        u64 Until = 0;
    };

    // The ground under a footprint. Ground is the parcel's authored height field
    // plus the terrain deltas of every present record: gradings, and the level
    // pads of buildings and lift stations (#2157).
    struct GroundSample
    {
        // World height of the ground at the query's anchor point.
        f32 Height = 0.0f;
        // A hash of the mapping and every height the covered cells read.
        u64 Signature = 0;
        // The present grade-kind records whose offset reaches a sample the
        // covered cells read, and the clear-kind records that clear a sample
        // whose nearest-sample region the footprint overlaps, ascending by Id.
        // Another record's level pad is not a grading: nothing has to name it.
        OloEngine::TArray<u64> Grades;
        OloEngine::TArray<u64> Clears;
    };

    struct FootprintQuery
    {
        const Footprint* Shape = nullptr;
        glm::vec2 Anchor{ 0.0f };
        // Buildings: every covered cell must be buildable (kMaximumBuildableSlopeDegrees)
        // on the mountain and its gradings. The bank of a neighbour's pad does not count
        // against a site: the new pad replaces it.
        bool CheckSlope = false;
        GroundChange Change;
    };

    enum class TerrainRead : u8
    {
        VerifySource,
        Preview,
    };

    // Whether the terrain can be read and is the one pinned at world start.
    [[nodiscard]] OloEngine::GameCommandVerdict CheckMountain(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, TerrainRead read);

    // Validates and reads the ground under a footprint: inside the parcel, finite
    // heights, buildable when asked, on the terrain pinned at world start.
    [[nodiscard]] OloEngine::GameCommandVerdict SampleFootprint(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                const FootprintQuery& query, GroundSample& result,
                                                                TerrainRead read = TerrainRead::VerifySource);

    // The present records (not `exclude`) whose covered cells read any of the
    // ascending `samples`, or whose own delta moves one, in Id order: one verified
    // read of the parcel for all.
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

    // The farthest from its level ground a pad may grade a bank, in metres: past it
    // the slope beside the pad is too steep to ever meet.
    inline constexpr f64 kMaxBankReach = 60.0;

    // The rules a level pad keeps (#2157), from the content's Pad definition and,
    // for a lift station, its LiftType.
    struct PadRules
    {
        f64 Margin = 0.0;  // metres of level ground around the footprint
        f64 MaxBank = 0.0; // rise over run of the banks around it
        f64 MaxCut = 0.0;  // metres, inside the footprint and its margin
        f64 MaxFill = 0.0;
    };

    struct PadSite
    {
        // A rectangle: a building's footprint or a lift station's, without margin.
        Footprint Area;
        // What stands on it, for the refusals: "building", "bottom station".
        std::string_view Name;
        // The steepest ground it takes, rise over run; 0 checks nothing here
        // (a building's slope is checked with its footprint).
        f64 MaxSlope = 0.0;
    };

    // Ground another record stands on that a new pad may not move.
    struct HeldGround
    {
        u64 Record = 0;
        Construction::Kind Kind = Construction::Kind::Building;
        Footprint Area;
    };

} // namespace Kestrel::Construction

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::PadSite>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Kestrel::Construction::PadSite::Area)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Construction::HeldGround>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Kestrel::Construction::HeldGround::Area)>;
    };
} // namespace OloEngine

namespace Kestrel::Construction
{
    struct PadQuery
    {
        std::span<const PadSite> Sites;
        PadRules Rules;
        // A surface lift's track between its stations: the riders are pulled up
        // the ground there, so near a station it is graded no steeper than this
        // instead of MaxBank. 0: no track.
        f64 TrackGradient = 0.0;
        // Every held area near the sites, in Id order.
        std::span<const HeldGround> Held;
        u64 Record = 0;
    };

    struct PadResult
    {
        OloEngine::TArray<TerrainDelta> Deltas; // one per site that moved ground
        OloEngine::TArray<GroundPad> Pads;      // one per site
        OloEngine::TArray<u32> Changed;         // ascending
        // The other records whose deltas reach a sample of the pads, ascending.
        OloEngine::TArray<u64> Sources;
    };

    // Levels the ground under every site: each cell the site and its margin touch
    // at the mean height of the ground there (as much cut as fill), or at the level
    // of the held ground it joins, with banks no steeper than the rules around it.
    // Refused when that needs too much cut or fill, or would move held ground.
    [[nodiscard]] OloEngine::GameCommandVerdict BuildPads(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                          const PadQuery& query, PadResult& result, TerrainRead read = TerrainRead::VerifySource);

    // The records (not `change.Record`) with a delta at a sample the area's cells
    // read, added to the ascending `sources`.
    [[nodiscard]] OloEngine::GameCommandVerdict AddGroundSources(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                 std::span<const Footprint> areas, u64 record, OloEngine::TArray<u64>& sources,
                                                                 TerrainRead read = TerrainRead::VerifySource);

    // The samples a record's deltas move, ascending.
    [[nodiscard]] OloEngine::GameCommandVerdict MovedSamples(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                             const OloEngine::TArray<TerrainDelta>& deltas, OloEngine::TArray<u32>& samples,
                                                             TerrainRead read = TerrainRead::VerifySource);

    // Gives the parcel's terrain entity the moved ground, so the renderer, its LODs,
    // physics and every engine height query stand on the ground the construction
    // reads. Derived: never saved or digested, and written again after a load.
    void ProjectGround(OloEngine::Scene& scene, KestrelConstructionComponent& site);

    // A clear-kind record's delta: every sample strictly inside the footprint.
    // `area` is the cleared area in square metres (one cell per sample).
    [[nodiscard]] OloEngine::GameCommandVerdict BuildClear(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                           const Footprint& footprint, ForestDelta& delta, f64& area,
                                                           TerrainRead read = TerrainRead::VerifySource);

    // The world height of the ground at a point, present grades applied; empty
    // outside the parcel or without readable terrain.
    [[nodiscard]] std::optional<f32> ReadGroundHeight(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point,
                                                      TerrainRead read = TerrainRead::Preview);

    // The same ground as the picture has it near the camera (#2241): the renderer draws a cell as two
    // flat triangles (DrawnTerrainCellHeight), where ReadGroundHeight bends through its four corners.
    // On the mountain the two are up to a metre apart in the middle of a cell. For whatever is only
    // placed to be seen; a rule, a price or anything saved or digested reads ReadGroundHeight.
    [[nodiscard]] std::optional<f32> ReadDrawnHeight(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point);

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
                                                                  const GroundVisitor& body, const GroundChange& change = {});

    // The same query over the authored heights alone: what the valley was before anybody
    // graded it, so an answer built from it holds for the whole game (Arrival, #2209).
    [[nodiscard]] OloEngine::GameCommandVerdict WithAuthoredHeights(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                    const std::function<void(const GroundHeightQuery&)>& body);

    // Many drawn heights (ReadDrawnHeight) under one read, by the same rules.
    using DrawnGroundVisitor = std::function<void(const GroundHeightQuery&)>;
    [[nodiscard]] OloEngine::GameCommandVerdict WithDrawnHeights(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                 const DrawnGroundVisitor& body);

    // Whether a named trail or a lift station's clearing covers the point or a
    // clearing covers its nearest sample.
    [[nodiscard]] bool ReadForestCleared(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 point);

    // A tree that stands: where its foot is (absolute), how tall it is and how far its crown reaches at the foot, metres.
    struct StandingTree
    {
        glm::vec3 Foot{ 0.0f };
        f32 Height = 0.0f;
        f32 Crown = 0.0f;
    };
    // The trees within `reach` metres, the very ones the forest draws, except that ground levelled since has none
    // that did not stand there before. None without a forest. False while the forest is still loading, as in the first
    // frame after a load: then nobody knows yet.
    bool ReadStandingTrees(const OloEngine::Scene& scene, const KestrelConstructionComponent& site, glm::vec2 centre, f32 reach,
                           OloEngine::TArray<StandingTree>& trees);

    // Measures the area (in square metres) of natural, not-yet-cleared forest inside
    // `areas` (ignoring `exclude`). Open snow, valley openings, above-treeline ground, and
    // ground cleared by another record that has been open count as 0.
    [[nodiscard]] OloEngine::GameCommandVerdict MeasureLiftClearing(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                                    u64 exclude, std::span<const Footprint> areas, f64& clearedArea,
                                                                    TerrainRead read = TerrainRead::VerifySource);

    // Give the terrain the ground that present named trails, clearings and lift
    // stations have cleared, so its trees and the distant forest leave it (#1855).
    // A clearing's trees follow its drawn footprint, not the samples it is priced by.
    void ProjectForest(OloEngine::Scene& scene, KestrelConstructionComponent& site);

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

    // The same of a part of the ground only: of what was moved there, where `reads(low, high)` says of a rectangle of world
    // XZ whether any of it belongs to that part. Hashes every such change again: ask when ReadHeightFingerprint is another.
    [[nodiscard]] u64 ReadHeightFingerprintWhere(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                                 const std::function<bool(glm::vec2, glm::vec2)>& reads);

    // The parcel ground's gradient in percent (100 x rise over run) for each cell of
    // its height field, present grades applied, row-major, row 0 along the terrain's local z = 0
    // edge. `cells` is the side of the square grid (the height field's resolution
    // minus one). False, with `reason`, when the parcel has no readable terrain.
    [[nodiscard]] bool ReadParcelGradients(const OloEngine::Scene& scene, const KestrelConstructionComponent& site,
                                           OloEngine::TArray<f32>& percent, u32& cells, std::string& reason);
} // namespace Kestrel::Construction
