#pragma once

// Fun runs in the world (issue #2185): the command that builds and changes one, how it
// lies in the snow today, the ways up it, how it wears and is repaired, and what it
// offers to people at home. The ride itself is KestrelFunRunShape.h; the people on it are
// ordinary guests (Guests::Outing).
//
// A fun run is a construction record (Kind::Run): it is paid, tested, opened, closed,
// undone, demolished and saved like every other. Its walls and waves are the snow that
// lies there in another shape: the snowpack keeps every gram of it (AUD-05), and little
// snow means low walls.
//
// The contract is in OloEditor/KestrelProject/docs/gameplay/fun-runs.md.

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/FunAreas/KestrelFunRunShape.h"
#include "Kestrel/FunAreas/KestrelFunRunState.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class FArchive;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct KestrelGuestsComponent;
}

namespace Kestrel::FunRuns
{
    using Point = PisteNetwork::Point;

    inline constexpr std::string_view kBuild = "Kestrel.BuildFunRun";
    // One row per built run. Columns: Id u64, RidersToday u32, RidesToday u32, AgainToday u32,
    // FallsToday u32, TopSpeed u32 (cm/s today), Fun u32 (0 to 100, today's rides or an ordinary one),
    // OnIt u32 (people there now), Wear u32 (thousandths, the most worn piece), WallCm u32 (the highest
    // wall today's snow allows), Snow u32 (1 when there is enough), Warning u32 (Warning),
    // WalkMinutes u32 (from the coach stop to its finish; 0: nobody walks there), Lift u32 (1 when an
    // operated lift takes sleds up it), HirePrice i64.
    inline constexpr std::string_view kView = "Kestrel.FunRuns";

    namespace Tuning
    {
        // A lift helps when its stations are no farther than this from the finish and the start.
        inline constexpr f64 kLiftReachMetres = 250.0;
        // On the flat with a sled in tow, thousandths of a second a metre.
        inline constexpr u32 kWalkMillisPerMetre = 900;
        // Between two sleds at the start.
        inline constexpr u32 kGapSeconds = 12;
        // What one sled takes off a wall or a wave, thousandths of its height, on packed snow
        // and on soft.
        inline constexpr u32 kWearHard = 1;
        inline constexpr u32 kWearSoft = 3;
        // Pieces a crew of four mends in an hour.
        inline constexpr u32 kPiecesPerHour = 4;
    } // namespace Tuning

    // A FunRun definition, prices in minor units.
    struct Kind
    {
        OloEngine::FString Id;
        OloEngine::FString Name;
        Ledger::Money BaseCost = 0;
        Ledger::Money CostPerMetre = 0;
        Ledger::Money CostPerWall = 0;
        Ledger::Money CostPerWaves = 0;
        Ledger::Money HirePrice = 0;
        i32 MaxWallCm = 0;
        i32 MaxWaveCm = 0;
        i32 MaxSlopePermille = 0;
        i64 DailyGuests = 0;
        OloEngine::TArray<OloEngine::FString> Lifts; // LiftType IDs
    };
    [[nodiscard]] std::optional<Kind> KindOf(const OloEngine::ContentDefinition& definition);
    [[nodiscard]] std::optional<Kind> KindOf(const OloEngine::Scene& scene, const Construction::Record& run);
    // The price of a run, or empty when it leaves the supported range.
    [[nodiscard]] std::optional<Ledger::Money> PriceOf(const Kind& kind, const Construction::RunDesign& design);

    // Builds a run (Edit 0) or changes a closed one. Whole centimetres in absolute world X/Z,
    // the start first. WallsCm is the wall on the outside of the curve at each point,
    // WavesCm the waves on the stretch after it. Unused entries are zero.
    struct BuildCommand
    {
        OloEngine::ContentRef Definition;
        u64 TerrainSource = 0;
        u64 ForestSource = 0;
        Ledger::Money QuotedCost = 0;
        u32 Count = 0;
        u32 Reserved = 0;
        std::array<Point, Construction::kMaxShapePoints> Points{};
        std::array<u32, Construction::kMaxShapePoints> WallsCm{};
        std::array<u32, Construction::kMaxShapePoints> WavesCm{};
        std::array<char, PisteNetwork::kPisteNameStorage> Name{};
        u64 Edit = 0;
    };
    static_assert(sizeof(BuildCommand) == 432);

