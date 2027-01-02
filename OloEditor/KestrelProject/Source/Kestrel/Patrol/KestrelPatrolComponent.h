#pragma once

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <array>

namespace Kestrel::Patrol
{
    // What a patroller is doing.
    enum class Duty : u8
    {
        Idle,        // standing at the node At
        Moving,      // on its way to its post At, there at Until; can be called on the way
        Sweeping,    // checking the run Subject before it opens, at its end At at Until
        Rescuing,    // on the task Subject, free at its End once it is done
        Controlling, // the same, avalanche control work (#1739)
        Count
    };

    enum class TaskKind : u8
    {
        Crash,            // an injured guest on a run
        AvalancheRescue,  // a guest caught in a slide (#1739 reports it)
        AvalancheControl, // control work in a slope sector (#1739 orders it)
        Count
    };

    enum class TaskState : u8
    {
        Waiting,  // nobody is on the way yet
        OnTheWay, // help arrives at ReachedAt
        Working,  // help is there until DoneAt
        Count
    };

    // One call for the patrol. Subject is the guest of a rescue and the caller's
    // sector of control work. Patroller 0 on a task that is on the way or being
    // worked on means outside help (the mountain rescue from the valley).
    struct Task
    {
        u64 Id = 0;
        u64 Subject = 0;
        u64 Segment = 0;       // the run it is on, 0 off the runs
        u64 Node = 0;          // the network node help passes on its way there
        u64 End = 0;           // the node the patroller is at when it is done
        u32 BeyondSeconds = 0; // skiing from Node to the place
        i32 X = 0;             // the place, absolute centimetres
        i32 Z = 0;
        u32 WorkSeconds = 0; // from the arrival until it is done
        u64 ReportedAt = 0;
        u64 ReachedAt = 0;
        u64 DoneAt = 0;
        u32 Patroller = 0; // 1-based position in the crew
        TaskKind Kind = TaskKind::Crash;
        TaskState State = TaskState::Waiting;
    };

    // One patroller, interchangeable: the crew is a staff count (AUD-15), not named people.
    struct Patroller
    {
        u64 At = 0;      // the node it is at, or is at once Until has come
        u64 Since = 0;   // when it began: a sweep, the second it starts down the run
        u64 Until = 0;   // when it is free at At
        u64 Subject = 0; // Sweeping: the run; Rescuing and Controlling: the task
        Duty Does = Duty::Idle;
    };

    // The player's word on a run's opening sweep.
    enum class SweepOrder : u8
    {
        Normal,
        First,  // swept before the others
        Waived, // opens without waiting for a sweep
        Count
    };

    enum class SweepState : u8
    {
        Closed,   // its construction is not open
        Pending,  // waits for a patroller
        Sweeping, // a patroller is on it, done at At
        Swept,    // checked today, at At
        Count
    };

    struct RunSweep
    {
        u64 Segment = 0;
        u64 At = 0;
        SweepOrder Order = SweepOrder::Normal;
        SweepState State = SweepState::Closed;
    };

    // The last control work finished in a sector (#1739 reads when).
    struct ControlRecord
    {
        u64 Sector = 0;
        u64 DoneAt = 0;
    };

    // How long injured guests waited for help in one day: from the fall until
    // somebody was with them. What the safety reputation reads (#1860).
    struct ResponseDay
    {
        u64 Reached = 0;       // guests help came to
        u64 OutsideHelp = 0;   // of those, the ones the resort's own patrol did not reach
        u64 WaitedSeconds = 0; // all their waits together
        u32 WorstSeconds = 0;

        [[nodiscard]] u32 AverageSeconds() const
        {
            return Reached ? static_cast<u32>(WaitedSeconds / Reached) : 0;
        }
        [[nodiscard]] auto operator==(const ResponseDay&) const -> bool = default;
    };

    enum class SweepPolicy : u32
    {
        Automatic, // a run opens once the patrol has swept it
        Off,       // runs open unswept
        Count
    };

    // ── Derived (KestrelPatrolPlan.cpp) ─────────────────────────────────────

    struct PlanEdge
    {
        u32 From = 0; // dense node indices
        u32 To = 0;
        u32 Seconds = 0; // a patroller's
    };

    struct PlanRun
    {
        u64 Segment = 0;
        u32 From = 0;
        u32 To = 0;
        u32 UsualSeconds = 0; // a typical guest's
        u32 CoverSeconds = 0; // from the nearest post to its middle; ~0 without a crew
        f32 SnowX = 0.0f;     // the middle of its centre line, absolute metres
        f32 SnowZ = 0.0f;
    };

