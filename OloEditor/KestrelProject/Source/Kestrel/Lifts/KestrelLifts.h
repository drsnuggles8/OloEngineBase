#pragma once

// KESTREL's operated lifts (issue #1743): 1950s rope tows, T-bars and chairs as
// machines with a queue at the bottom station, a rated and an actual hourly
// throughput, a ride time and a running cost.
//
// The machine, per simulated tick (60 s), in integers only:
//
//   carriers that pass the loading point = (phase + 60 000 ms) / interval, where
//     interval = CarrierSpacing / RopeSpeed (the LiftType definition, rounded to
//     whole milliseconds once);
//   each carrier offers CarrierCapacity seats to the front of the queue;
//   a rider takes a seat when its skill's loading share has accumulated a whole
//     seat (G-07, deterministic: a 60 % beginner fills three seats in five);
//   a boarded rider is clear of the top station RideSeconds = ceil(Length /
//     RopeSpeed) + UnloadSeconds after its carrier passed;
//   running cost accrues per second of operation and posts to the ledger every
//     tick as Energy and Maintenance expense.
//
// Inside a tick the lifts and the guests go by the seconds (#2191): a carrier takes
// whoever joined before it passes, also in the same tick. The lifts' listener opens
// the tick; the guests' listener runs them on to each second a guest acts in (RunTo)
// and ends the tick (FinishTick). Second s of the guests comes after every carrier
// that passes up to s, so a guest who joins at s has the first carrier after s.
//
// A lift runs only when every gate is open, and the view names the first one
// that is shut: its network segment exists, its construction object exists and
// is green with no temporary closure (yellow: a test run with no public riders,
// #1850), an operator covers it (except in explicit test fixtures), the ski season and the operating day. After the operating
// day the queue closes to newcomers and the lift serves the riders already in
// it, then stops. Too much wind across the line (KestrelLiftWind.h, #1864) turns
// the queue away and lets the riders on the line reach the top; the lift starts
// again by itself. A lift stopped by any other gate turns its queue away and
// unloads its line at once.
//
// Riders join through JoinAt (the seam guests, #1745, use; Join is the same at
// the clock's Now), or through the test rider source (Kestrel.Test.SetLiftDemand)
// in tests and fixtures. Guest riders are handed back through GuestHandoffs.
//
// The contract (commands, views, refusals, save and digest) is written up in
// OloEditor/KestrelProject/docs/gameplay/lifts.md.