    struct BuildQuote
    {
        OloEngine::GameCommandVerdict Verdict;
        Ledger::Money Cost = 0;
        // Of it, what a changed run already paid.
        Ledger::Money Credit = 0;
        i32 BadPoint = -1; // the player's point to look at, or -1
        i32 BadStep = -1;  // the place on Line, or -1
        Construction::SiteUse Required;
        // As laid, for the preview; empty when the points make no line.
        Construction::RunDesign Laid;
    };

    // ── A built run today ───────────────────────────────────────────────────

    // The present Kind::Run record `id`, or null.
    [[nodiscard]] const Construction::Record* Find(const OloEngine::Scene& scene, u64 id);
    [[nodiscard]] const RunState* StateOf(const KestrelGuestsComponent& guests, u64 id);
    // Creates it, and starts it afresh when the run was rebuilt.
    [[nodiscard]] RunState& Touch(KestrelGuestsComponent& guests, const Construction::Record& run);

    struct Snow
    {
        Surface Bed;
        i32 WaterMm = 0; // the least along the line
        bool Soft = false;
    };
    // Along the laid line. Without a snow field (flat fixtures): enough packed snow.
    [[nodiscard]] Snow SnowOn(const OloEngine::Scene& scene, std::span<const Step> line);
    // The run as it stands: each piece as high as it was built, as today's snow allows and
    // as the riders have left it.
    [[nodiscard]] Course CourseOf(const Construction::RunDesign& design, const Snow& snow, const RunState* state);
    // Open to guests, with enough snow.
    [[nodiscard]] bool IsRideable(const Construction::Record& run, const Snow& snow);

    [[nodiscard]] Point FootOf(const Construction::Record& run);
    [[nodiscard]] Point HeadOf(const Construction::Record& run);
    [[nodiscard]] u32 ClimbSecondsOf(const Construction::Record& run);
    // Where on the line somebody is who has done `permille` of it.
    [[nodiscard]] Point PlaceOn(const Construction::Record& run, u32 permille);

    // A lift that takes its guests up with their sleds, whether it runs now or not.
    struct LiftWay
    {
        u64 Lift = 0; // the network segment
        u64 Bottom = 0;
        u64 Top = 0;
        u32 ToSeconds = 0;   // on foot from the finish to its valley station
        u32 FromSeconds = 0; // and from its top to the start
    };
    void LiftWaysOf(const OloEngine::Scene& scene, const Construction::Record& run, OloEngine::TArray<LiftWay>& out);

    // Seconds on foot from the coach stop to the finish, or nothing when people do not walk
    // there. Outside the start valley: 0 near an access node.
    [[nodiscard]] std::optional<u32> WalkFromArrival(const OloEngine::Scene& scene, Point foot);

    // One sled has gone down.
    void Wear(RunState& state, const Construction::RunDesign& design, const Snow& snow);
    // The evening crew mends `pieces` at most, the most worn first.
    Repair Mend(RunState& state, const Construction::RunDesign& design, u32 pieces);
    // Pieces worn enough to be worth the way.
    [[nodiscard]] u32 PiecesToMend(const RunState& state, const Construction::RunDesign& design);

    // ── What it offers (the economy's side) ─────────────────────────────────

    // The best run somebody at home could come for: `seconds` is the longest way in.
    struct Offer
    {
        u64 Run = 0;
        i32 Fun = 0;
        i64 DailyGuests = 0;
        u64 LatestArrival = 0; // who decides later finds it closing
    };
    [[nodiscard]] OloEngine::TArray<Offer> OffersOf(const OloEngine::Scene& scene, u64 at, u64 close);

    // The state's part of the guests' save block. False: malformed.
    [[nodiscard]] bool Serialize(OloEngine::FArchive& archive, OloEngine::TArray<RunState>& states);
    void Digest(const OloEngine::TArray<RunState>& states, OloEngine::CanonicalHasher& hasher);

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::FunRuns

namespace Kestrel::Construction
{
    // Like GetTrailPreview: the command's own validation with a preview read of the ground.
    [[nodiscard]] FunRuns::BuildQuote GetRunPreview(const OloEngine::Scene& scene, const FunRuns::BuildCommand& command);
} // namespace Kestrel::Construction