    // The ways a patroller can go and where the crew stands by, a function of the
    // network, the construction lifecycle, the content and the lifts staff can ride.
    struct Plan
    {
        bool Valid = false;
        bool RunsSynced = false;
        u64 Network = ~0ull;
        u64 Construction = ~0ull;
        u64 Content = ~0ull;
        u64 LiftKey = ~0ull;

        OloEngine::TArray<u64> Nodes; // sorted; a node's dense index is its position
        OloEngine::TArray<PlanEdge> Edges;
        OloEngine::TArray<u32> OutStart; // CSR, Nodes.Num() + 1 entries
        OloEngine::TArray<u32> OutEdges;
        OloEngine::TArray<u32> InStart;
        OloEngine::TArray<u32> InEdges;
        OloEngine::TArray<PlanRun> Runs; // open runs, by Segment
        OloEngine::TArray<u32> LiftTops; // dense, ascending, distinct
        u64 Base = 0;                    // where a shift starts
        u32 AutomaticCrew = 0;
        i64 HourlyWage = 0;

        // The posts of the first PostedCrew patrollers.
        OloEngine::TArray<u64> Posts;
        u32 PostedCrew = ~0u;
    };
} // namespace Kestrel::Patrol

namespace Kestrel
{
    // The resort's ski patrol (issue #1857). One per scene, on the world entity.
    // Its presence switches the patrol on: a scene authors it, a new world starts with
    // `"patrol": 1` (World::NewWorld), or the Kestrel.SetPatrol command creates it.
    // Without it injured guests get the
    // abstract recovery at the run's end and runs open unswept (#1746).
    //
    // Everything below the two authored policies is runtime state, saved with a
    // save-game and covered by the state digest; only the patrol commands, the
    // guests' reports and the patrol clock listener change it.
    struct KestrelPatrolComponent
    {
        // Whether the resort hires as many patrollers as its open runs need
        // (AUD-15), or exactly Patrollers.
        OLO_PROPERTY()
        bool AutomaticCrew = true;

        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 256)
        u32 Patrollers = 0;

        // Patrol::SweepPolicy.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 1)
        u32 Sweeps = 0;

        // ── State ────────────────────────────────────────────────────────────

        // Whether the patrol has worked a shift: runs are held for their sweep
        // from then on.
        OLO_SERIALIZE(Skip)
        bool Started = false;
        // The patrollers on duty. A task names one by its 1-based position.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Patrol::Patroller> Crew;
        // The open calls, by Id.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Patrol::Task> Tasks;
        OLO_SERIALIZE(Skip)
        u64 NextTask = 1;
        // Every ski run of the network, by Segment.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Patrol::RunSweep> Runs;
        // By Sector.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Patrol::ControlRecord> Controls;
        OLO_SERIALIZE(Skip)
        Patrol::ResponseDay Today;
        OLO_SERIALIZE(Skip)
        Patrol::ResponseDay Yesterday;
        OLO_SERIALIZE(Skip)
        u64 WageRemainder = 0; // minor-unit seconds, below 3 600
        OLO_SERIALIZE(Skip)
        i64 WagesToday = 0;
        OLO_SERIALIZE(Skip)
        i64 UnpostedWages = 0; // refused by the ledger, retried every tick

        // ── Derived and publisher bookkeeping (neither saved nor digested) ───

        OLO_SERIALIZE(Skip)
        Patrol::Plan Ways;
        // Changes when a run starts or stops waiting for its sweep: the guests'
        // routing tables rebuild on it.
        OLO_SERIALIZE(Skip)
        u64 SweepRevision = 0;
        // Each of the crew by a number nobody else has had since the scene began, place for place.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<u32> CrewNumbers;
        OLO_SERIALIZE(Skip)
        u32 LastCrewNumber = 0;
        OLO_SERIALIZE(Skip)
        u64 Revision = 0;
        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;
        OLO_SERIALIZE(Skip)
        std::array<u64, 2> PublishedWorld{ ~0ull, ~0ull }; // the network's revision and construction's
        // Seconds paid patrollers have been on duty, all together: the audit's count,
        // like KestrelLiftsComponent::OperatorSeconds.
        OLO_SERIALIZE(Skip)
        u64 PaidSeconds = 0;
        OLO_SERIALIZE(Skip)
        bool WageErrorReported = false;
        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
