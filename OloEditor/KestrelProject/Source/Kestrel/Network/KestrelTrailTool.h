#pragma once

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Construction/KestrelTrailLine.h"
#include "Kestrel/Network/KestrelPisteGrade.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Lifts/KestrelLiftLine.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::PisteNetwork
{
    inline constexpr std::string_view kBuildTrail = "Kestrel.BuildTrail";

    // Set in TrailCommand::From / To when that end lies between two points of a built piste. The
    // other bits then name that piste by its first segment; the build splits it at the end's place.
    inline constexpr Id kCorridorSnapFlag = 1ull << 63;

    // TrailCommand::Flags.
    enum TrailFlag : u32
    {
        // The sections follow one curve through the points (KestrelTrailLine.h) instead of running
        // straight from point to point.
        kSmoothTrail = 1u << 0,
        // FitTrail only, never in a command: advertise the grade the line is assessed at. Advertised
        // names any rating of the convention to choose from.
        kChooseRating = 1u << 1,
    };

    struct TrailCommand
    {
        OloEngine::ContentRef Work;
        OloEngine::ContentRef Advertised;
        u64 From = 0;
        u64 To = 0;
        u64 TerrainSource = 0;
        u64 ForestSource = 0;
        Ledger::Money QuotedCost = 0;
        u32 Count = 0;
        std::array<Point, Construction::kMaxShapePoints> Points{};
        std::array<u32, Construction::kMaxShapePoints> WidthsCm{};
        std::array<char, kPisteNameStorage> Name{};
        u32 Flags = 0;
        u64 Edit = 0; // closed construction to replace atomically, zero for a new piste
    };
    static_assert(sizeof(TrailCommand) == 392);

    // Why a drawn piste cannot be built, and where. Text is one or two short sentences for the player:
    // what is wrong here, and what to do about it.
    struct TrailProblem
    {
        enum class Kind : u8
        {
            None,
            Lift,     // a lift's station, tower, track or rope is in the way
            Steep,    // steeper than every grade allows
            Rating,   // steeper than the advertised grade allows
            Itself,   // two of its own stretches overlap
            Piste,    // it overlaps another piste
            Building, // a building stands on it
            Other,
        };
        Kind What = Kind::None;
        // The section counted from 1, or 0 when it is not one place's fault.
        i32 Section = 0;
        std::optional<glm::dvec2> At;
        // Lift: its construction record. Building: the same. Piste: the other piste's segment.
        u64 Object = 0;
        LiftLine::TrailConflict Conflict;
        std::string Text;

        [[nodiscard]] bool Found() const
        {
            return What != Kind::None;
        }
    };

    struct TrailQuote
    {
        OloEngine::GameCommandVerdict Verdict;
        Ledger::Money Cost = 0;
        Ledger::Money Credit = 0;
        i32 BadPoint = -1; // Zero-based sketch index, or no point to highlight.
        Construction::SiteUse Required;
        TrailProblem Problem;
        // The assessed grade: its name, its content ID and its place in the convention.
        std::string Assessed;
        std::string AssessedId;
        i64 AssessedRank = 0;
        // The line's samples, and how steep it is for the grade it was measured as (KestrelPisteGrade.h): the
        // percent, the section (from 1) and the place.
        std::vector<GradePoint> Run;
        f64 Gradient = 0.0;
        i32 SteepestSection = 0;
        glm::dvec2 SteepestAt{ 0.0 };
        // Metres along the line on the map, and from its start down to its end.
        f64 Length = 0.0;
        f64 Drop = 0.0;
    };

    // What stands on the site and matters to a trail, read once for any number of tries.
    struct TrailSurroundings
    {
        struct Lift
        {
            const Construction::Record* Row = nullptr;
            LiftLine::Layout Line;
            LiftLine::Geometry Type;
        };
        std::vector<Lift> Lifts;
        std::vector<const Construction::Record*> Buildings;
        OloEngine::Ref<OloEngine::ContentDatabase> Content;
        // Why a trail cannot be checked at all, or empty.
        std::string Refusal;

        // `exclude` is the record a trail replaces.
        [[nodiscard]] static TrailSurroundings Read(const OloEngine::Scene& scene, u64 exclude = 0);
    };

    // One read of the ground (Construction::WithGroundHeights).
    struct TrailGround
    {
        const Construction::GroundHeightQuery& Height;
        const Construction::GroundCellCrossings& Cells;
        const LiftLine::BandCeiling& Ceiling;
    };

    // An end of a present piste that stood on a record on its way out, as it stands without it.
    struct FreedJoin
    {
        u64 Trail = 0;
        bool Start = false;
        Id Join = 0; // zero: the end is the piste's own
    };

    // The construction transaction drops this copy on any failure, including
    // a ledger refusal after all nodes, segments and the piste were validated.
    struct TrailDraft
    {
        enum class Mode
        {
            Preview,
            Build,
            Redo
        };
        Network State;
        [[nodiscard]] OloEngine::GameCommandVerdict Add(const OloEngine::Scene& scene, Construction::Record& record,
                                                        TrailQuote& quote, Mode mode);
        [[nodiscard]] OloEngine::GameCommandVerdict Remove(const OloEngine::Scene& scene, const Construction::Record& record,
                                                           bool checkJunctions = true);
        // Takes a lift or a piste out of the network and leaves everything that joins it where it is: an end
        // that stood on it stands on its own from now on. False while skiers are still on the piste: State then
        // shows what taking it out will change, and must not be committed.
        [[nodiscard]] bool TakeOut(const OloEngine::Scene& scene, const Construction::Record& record, OloEngine::TArray<FreedJoin>& freed);
        // Lays the record's line on State and checks all of it: the first problem, or none. What it added
        // stays on State until TakeBack.
        [[nodiscard]] TrailProblem Lay(const OloEngine::Scene& scene, Construction::Record& record, const TrailSurroundings& around,
                                       const TrailGround& ground, TrailQuote& quote, bool redo);
        void TakeBack(const OloEngine::Scene& scene, const Construction::Record& record);
        // Lays a present piste in the place of its old line, with the points and widths of `moved`, its ends and its
        // segments as they were (YieldTo). False, with State half changed, when a check fails.
        [[nodiscard]] bool LayYield(const OloEngine::Scene& scene, const Construction::Record& trail, const Construction::Record& moved,
                                    const TrailSurroundings& around, const LiftLine::CrossingLine& lift, const Construction::Record& placed,
                                    const TrailGround& ground);

      private:
        [[nodiscard]] TrailProblem LayOut(const OloEngine::Scene& scene, Construction::Record& record, const Construction::TrailLine& line,
                                          TrailQuote& quote, bool redo, const Construction::GroundHeightQuery& height, PisteEdit& piste);
        [[nodiscard]] TrailProblem SplitCorridor(const OloEngine::Scene& scene, Id encodedJoin, Id junctionKey, Point at, u64 newOwner,
                                                 Id nextSegmentFloor, Id& targetOwner, bool redo);
        [[nodiscard]] std::string HealSplit(const OloEngine::Scene& scene, Id junctionKey, u64 recordId, bool strict);
    };

    // Whether a present piste starts or ends on a place of this lift or piste.
    [[nodiscard]] bool JoinedByAPiste(const OloEngine::Scene& scene, u64 record);

    // The first conflict between a trail and one lift. With the network and the lift's record,
    // the first and last section may touch the station they join.
    [[nodiscard]] TrailProblem CheckTrailCrossing(const Construction::Record& trail, const LiftLine::CrossingLine& lift,
                                                  const LiftLine::Breaks& cells, const LiftLine::BandCeiling& ceiling,
                                                  const Network* network = nullptr,
                                                  const Construction::Record* builtLift = nullptr);

    // The same conflict for the player who is placing the lift over the piste `name`.
    [[nodiscard]] std::string DescribeUnderLift(const LiftLine::TrailConflict& conflict, const LiftLine::Geometry& type, std::string_view name);

    // Measures a present named trail on the ground a visitor reads (#2157): refused
    // when it is now steeper than its advertised rating or no longer clears a lift.
    // `without` is a lift on its way out, which it need not clear.
    [[nodiscard]] OloEngine::GameCommandVerdict FitPiste(const OloEngine::Scene& scene, const Construction::Record& trail, u64 without,
                                                         const Construction::GroundHeightQuery& height, const LiftLine::Breaks& cells,
                                                         const LiftLine::BandCeiling& ceiling, PisteFit& fit);

    // A present piste that makes room for a lift somebody builds beside the lift it starts or ends at: the
    // same piste, with the same ends and segments, led round the new station.
    struct PisteYield
    {
        u64 Record = 0;
        Construction::Footprint Shape;
        OloEngine::TArray<u32> WidthsCm;
    };
    // Empty when it is not such a place, or no way round it passes the checks of a drawn piste. Otherwise
    // `state` has the piste on its new line. It never becomes harder than it was. `lift` is the line being
    // placed, with `placed` for its record.
    [[nodiscard]] std::optional<PisteYield> YieldTo(const OloEngine::Scene& scene, const Construction::Record& trail, const LiftLine::CrossingLine& lift,
                                                    const Construction::Record& placed, const TrailGround& ground, Network& state);

    // An edited piste can join only unowned nodes and older constructions. A lift station is caught
    // from farther away than a point of a piste.
    [[nodiscard]] Id SnapTrailPoint(const OloEngine::Scene& scene, glm::vec3& hit, u64 edit = 0);

    // Where "finish at the valley station" leads from a sketch that starts at node `from` and ends at
    // `last`: the bottom of the lift it started from, else the nearest bottom station below. 0 when there is none.
    [[nodiscard]] Id FindTrailFinish(const OloEngine::Scene& scene, Id from, const glm::vec3& last);

    void RegisterTrailBindings(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::PisteNetwork

namespace Kestrel::Construction
{
    // The command's own checks and price. A tool sends what FitTrail returns.
    [[nodiscard]] PisteNetwork::TrailQuote GetTrailPreview(const OloEngine::Scene& scene, const PisteNetwork::TrailCommand& command);
} // namespace Kestrel::Construction
