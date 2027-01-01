#pragma once

// KESTREL's ski patrol (issue #1857): a crew that sweeps the runs before they
// open, stands by at the lift tops, reaches injured guests and works for the
// avalanche rules (#1739). Event-driven and integer-only, no random draws.
//
//   crew: as many as the open runs need, or the number the player sets; paid by
//     the hour from the shift's start to its end (AUD-15);
//   posts: the lift tops that together bring help to every open run soonest;
//   a call: the free patroller who is there first takes it, over the runs and
//     the lifts or straight across on foot, so help comes sooner with more
//     patrollers and shorter ways (G-09);
//   nobody waits without end: a guest the crew has not reached after
//     kOutsideHelpSeconds is reached by the mountain rescue from the valley,
//     crew or not, and nobody is ever billed (G-14);
//   sweeps: a run the lifts serve today opens once a patroller has skied it,
//     slower in new snow, unless the player waives it.
//
// The patrol works only in a world that has a KestrelPatrolComponent. The
// contract (commands, views, save and digest, and what #1739 and #1860 read) is
// OloEditor/KestrelProject/docs/gameplay/patrol.md.

#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrolComponent.h"

#include "OloEngine/Project/GameModule/GameCommands.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Patrol
{
    // Commands.
    inline constexpr std::string_view kSetPatrolCommand = "Kestrel.SetPatrol";
    inline constexpr std::string_view kSetRunSweepCommand = "Kestrel.SetRunSweep";

    // Scheduler names.
    inline constexpr std::string_view kStateChannel = "Kestrel.PatrolState";
    inline constexpr std::string_view kPublishSystem = "Kestrel.PatrolPublish";
    inline constexpr std::string_view kDigestSection = "Kestrel.Patrol";

    // Published only in a world with a patrol. One row:
    //   AutomaticCrew u32 (1 or 0), Patrollers u32 (the player's number), Hired u32 (the crew this
    //   shift needs or was given), OnDuty u32, Busy u32 (sweeping, on a call or at control work),
    //   Sweeps u32 (SweepPolicy), RunsHeld u32 (open runs waiting for their sweep),
    //   HourlyWage, WagesToday, UnpostedWages i64 (minor units),
    //   Casualties u32 (injured guests nobody is with yet), NextHelpAt u64 (the earliest second one of
    //   them is reached: by the patroller on the way, else by outside help, midnight at the latest;
    //   0 without one), NextHelpFromOutside u32 (1: that help is not the resort's own patrol),
    //   ReachedToday, OutsideHelpToday u64, AverageResponseToday, WorstResponseToday u32 (seconds),
    //   and the same four for Yesterday.
    inline constexpr std::string_view kView = "Kestrel.Patrol";
    // One row per open call, by TaskId: TaskId u64, Kind u32 (TaskKind), State u32 (TaskState),
    // Segment u64, Object u64 (the run's construction record, 0 without one), ReportedAt,
    // ReachedAt, DoneAt u64 (0 until known), HelpAt u64 (when a casualty nobody is with yet is
    // reached at the latest, as NextHelpAt; else 0), Patroller u32.
    inline constexpr std::string_view kTasksView = "Kestrel.PatrolTasks";
    // One row per ski run, by Segment: Segment u64, Object u64, Order u32 (SweepOrder),
    // State u32 (SweepState), At u64 (Sweeping: when it is done; Swept: when it was),
    // Held u32 (1 while guests cannot take it for want of a sweep),
    // CoverSeconds u32 (from the nearest post to its middle; 4294967295 without a crew on duty).
    inline constexpr std::string_view kRunsView = "Kestrel.PatrolRuns";

    inline constexpr u32 kMaxPatrollers = 256;
    inline constexpr u32 kMaxTasks = 1u << 16;

    // EXP-05 and EXP-14 proposals, none of them a decision.
    namespace Tuning
    {
        // The automatic crew: one patroller for each started 3.6 km of open run,
        // as the seconds a typical guest takes to ski it.
        inline constexpr u32 kRunSecondsPerPatroller = 600;
        // The shift: this long before the lifts open until this long after they close.
        inline constexpr u32 kSweepLeadSeconds = 90 * 60;
        inline constexpr u32 kAfterCloseSeconds = 90 * 60;
        // A patroller skis a run in this share of a typical guest's time, checks it
        // in this one, and brings a sled down in this one, percent.
        inline constexpr u32 kSkiPercent = 70;
        inline constexpr u32 kSweepPercent = 300;
        inline constexpr u32 kSledPercent = 200;
        // Straight across the snow on foot.
        inline constexpr u32 kFootSecondsPerMetre = 2;
        inline constexpr u32 kTreatSeconds = 10 * 60;
        // The mountain rescue from the valley.
        inline constexpr u32 kOutsideHelpSeconds = 40 * 60;
        // A patroller earns this share of a lift operator's hour, percent.
        inline constexpr u32 kWagePercent = 120;
    } // namespace Tuning

    // ── Commands ────────────────────────────────────────────────────────────

    // Switches the patrol on, if the world has none, and sets its two policies.
    struct SetPatrolCommand
    {
        u32 AutomaticCrew = 1; // 1: hire what the open runs need; Patrollers is then 0
        u32 Patrollers = 0;    // otherwise exactly this many, 0 to kMaxPatrollers
        u32 Sweeps = 0;        // SweepPolicy
        u32 Reserved = 0;
    };
    static_assert(sizeof(SetPatrolCommand) == 16);

    struct SetRunSweepCommand
    {
        u64 Segment = 0;
        u32 Order = 0; // SweepOrder
        u32 Reserved = 0;
    };
    static_assert(sizeof(SetRunSweepCommand) == 16);

    // ── Queries ─────────────────────────────────────────────────────────────

    [[nodiscard]] const KestrelPatrolComponent* Find(const OloEngine::Scene& scene);
    [[nodiscard]] KestrelPatrolComponent* Find(OloEngine::Scene& scene);
    KestrelPatrolComponent& Ensure(OloEngine::Scene& scene);
    [[nodiscard]] const Task* FindTask(const KestrelPatrolComponent& patrol, u64 id);
    [[nodiscard]] const RunSweep* FindRun(const KestrelPatrolComponent& patrol, u64 segment);

    // Whether an open run keeps guests off until it has been swept. Never without
    // anybody to sweep it: a resort that hires no patrol opens its runs unswept.
    [[nodiscard]] bool HoldsRun(const KestrelPatrolComponent& patrol, u64 segment);
    // Whether nobody has checked the run today. Its hidden rocks and ice hurt more guests.
    [[nodiscard]] bool IsUnswept(const KestrelPatrolComponent& patrol, u64 segment);
    // Why a run waits, or what an unswept one costs, one short sentence; empty for a run
    // that is closed or swept. `held` is HoldsRun's answer.
    [[nodiscard]] std::string_view Describe(SweepState state, bool held);
    // When somebody is with the guest of a rescue: the patroller on the way, else the
    // mountain rescue, and at midnight at the latest, which takes everybody home.
    struct Help
    {
        u64 At = 0;
        bool Outside = false; // not the resort's own patrol
    };
    [[nodiscard]] Help HelpOf(const Task& task);
    // Whether an injured guest lies on the run at `at` with nobody there yet. The guests
    // act before the patrol in a tick, so this goes by when help arrives, not by whether the
    // patrol has noted it. A call the patrol answers in this same tick has nobody coming yet.
    [[nodiscard]] bool IsUnattended(const Task& task, u64 at);
    [[nodiscard]] bool HasUnattendedCasualty(const KestrelPatrolComponent& patrol, u64 segment, u64 at);

    // What the safety reputation reads (#1860): the day so far and the day before,
    // empty in a world without a patrol. A guest still waiting is not in it yet.
    struct Response
    {
        ResponseDay Today;
        ResponseDay Yesterday;
    };
    [[nodiscard]] std::optional<Response> ResponseOf(const OloEngine::Scene& scene);
    // The day so far had it ended at `at`: whoever still waits then has waited until
    // `at` and was reached by nobody the resort sent. Midnight closes the day with it.
    [[nodiscard]] ResponseDay DayEndingAt(const KestrelPatrolComponent& patrol, u64 at);

    // ── Calls, from native simulation at a second of the tick being simulated ─

    // An injured guest (Guests::kDown) on a run, `Permille` of the way down it. The
    // guest is handed back through Guests::EvacuateInjured. False without a patrol.
    struct Casualty
    {
        u64 Guest = 0;
        u64 Segment = 0;
        u32 Permille = 0;
        u64 End = 0; // the node the run ends at
        u64 At = 0;
    };
    bool ReportCrash(OloEngine::Scene& scene, const Casualty& casualty);

    // A junction split a piste into other segments, or it is whole again: a part of a checked run is
    // checked, and the whole is only when all of its parts are.
    void FollowPiste(OloEngine::Scene& scene, const OloEngine::TArray<PisteNetwork::Stretch>& before, const OloEngine::TArray<PisteNetwork::Stretch>& after);

    // The avalanche rules' two duties (#1739). Both return the task's ID, or 0
    // without a patrol. Node is the network node nearest the place; help goes
    // there over the network and straight across from it, or all the way on foot.
    //
    // A rescue comes before every crash. Guest may be 0 for a search with no guest
    // record; otherwise it must be lying down (Guests::kDown) and is handed back
    // like a crash. Its wait counts in the response time.
    struct AvalancheCall
    {
        u64 Subject = 0; // rescue: the guest; control: the caller's sector, not 0
        u64 Node = 0;
        PisteNetwork::Point Place;
        u32 WorkSeconds = 0;
        u64 At = 0;
    };
    u64 ReportAvalanche(OloEngine::Scene& scene, const AvalancheCall& call);
    // Control work waits for a free patroller of the resort's own crew and comes
    // before the opening sweeps. A sector with an open order keeps it.
    u64 OrderControl(OloEngine::Scene& scene, const AvalancheCall& call);
    // When control work was last finished in a sector, or empty.
    [[nodiscard]] std::optional<u64> ControlledAt(const OloEngine::Scene& scene, u64 sector);

    // ── Module ──────────────────────────────────────────────────────────────

    // The outgoing month cannot close with patrol wages still due.
    [[nodiscard]] bool SettleWages(OloEngine::Scene& scene, i32 year, u32 month);
    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    // After the guests: a crash is answered in the tick it happens in.
    [[nodiscard]] Clock::SceneListener ClockListener();
    void Register(OloEngine::GameModuleRegistry& registry);

    // ── The plan (KestrelPatrolPlan.cpp) ────────────────────────────────────

    inline constexpr u32 kNoWay = ~0u;

    // Rebuilds the ways when what they follow changed; `at` is the instant the
    // lifts are read at. Returns whether it did.
    bool RefreshPlan(const OloEngine::Scene& scene, Plan& plan, u64 at);
    // Places `crew` patrollers and measures every run's cover.
    void PlacePosts(const OloEngine::Scene& scene, Plan& plan, u32 crew);
    // Seconds between every node and `node` over the network: to it, or from it.
    void WaysTo(const Plan& plan, u64 node, OloEngine::TArray<u32>& seconds);
    void WaysFrom(const Plan& plan, u64 node, OloEngine::TArray<u32>& seconds);
    [[nodiscard]] u32 PlanNode(const Plan& plan, u64 node);
    [[nodiscard]] u32 OnFoot(PisteNetwork::Point from, PisteNetwork::Point to);
    // A node's place, or the shift base's for a node that is gone.
    [[nodiscard]] PisteNetwork::Point PlaceOf(const OloEngine::Scene& scene, const Plan& plan, u64 node);
    // The crew this policy hires for the open runs.
    [[nodiscard]] u32 CrewFor(const KestrelPatrolComponent& patrol);

    // The save-game serializer and the publisher (KestrelPatrolState.cpp).
    void RegisterState(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Patrol