#include "Kestrel/Lifts/KestrelLiftsComponent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Lifts
{
    // Commands.
    inline constexpr std::string_view kRegisterCommand = "Kestrel.RegisterLift";
    inline constexpr std::string_view kRemoveCommand = "Kestrel.RemoveLift";
    inline constexpr std::string_view kSetLoadingDisruptionCommand = "Kestrel.SetLiftLoadingDisruption";
    inline constexpr std::string_view kSetOperatorLimitCommand = "Kestrel.SetOperatorLimit";

    struct SetOperatorLimitCommand
    {
        u32 Limit = kMaxLifts;
    };
    static_assert(sizeof(SetOperatorLimitCommand) == 4);

    // Test-only: the staffing fixture policy and the test rider source.
    inline constexpr std::string_view kSatisfyStaffingCommand = "Kestrel.Test.SatisfyLiftStaffing";
    inline constexpr std::string_view kSetDemandCommand = "Kestrel.Test.SetLiftDemand";

    // The longest lift.
    inline constexpr u32 kMaxLengthMetres = 20'000;

    // The longest queue a lift keeps: a rider who would join a full queue is
    // turned away (and counted), so no world can grow a save its loader refuses.
    inline constexpr u32 kMaxQueue = 1u << 20;

    // Scheduler names.
    inline constexpr std::string_view kStateChannel = "Kestrel.LiftsState";
    inline constexpr std::string_view kPublishSystem = "Kestrel.LiftsPublish";

    // One row per lift, by Id ascending. Columns:
    //   LiftId u64, TypeKey u64 (the LiftType's ContentRef), ConstructionObject u64,
    //   Built u32 (1 when the construction object exists), BuiltAt u64 (its build second),
    //   Kind u32 (0 surface, 1 aerial), State u32 (LiftState), Cause u32 (StopCause),
    //   RatedPerHour u32, ActualPerHour u32 (boarded in the whole-minute buckets of the
    //   last 60 minutes; exact on a 60 s grid, the oldest bucket whole at a sub-minute instant),
    //   QueueLength u32, QueueBeginners u32, QueueIntermediates u32 (the rest are experts), WaitSeconds u32 (0 unless the lift
    //   serves its queue; then an estimate for a rider joining behind it, or while closing for the
    //   last rider in it: the next carrier, then the seats the queue ahead needs; the joining
    //   rider's own missed seats and the loading credit are not counted), OnLine u32, LengthMetres u32, RiseMetres u32, RideSeconds u32,
    //   BoardedToday u64, TurnedAwayToday u64, SeatsOfferedToday u64, SeatsMissedToday u64,
    //   AverageWaitSecondsToday u32, CostToday i64, CostPerHour i64 (minor units),
    //   PowerWatts u32 (the drive's electrical power), Staff u32 (0 or 1),
    //   GuestsADay u32 (about how many guests it keeps moving in a day without a long queue, #2293),
    //   WindKmh u32 (the last hour's strongest gust across its line while that slows or stops it, else 0).
    inline constexpr std::string_view kView = "Kestrel.Lifts";
    // One row: Staffing u32 (StaffingPolicy), LoadingDisruption u32 (1 or 0),
    // OperatorLimit, Hired and OnDuty u32, HourlyWage and UnpostedWages i64,
    // UnpostedCost i64 (minor units the ledger refused, retried every tick).
    inline constexpr std::string_view kPolicyView = "Kestrel.LiftPolicy";

    // Mirrored by LiftOperation in Assets/Scripts/Source/UI/ResortStateView.cs.
    enum class LiftState : u32
    {
        Running, // carrying public riders
        Closing, // the operating day is over; serving the queue that is left
        TestRun, // yellow: running empty for its test (#1850)
        Stopped, // a gate is shut; Cause says which
    };

    // Whether riders in the queue are being boarded: the lift runs, or it is closing and
    // carries the ones already waiting.
    [[nodiscard]] constexpr bool ServesQueue(LiftState state)
    {
        return state == LiftState::Running || state == LiftState::Closing;
    }

    // The first shut gate, in the order they are checked. Mirrored by LiftCause
    // in Assets/Scripts/Source/UI/ResortStateView.cs.
    enum class StopCause : u32
    {
        None,              // running
        NotInNetwork,      // its segment is not in the piste network
        NotBuilt,          // its construction object does not exist
        UnderConstruction, // red
        TestRun,           // yellow: no public riders
        TemporaryClosure,  // green with a daily, weather or safety closure
        NoOperators,       // staffing required and not available (#1750)
        OutOfSeason,       // outside the ski season
        AfterHours,        // outside the operating day
        UnknownType,       // its LiftType is not in this world's content
        LineRebound,       // its line names another construction object since registration
        Wind,              // too much wind across its line (#1864)
        Count,
    };

    // Why, one short sentence for the player and the log. What helps is Problems::OfLift's.
    [[nodiscard]] std::string_view Describe(StopCause cause);

    // ── Commands ────────────────────────────────────────────────────────────

    // Registers a lift for operation. Segment is the lift's directed segment in
    // the piste network, Construction the object whose lifecycle it follows.
    // The lift tool (#1741) issues it once it builds both.
    struct RegisterLiftCommand
    {
        u64 Segment = 0;
        OloEngine::ContentRef Type;
        u64 Construction = 0;
        u32 LengthMetres = 0;
        u32 RiseMetres = 0;
    };
    static_assert(sizeof(RegisterLiftCommand) == 32);

    struct RemoveLiftCommand
    {
        u64 Lift = 0;
    };
    static_assert(sizeof(RemoveLiftCommand) == 8);

    // Enabled 1 switches G-07's skill disruption on, 0 off.
    struct LoadingDisruptionCommand
    {
        u32 Enabled = 1;
        u32 Reserved = 0;
    };
    static_assert(sizeof(LoadingDisruptionCommand) == 8);

    // Test-only. Enabled 1 sets StaffingPolicy::FixtureSatisfied, 0 Required.
    struct SatisfyStaffingCommand
    {
        u32 Enabled = 1;
        u32 Reserved = 0;
    };
    static_assert(sizeof(SatisfyStaffingCommand) == 8);

    // Test-only. RidersPerHour join the lift's queue while it is running, the
    // given shares as beginners and intermediates and the rest as experts.
    struct SetDemandCommand
    {
        u64 Lift = 0;
        u32 RidersPerHour = 0;
        u16 BeginnerPercent = 0;
        u16 IntermediatePercent = 0;
    };
    static_assert(sizeof(SetDemandCommand) == 16);

    // ── Queries ─────────────────────────────────────────────────────────────

    // A LiftType's machine (Machine, KestrelLiftsComponent.h), from its definition.
    [[nodiscard]] std::optional<Machine> MachineOf(const OloEngine::ContentDefinition& type);

    // The machine at `percent` of its speed: the carriers come and the ride goes as much slower.
    [[nodiscard]] Machine AtSpeed(Machine machine, u32 percent);

    // The machine's hourly capacity as its carriers deliver it: CarrierCapacity
    // seats per IntervalMs.
    [[nodiscard]] u32 MachineCapacityPerHour(const Machine& machine);

    // Seconds from the loading point until the rider is clear of the top station.
    [[nodiscard]] u32 RideSeconds(const Machine& machine, u32 lengthMetres);

    struct Status
    {
        LiftState State = LiftState::Stopped;
        StopCause Cause = StopCause::NotBuilt;
        u32 WindKmh = 0; // the last hour's strongest gust across its line, while that slows or stops it
    };
    // The cause as above for a lift in `status`: a closing one says so, wind says how strong it is, and one closed for now says
    // for what (`closures` are its construction record's).
    [[nodiscard]] std::string Describe(const Status& status, u32 closures);

    [[nodiscard]] const KestrelLiftsComponent* Find(const OloEngine::Scene& scene);
    KestrelLiftsComponent& Ensure(OloEngine::Scene& scene);

    // The outgoing month cannot close with lift expenses still due.
    [[nodiscard]] bool SettleExpenses(OloEngine::Scene& scene, i32 year, u32 month);
    [[nodiscard]] const Lift* FindLift(const KestrelLiftsComponent& lifts, u64 id);
    // The lifts that stand. A demolished one stays registered: its figures and its ID are history.
    [[nodiscard]] u32 StandingCount(const OloEngine::Scene& scene);
    // Whether a registered lift follows this construction record (#1990): such
    // a record is not replaced under it, and no second lift registers on it.
    [[nodiscard]] bool RunsOn(const OloEngine::Scene& scene, u64 constructionObject);

    // The lift's state at the scene's current instant.
    [[nodiscard]] Status StatusOf(const OloEngine::Scene& scene, const Lift& lift);
    // The lift's state at simulated second `at` (a decision instant within the
    // tick being simulated): the gates are read at `at`.
    [[nodiscard]] Status StatusAt(const OloEngine::Scene& scene, const Lift& lift, u64 at);

    // The lift as the tick that begins at `at` will find it, `status` being its StatusOf there, when the wind
    // changes its speed or stops it in that tick; else empty. What is drawn between two ticks goes by it: at the
    // old speed its riders would jump back when the tick comes (#1864).
    [[nodiscard]] std::optional<Lift> InWindFrom(const OloEngine::Scene& scene, const Lift& lift, const Status& status, u64 at);

    // Takes a guest rider out of the lift's queue or off its line without a
    // hand-off (the guests recover a day visitor still with a lift at midnight).
    // Returns whether the rider was there.
    bool Release(OloEngine::Scene& scene, u64 lift, u64 rider);

    // The rider queues at the lift's bottom station now. Refused (with the reason
    // in outReason) unless the lift is Running.
    [[nodiscard]] bool Join(OloEngine::Scene& scene, u64 lift, u64 rider, Skill skill, std::string* outReason = nullptr);

    // The seam guests (#1745) join through: as Join, at simulated second `at` of
    // the tick being simulated, the one the lifts have run to (RunTo): the gates are
    // read at `at`, and the rider's wait starts there.
    // A rider whose ID carries kGuestRiderBit is handed back (GuestHandoffs).
    [[nodiscard]] bool JoinAt(OloEngine::Scene& scene, u64 lift, u64 rider, Skill skill, u64 at, std::string* outReason = nullptr);

    // ── Inside a tick (#2191) ───────────────────────────────────────────────

    // Whether the lifts are in the middle of a tick that FinishTick has to end.
    [[nodiscard]] inline bool InTick(const KestrelLiftsComponent& lifts)
    {
        return lifts.Tick.Open;
    }
    // Whether any lift takes its queue up at the second the lifts have run to.
    [[nodiscard]] inline bool ServesNow(const KestrelLiftsComponent& lifts)
    {
        return lifts.Tick.Open && lifts.Tick.Serving > 0;
    }
    // Runs every lift on to simulated second `at` of the open tick: the carriers that
    // pass up to it load, and the riders who arrive by it are handed back. Nothing
    // happens outside a tick, or at a second already reached.
    void RunTo(OloEngine::Scene& scene, KestrelLiftsComponent& lifts, const CalendarConfig& config, u64 at);
    // Runs the lifts to the end of the open tick and posts what it cost. Does nothing
    // outside a tick.
    void FinishTick(OloEngine::Scene& scene, const CalendarConfig& config);

    // The wait a rider joining a running lift now would have, estimated (KestrelLifts.cpp,
    // ExpectedWaitSeconds). 0 for a lift whose type is not in the content.
    [[nodiscard]] u32 WaitEstimateSeconds(const OloEngine::Scene& scene, const Lift& lift);
    // The view's WaitSeconds for a lift in `status` (its StatusOf): that estimate while it runs,
    // the last waiting rider's while it closes, and 0 otherwise.
    [[nodiscard]] u32 QueueWaitSeconds(const OloEngine::Scene& scene, const Lift& lift, const Status& status);

    // The percent, to the nearest, of the seats they are offered that the riders waiting now
    // will miss at the machine's loading shares (G-07): 0 with the disruption off, and without a queue.
    [[nodiscard]] u32 QueueMissedPercent(const OloEngine::Scene& scene, const Lift& lift);

    // The view's RatedPerHour and ActualPerHour: the machine's catalogue figure (0 for a
    // lift whose type is not in the content), and the riders boarded in the last hour.
    [[nodiscard]] u32 RatedPerHour(const OloEngine::Scene& scene, const Lift& lift);
    [[nodiscard]] u32 ActualPerHour(const Lift& lift, u64 now);

    // Today's average wait of the riders boarded so far (the view's
    // AverageWaitSecondsToday): what the resort posts at its lifts.
    [[nodiscard]] u32 AverageWaitSecondsToday(const Lift& lift);

    // The lift's ride, loading point to clear of the top station, from the
    // world's content; empty for a lift whose type is not in it.
    [[nodiscard]] std::optional<u32> RideSecondsOf(const OloEngine::Scene& scene, const Lift& lift);

    // The commands' own paths, exposed for tests; gameplay submits the commands.
    [[nodiscard]] OloEngine::GameCommandVerdict Validate(const OloEngine::Scene& scene, const RegisterLiftCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict Apply(OloEngine::Scene& scene, const RegisterLiftCommand& command);

    // The Kestrel.Lifts digest section (deterministic-core.md).
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);

    // The clock listener that opens the lifts' tick. The guests' listener, which
    // comes after it, runs it through and ends it, guests or none.
    [[nodiscard]] Clock::SceneListener ClockListener();

    // The save-game serializer, the commands, the publisher and the views.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Lifts
