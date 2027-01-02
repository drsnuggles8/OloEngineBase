#include "OloEnginePCH.h"

#include "Kestrel/Patrol/KestrelPatrol.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/PerformanceProfiler.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Kestrel::Patrol
{
    using namespace OloEngine;

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Component = KestrelPatrolComponent;

        bool IsRescue(const Task& task)
        {
            return task.Kind != TaskKind::AvalancheControl;
        }

        bool Reached(const Task& task)
        {
            return task.State == TaskState::Working;
        }

        // ── The shift ───────────────────────────────────────────────────────

        struct Shift
        {
            u64 From = 0;
            u64 To = 0;
            u64 Close = 0; // the lifts': no sweep starts after it
        };

        // The shift of the day `at` lies in, empty outside the ski season.
        Shift ShiftOf(u64 at, const CalendarConfig& config)
        {
            const u64 day = at - at % kSecondsPerDay;
            const CalendarDate date = Calendar::DateOf(day, config);
            if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                return {};
            const u64 open = config.LiftsOpenSecond;
            const u64 close = config.LiftsCloseSecond;
            return { day + open - std::min<u64>(open, Tuning::kSweepLeadSeconds),
                     day + std::min<u64>(close + Tuning::kAfterCloseSeconds, kSecondsPerDay), day + close };
        }

        struct Watch
        {
            Scene& World;
            Component& Patrol;
            Shift Hours;
            bool OnShift = false;
            i32 Wanted = 0;   // the crew's size, 0 off the shift
            u64 PaidFrom = 0; // what this tick pays of
            u64 PaidTo = 0;
            u64 PaidSeconds = 0; // all patrollers together
            TArray<u32> Ways{};  // scratch
        };

        // ── Runs ────────────────────────────────────────────────────────────

        RunSweep& EnsureRun(Component& patrol, u64 segment)
        {
            const auto at = std::lower_bound(patrol.Runs.begin(), patrol.Runs.end(), segment, [](const RunSweep& run, u64 key)
                                             { return run.Segment < key; });
            const i32 index = static_cast<i32>(at - patrol.Runs.begin());
            if (at == patrol.Runs.end() || at->Segment != segment)
                patrol.Runs.Insert(RunSweep{ segment }, index);
            return patrol.Runs[index];
        }

        // Every ski run of the network has a record; one that opens waits for a
        // sweep, one that closes loses it. Runs guests already ski when the patrol
        // is first switched on keep going: nobody is thrown off them.
        void SyncRuns(Watch& watch, const CalendarConfig& config, u64 at)
        {
            Component& patrol = watch.Patrol;
            if (patrol.Started && patrol.Ways.RunsSynced)
                return;
            const bool inUse = !patrol.Started && Calendar::PhaseAt(at, config) == OperatingPhase::LiftsOpen;
            TArray<RunSweep> runs;
            if (const auto* network = PisteNetwork::Find(watch.World))
            {
                const auto& open = patrol.Ways.Runs;
                i32 next = 0;
                for (const auto& [id, segment] : network->GetGraph().Segments)
                {
                    if (segment.Kind != PisteNetwork::SegmentKind::Ski)
                        continue;
                    while (next < open.Num() && open[next].Segment < id)
                        ++next;
                    const bool isOpen = next < open.Num() && open[next].Segment == id;
                    const RunSweep* known = FindRun(patrol, id);
                    RunSweep run = known ? *known : RunSweep{ id };
                    if (!isOpen)
                        run.State = SweepState::Closed;
                    else if (!patrol.Started || run.State == SweepState::Closed)
                        run.State = inUse ? SweepState::Swept : SweepState::Pending;
                    if (run.State == SweepState::Closed || run.State == SweepState::Pending)
                        run.At = 0;
                    else if (inUse)
                        run.At = at;
                    runs.Add(run);
                }
            }
            patrol.Runs = std::move(runs);
            patrol.Started = true;
            patrol.Ways.RunsSynced = true;
            ++patrol.SweepRevision;
        }

        // How much longer a sweep takes on this snow, percent. New snow hides what
        // the patrol looks for; ice and chopped-up snow need marking.
        u32 SnowPercent(const Scene& scene, const PlanRun& run)
        {
            switch (Snow::QualityAt(scene, { run.SnowX, run.SnowZ }))
            {
                case Snow::Quality::Powder:
                    return 200;
                case Snow::Quality::Crud:
                case Snow::Quality::Ice:
                    return 150;
                case Snow::Quality::Slush:
                    return 125;
                case Snow::Quality::Bare:
                case Snow::Quality::Packed:
                case Snow::Quality::Wet:
                    break;
            }
            return 100;
        }

        // ── The crew ────────────────────────────────────────────────────────

        bool IsFree(const Patroller& patroller, u64 now)
        {
            return patroller.Does == Duty::Moving || (patroller.Does == Duty::Idle && patroller.Until <= now);
        }

        // Sends home whoever is too many and has nothing to finish, wherever it stands in
        // the crew: nobody free is left while there are too many, so none gets a new call.
        // It is paid until `now`. The shift can end inside a tick: from that second nobody
        // is wanted, and whoever is still busy is paid until it is done.
        void Dismiss(Watch& watch, u64 now)
        {
            Component& patrol = watch.Patrol;
            if (now >= watch.Hours.To)
                watch.Wanted = 0;
            for (i32 i = patrol.Crew.Num() - 1; i >= 0 && patrol.Crew.Num() > watch.Wanted; --i)
            {
                if (patrol.Crew[i].Does != Duty::Idle && patrol.Crew[i].Does != Duty::Moving)
                    continue;
                patrol.Crew.RemoveAt(i);
                if (patrol.CrewNumbers.IsValidIndex(i))
                    patrol.CrewNumbers.RemoveAt(i);
                watch.PaidSeconds += std::clamp(now, watch.PaidFrom, watch.PaidTo) - watch.PaidFrom;
                // Calls name their patroller by its position.
                for (Task& task : patrol.Tasks)
                {
                    if (task.Patroller > static_cast<u32>(i) + 1)
                        --task.Patroller;
                }
            }
        }

        // Hired at the shift's start, sent home at its end, larger or smaller when
        // the runs or the player's number change. Whoever is busy finishes first.
        void Hire(Watch& watch, u64 at)
        {
            Component& patrol = watch.Patrol;
            watch.Wanted = watch.OnShift ? static_cast<i32>(CrewFor(patrol)) : 0;
            Dismiss(watch, at);
            while (patrol.Crew.Num() < watch.Wanted)
                patrol.Crew.Add(Patroller{ patrol.Ways.Base, at, at });
            while (patrol.CrewNumbers.Num() < patrol.Crew.Num())
                patrol.CrewNumbers.Add(++patrol.LastCrewNumber);
            if (watch.OnShift && patrol.Ways.PostedCrew != static_cast<u32>(watch.Wanted))
                PlacePosts(watch.World, patrol.Ways, static_cast<u32>(watch.Wanted));
        }

        // The second a free patroller is at a place `beyond` seconds past the node
        // watch.Ways leads to, over the network or straight across on foot.
        u64 ArrivalOf(const Watch& watch, const Patroller& patroller, PisteNetwork::Point place, u32 beyond, u64 now)
        {
            const Plan& plan = watch.Patrol.Ways;
            u64 way = OnFoot(PlaceOf(watch.World, plan, patroller.At), place);
            const u32 node = PlanNode(plan, patroller.At);
            if (node != kNoWay && watch.Ways[static_cast<i32>(node)] != kNoWay)
                way = std::min<u64>(way, static_cast<u64>(watch.Ways[static_cast<i32>(node)]) + beyond);
            return std::max(now, patroller.Until) + way;
        }

        // ── Calls ───────────────────────────────────────────────────────────

        void CountResponse(ResponseDay& day, u64 waited, bool outside)
        {
            ++day.Reached;
            day.OutsideHelp += outside ? 1 : 0;
            day.WaitedSeconds += waited;
            day.WorstSeconds = std::max(day.WorstSeconds, static_cast<u32>(std::min<u64>(waited, std::numeric_limits<u32>::max())));
        }

        void Release(Component& patrol, const Task& task, u64 at)
        {
            if (task.Patroller == 0 || task.Patroller > static_cast<u32>(patrol.Crew.Num()))
                return;
            patrol.Crew[static_cast<i32>(task.Patroller) - 1] = Patroller{ task.End != 0 ? task.End : patrol.Ways.Base, at, at };
        }

        void Finish(Watch& watch, const Task& task)
        {
            Component& patrol = watch.Patrol;
            Release(patrol, task, task.DoneAt);
            if (IsRescue(task))
            {
                if (task.Subject != 0)
                    (void)Guests::EvacuateInjured(watch.World, task.Subject, task.ReachedAt - task.ReportedAt, task.DoneAt);
                return;
            }
            const auto at = std::lower_bound(patrol.Controls.begin(), patrol.Controls.end(), task.Subject, [](const ControlRecord& record, u64 key)
                                             { return record.Sector < key; });
            if (at != patrol.Controls.end() && at->Sector == task.Subject)
                at->DoneAt = task.DoneAt;
            else
                patrol.Controls.Insert(ControlRecord{ task.Subject, task.DoneAt }, static_cast<i32>(at - patrol.Controls.begin()));
        }

        // Everything due by `now`: arrivals, outside help, finished work, sweeps.
        void Complete(Watch& watch, u64 now)
        {
            Component& patrol = watch.Patrol;
            for (i32 i = 0; i < patrol.Tasks.Num();)
            {
                Task& task = patrol.Tasks[i];
                const bool outside = task.State == TaskState::Waiting && IsRescue(task) && task.ReportedAt + Tuning::kOutsideHelpSeconds <= now;
                if (outside)
                    task.ReachedAt = task.ReportedAt + Tuning::kOutsideHelpSeconds;
                if (outside || (task.State == TaskState::OnTheWay && task.ReachedAt <= now))
                {
                    task.State = TaskState::Working;
                    task.DoneAt = task.ReachedAt + task.WorkSeconds;
                    if (IsRescue(task))
                        CountResponse(patrol.Today, task.ReachedAt - task.ReportedAt, outside);
                }
                if (!Reached(task) || task.DoneAt > now)
                {
                    ++i;
                    continue;
                }
                const Task done = task;
                patrol.Tasks.RemoveAt(i);
                Finish(watch, done);
            }
            for (Patroller& patroller : patrol.Crew)
            {
                if ((patroller.Does != Duty::Moving && patroller.Does != Duty::Sweeping) || patroller.Until > now)
                    continue;
                if (patroller.Does == Duty::Sweeping)
                {
                    // A run that closed under the sweep, whatever it did since, is
                    // not swept by it: its record no longer names this one's end.
                    if (const RunSweep* known = FindRun(patrol, patroller.Subject); known && known->State == SweepState::Sweeping && known->At == patroller.Until)
                    {
                        EnsureRun(patrol, patroller.Subject).State = SweepState::Swept;
                        ++patrol.SweepRevision;
                    }
                }
                patroller = Patroller{ patroller.At, patroller.Until, patroller.Until };
            }
        }

        // The waiting calls in the order they are answered: a slide before a crash
        // before control work, then the longest wait. Returns whether somebody was there
        // already: that call is under way in this very second.
        bool Answer(Watch& watch, u64 now)
        {
            Component& patrol = watch.Patrol;
            const auto anyFree = [&]
            { return std::ranges::any_of(patrol.Crew, [now](const Patroller& patroller)
                                         { return IsFree(patroller, now); }); };
            TArray<i32> calls;
            for (i32 i = 0; i < patrol.Tasks.Num(); ++i)
            {
                if (patrol.Tasks[i].State == TaskState::Waiting && patrol.Tasks[i].ReportedAt <= now)
                    calls.Add(i);
            }
            const auto urgency = [&](i32 index)
            {
                const Task& task = patrol.Tasks[index];
                const u32 rank = task.Kind == TaskKind::AvalancheRescue ? 0u : task.Kind == TaskKind::Crash ? 1u
                                                                                                            : 2u;
                return std::tuple(rank, task.ReportedAt, task.Id);
            };
            std::sort(calls.begin(), calls.end(), [&](i32 a, i32 b)
                      { return urgency(a) < urgency(b); });
            bool there = false;
            for (const i32 index : calls)
            {
                if (!anyFree())
                    break;
                Task& task = patrol.Tasks[index];
                WaysTo(patrol.Ways, task.Node, watch.Ways);
                i32 nearest = -1;
                u64 soonest = std::numeric_limits<u64>::max();
                for (i32 i = 0; i < patrol.Crew.Num(); ++i)
                {
                    if (!IsFree(patrol.Crew[i], now))
                        continue;
                    const u64 arrival = ArrivalOf(watch, patrol.Crew[i], { task.X, task.Z }, task.BeyondSeconds, now);
                    if (arrival < soonest)
                    {
                        soonest = arrival;
                        nearest = i;
                    }
                }
                // The mountain rescue is there sooner: the call stays with it, and
                // with whoever comes free nearer before then.
                if (nearest < 0 || (IsRescue(task) && soonest >= task.ReportedAt + Tuning::kOutsideHelpSeconds))
                    continue;
                task.State = TaskState::OnTheWay;
                task.ReachedAt = soonest;
                task.Patroller = static_cast<u32>(nearest) + 1;
                Patroller& patroller = patrol.Crew[nearest];
                patroller.Does = IsRescue(task) ? Duty::Rescuing : Duty::Controlling;
                patroller.Subject = task.Id;
                patroller.Since = now;
                patroller.Until = soonest + task.WorkSeconds;
                there = there || soonest <= now;
            }
            return there;
        }

        // Each free patroller takes the run it can start soonest; the ones the
        // player wants first before all others, waived ones last.
        void Sweep(Watch& watch, u64 now)
        {
            Component& patrol = watch.Patrol;
            if (!watch.OnShift || now < watch.Hours.From || now >= watch.Hours.Close || patrol.Sweeps == static_cast<u32>(SweepPolicy::Off))
                return;
            i32 pending = static_cast<i32>(std::ranges::count(patrol.Runs, SweepState::Pending, &RunSweep::State));
            for (Patroller& patroller : patrol.Crew)
            {
                if (pending == 0)
                    return;
                if (!IsFree(patroller, now))
                    continue;
                WaysFrom(patrol.Ways, patroller.At, watch.Ways);
                const auto here = PlaceOf(watch.World, patrol.Ways, patroller.At);
                const PlanRun* chosen = nullptr;
                RunSweep* record = nullptr;
                std::pair<u32, u64> best{ ~0u, 0 };
                i32 next = 0;
                for (const PlanRun& run : patrol.Ways.Runs)
                {
                    while (next < patrol.Runs.Num() && patrol.Runs[next].Segment < run.Segment)
                        ++next;
                    if (next >= patrol.Runs.Num() || patrol.Runs[next].Segment != run.Segment || patrol.Runs[next].State != SweepState::Pending)
                        continue;
                    const u32 rank = patrol.Runs[next].Order == SweepOrder::First ? 0u : patrol.Runs[next].Order == SweepOrder::Normal ? 1u
                                                                                                                                       : 2u;
                    const u64 way = std::min(watch.Ways[static_cast<i32>(run.From)],
                                             OnFoot(here, PlaceOf(watch.World, patrol.Ways, patrol.Ways.Nodes[static_cast<i32>(run.From)])));
                    if (const std::pair<u32, u64> key{ rank, way }; !chosen || key < best)
                    {
                        best = key;
                        chosen = &run;
                        record = &patrol.Runs[next];
                    }
                }
                if (!chosen)
                    return;
                const u64 top = std::max(now, patroller.Until) + best.second;
                const u64 checking = std::max<u64>(60, static_cast<u64>(chosen->UsualSeconds) * Tuning::kSweepPercent / 100 * SnowPercent(watch.World, *chosen) / 100);
                patroller = Patroller{ patrol.Ways.Nodes[static_cast<i32>(chosen->To)], top, top + checking, chosen->Segment, Duty::Sweeping };
                record->State = SweepState::Sweeping;
                record->At = patroller.Until;
                --pending;
            }
        }

        void ReturnToPosts(Watch& watch, u64 now)
        {
            Component& patrol = watch.Patrol;
            if (!watch.OnShift || now < watch.Hours.From)
                return;
            const auto& posts = patrol.Ways.Posts;
            for (i32 i = 0; i < std::min(patrol.Crew.Num(), posts.Num()); ++i)
            {
                Patroller& patroller = patrol.Crew[i];
                if (patroller.Does != Duty::Idle || patroller.Until > now || patroller.At == posts[i])
                    continue;
                WaysTo(patrol.Ways, posts[i], watch.Ways);
                const u64 there = ArrivalOf(watch, patroller, PlaceOf(watch.World, patrol.Ways, posts[i]), 0, now);
                patroller = Patroller{ posts[i], now, std::max(there, now + 1), 0, Duty::Moving };
            }
        }

        // The first second after `now` at which something changes by itself.
        u64 NextChange(const Component& patrol, u64 now)
        {
            u64 next = Clock::kNever;
            const auto consider = [&](u64 at)
            {
                if (at > now)
                    next = std::min(next, at);
            };
            for (const Task& task : patrol.Tasks)
            {
                switch (task.State)
                {
                    case TaskState::Waiting:
                        consider(task.ReportedAt);
                        if (IsRescue(task))
                            consider(task.ReportedAt + Tuning::kOutsideHelpSeconds);
                        break;
                    case TaskState::OnTheWay:
                        consider(task.ReachedAt);
                        break;
                    case TaskState::Working:
                        consider(task.DoneAt);
                        break;
                    case TaskState::Count:
                        break;
                }
            }
            for (const Patroller& patroller : patrol.Crew)
            {
                if (patroller.Does == Duty::Idle || patroller.Does == Duty::Moving || patroller.Does == Duty::Sweeping)
                    consider(patroller.Until);
            }
            return next;
        }

        // ── Wages ───────────────────────────────────────────────────────────

        void PostWages(Scene& scene, Component& patrol, Ledger::LedgerMonth month)
        {
            (void)Ledger::PostOwed(scene, Construction::kBook, month, Ledger::ExpenseCategory::Wages, patrol.UnpostedWages, patrol.WageErrorReported, "the ski patrol's");
        }

        void AccrueWages(Component& patrol, u64 paid)
        {
            const i64 wages = Ledger::AccrueHourly(patrol.Ways.HourlyWage, paid, patrol.WageRemainder);
            patrol.PaidSeconds += paid;
            patrol.WagesToday += wages;
            patrol.UnpostedWages += wages;
        }

        // ── The clock listener ──────────────────────────────────────────────

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            const Component* patrol = Find(scene);
            if (!patrol)
                return Clock::kNever;
            const Shift hours = ShiftOf(from, config);
            const u64 end = from + config.TickSeconds;
            // Every tick of a shift: the crew is paid, and follows the network, the
            // lifts and the player at once. Off it a crew still there is on its way home.
            if (patrol->UnpostedWages > 0 || !patrol->Crew.IsEmpty() || (hours.From < end && from < hours.To))
                return from;
            u64 next = Clock::kNever;
            if (from < hours.From)
                next = hours.From;
            else if (const Shift tomorrow = ShiftOf(from - from % kSecondsPerDay + kSecondsPerDay, config); tomorrow.To != 0)
                next = tomorrow.From;
            next = std::min(next, NextChange(*patrol, from == 0 ? 0 : from - 1));
            return next == Clock::kNever ? next : std::max(from, next - next % config.TickSeconds);
        }

        void Tick(Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
        {
            const auto tick = OloEngine::ScopedHeadlessProfiler::Zone("Patrol::Tick");
            Component* patrol = Find(scene);
            if (!patrol)
                return;
            const u64 end = start + seconds;
            Watch watch{ scene, *patrol, ShiftOf(start, config) };
            const u64 from = std::max(start, watch.Hours.From);
            const u64 to = std::min(end, watch.Hours.To);
            watch.OnShift = from < to;
            if (!watch.OnShift && patrol->Crew.IsEmpty() && patrol->UnpostedWages == 0 &&
                std::ranges::none_of(patrol->Tasks, &IsRescue))
                return;

            (void)RefreshPlan(scene, patrol->Ways, start);
            if (watch.OnShift)
                SyncRuns(watch, config, from);
            watch.PaidFrom = watch.OnShift ? from : start;
            watch.PaidTo = end;
            Hire(watch, watch.PaidFrom);
            const auto following = [&](u64 now)
            {
                const u64 next = NextChange(*patrol, now);
                return watch.OnShift && now < to ? std::min(next, to) : next;
            };
            for (u64 now = start; now < end; now = following(now))
            {
                // Again when a call's patroller stood beside it: nothing later would say so.
                // Each round finishes or starts work on a call, so it ends.
                do
                {
                    Complete(watch, now);
                    Dismiss(watch, now);
                } while (Answer(watch, now));
                Sweep(watch, now);
                ReturnToPosts(watch, now);
            }
            // Whoever went home during the tick is counted already.
            AccrueWages(*patrol, watch.PaidSeconds + (watch.PaidTo - watch.PaidFrom) * static_cast<u64>(patrol->Crew.Num()));
            const CalendarDate date = Calendar::DateOf(start, config);
            PostWages(scene, *patrol, { date.Year, date.Month });
            ++patrol->Revision;
        }

        // Midnight. The guests have just taken everybody still out home, casualties
        // included: a wait that lasted until now counts, and the day is over.
        void OnEvent(Scene& scene, const CalendarConfig&, ClockState& state, const ClockEvent& event)
        {
            if (event.Class != ClockEventClass::Day || event.Sequence != 0)
                return;
            Component* patrol = Find(scene);
            if (!patrol)
                return;
            patrol->Yesterday = DayEndingAt(*patrol, state.Now);
            patrol->Today = {};
            i32 kept = 0;
            for (i32 i = 0; i < patrol->Tasks.Num(); ++i)
            {
                Task task = patrol->Tasks[i];
                if (IsRescue(task))
                    continue;
                // Control work nobody finished waits for the next shift.
                task.State = TaskState::Waiting;
                task.Patroller = 0;
                task.ReachedAt = task.DoneAt = 0;
                patrol->Tasks[kept++] = task;
            }
            patrol->Tasks.SetNum(kept, EAllowShrinking::No);
            patrol->Crew.Reset();
            patrol->CrewNumbers.Reset();
            for (RunSweep& run : patrol->Runs)
            {
                if (run.State == SweepState::Closed)
                    continue;
                run.State = SweepState::Pending;
                run.At = 0;
            }
            patrol->WagesToday = 0;
            ++patrol->SweepRevision;
            ++patrol->Revision;
        }

        // ── Commands ────────────────────────────────────────────────────────

        Verdict ValidatePatrol(const Scene&, const SetPatrolCommand& command)
        {
            if (command.AutomaticCrew > 1 || command.Sweeps >= static_cast<u32>(SweepPolicy::Count) || command.Reserved != 0)
                return Verdict::Refuse("AutomaticCrew and Sweeps are 0 or 1 and Reserved is 0.");
            if (command.AutomaticCrew != 0 && command.Patrollers != 0)
                return Verdict::Refuse("An automatic crew takes no number of patrollers.");
            if (command.Patrollers > kMaxPatrollers)
                return Verdict::Refuse(std::format("A patrol has at most {} patrollers.", kMaxPatrollers));
            return Verdict::Accept();
        }

        void ApplyPatrol(Scene& scene, const SetPatrolCommand& command)
        {
            Component& patrol = Ensure(scene);
            patrol.AutomaticCrew = command.AutomaticCrew != 0;
            patrol.Patrollers = command.Patrollers;
            patrol.Sweeps = command.Sweeps;
            ++patrol.SweepRevision;
            ++patrol.Revision;
        }

        Verdict ValidateRunSweep(const Scene& scene, const SetRunSweepCommand& command)
        {
            if (command.Order >= static_cast<u32>(SweepOrder::Count) || command.Reserved != 0)
                return Verdict::Refuse("Choose to have the run checked in turn, before the others, or to open it unchecked.");
            if (!Find(scene))
                return Verdict::Refuse("This resort has no ski patrol.");
            const auto* network = PisteNetwork::Find(scene);
            if (!network || !network->GetCorridors().contains(command.Segment))
                return Verdict::Refuse("Select a piste to change when it is checked.");
            return Verdict::Accept();
        }

        Verdict ApplyRunSweep(Scene& scene, const SetRunSweepCommand& command)
        {
            if (auto verdict = ValidateRunSweep(scene, command); !verdict.Accepted)
                return verdict;
            Component& patrol = *Find(scene);
            EnsureRun(patrol, command.Segment).Order = static_cast<SweepOrder>(command.Order);
            ++patrol.SweepRevision;
            ++patrol.Revision;
            return Verdict::Accept();
        }

        // ── Reports ─────────────────────────────────────────────────────────

        // The point `permille` of the way along a corridor's centre line.
        PisteNetwork::Point AlongCorridor(const PisteNetwork::Corridor& corridor, u32 permille)
        {
            const auto& samples = corridor.Samples;
            const auto length = [&](i32 i)
            {
                // Decimetres keep the squares inside an i64 for any two points.
                const i64 x = (static_cast<i64>(samples[i].Position.X) - samples[i - 1].Position.X) / 10;
                const i64 z = (static_cast<i64>(samples[i].Position.Z) - samples[i - 1].Position.Z) / 10;
                return static_cast<i64>(std::sqrt(static_cast<f64>(x * x + z * z)));
            };
            i64 total = 0;
            for (i32 i = 1; i < samples.Num(); ++i)
                total += length(i);
            i64 left = total * std::min(permille, 1'000u) / 1'000;
            for (i32 i = 1; i < samples.Num(); ++i)
            {
                const i64 piece = length(i);
                if (left <= piece && piece > 0)
                {
                    const auto& a = samples[i - 1].Position;
                    const auto& b = samples[i].Position;
                    return { static_cast<i32>(a.X + (static_cast<i64>(b.X) - a.X) * left / piece),
                             static_cast<i32>(a.Z + (static_cast<i64>(b.Z) - a.Z) * left / piece) };
                }
                left -= piece;
            }
            return samples.Last().Position;
        }

        u64 AddTask(Component& patrol, Task task)
        {
            // Beyond this the save could not be loaded again. The caller's guest is
            // still taken home at midnight.
            if (patrol.Tasks.Num() >= static_cast<i32>(kMaxTasks))
            {
                OLO_ERROR("[Kestrel.Patrol] {} calls are open; another one is refused.", kMaxTasks);
                return 0;
            }
            task.Id = patrol.NextTask++;
            patrol.Tasks.Add(task);
            ++patrol.Revision;
            return task.Id;
        }

        u64 AddAvalancheTask(Scene& scene, const AvalancheCall& call, TaskKind kind)
        {
            Component* patrol = Find(scene);
            if (!patrol)
                return 0;
            Task task;
            task.Kind = kind;
            task.Subject = call.Subject;
            task.Node = task.End = call.Node;
            task.X = call.Place.X;
            task.Z = call.Place.Z;
            if (const auto* network = PisteNetwork::Find(scene))
            {
                if (const auto node = network->GetNodes().find(call.Node); node != network->GetNodes().end())
                    task.BeyondSeconds = OnFoot(node->second.Position, call.Place);
            }
            task.WorkSeconds = call.WorkSeconds;
            task.ReportedAt = call.At;
            return AddTask(*patrol, task);
        }
    } // namespace

    // ── Queries ─────────────────────────────────────────────────────────────

    const KestrelPatrolComponent* Find(const Scene& scene)
    {
        const Component* found = nullptr;
        u64 foundId = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, Component>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!found || id < foundId)
            {
                found = &view.get<Component>(entity);
                foundId = id;
            }
        }
        return found;
    }

    KestrelPatrolComponent* Find(Scene& scene)
    {
        return const_cast<Component*>(Find(std::as_const(scene)));
    }

    KestrelPatrolComponent& Ensure(Scene& scene)
    {
        if (Component* existing = Find(scene))
            return *existing;
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    const Task* FindTask(const KestrelPatrolComponent& patrol, u64 id)
    {
        const auto it = std::lower_bound(patrol.Tasks.begin(), patrol.Tasks.end(), id, [](const Task& task, u64 key)
                                         { return task.Id < key; });
        return it != patrol.Tasks.end() && it->Id == id ? &*it : nullptr;
    }

    const RunSweep* FindRun(const KestrelPatrolComponent& patrol, u64 segment)
    {
        const auto it = std::lower_bound(patrol.Runs.begin(), patrol.Runs.end(), segment, [](const RunSweep& run, u64 key)
                                         { return run.Segment < key; });
        return it != patrol.Runs.end() && it->Segment == segment ? &*it : nullptr;
    }

    bool HoldsRun(const KestrelPatrolComponent& patrol, u64 segment)
    {
        if (!patrol.Started || patrol.Sweeps == static_cast<u32>(SweepPolicy::Off) || (!patrol.AutomaticCrew && patrol.Patrollers == 0))
            return false;
        const RunSweep* run = FindRun(patrol, segment);
        return !run || (run->State != SweepState::Swept && run->Order != SweepOrder::Waived);
    }

    bool IsUnswept(const KestrelPatrolComponent& patrol, u64 segment)
    {
        if (!patrol.Started)
            return false;
        const RunSweep* run = FindRun(patrol, segment);
        return !run || run->State != SweepState::Swept;
    }

    std::string_view Describe(SweepState state, bool held)
    {
        switch (state)
        {
            case SweepState::Closed:
            case SweepState::Swept:
                break;
            case SweepState::Pending:
                return held ? "It waits until the patrol has checked it." : "Nobody has checked it today, so more guests get hurt.";
            case SweepState::Sweeping:
                return held ? "The patrol checks it now, then it opens." : "The patrol checks it now.";
            case SweepState::Count:
                break;
        }
        return {};
    }

    Help HelpOf(const Task& task)
    {
        const u64 midnight = task.ReportedAt - task.ReportedAt % kSecondsPerDay + kSecondsPerDay;
        const u64 arrives = task.State == TaskState::Waiting ? task.ReportedAt + Tuning::kOutsideHelpSeconds : task.ReachedAt;
        // Midnight takes home whoever still waits.
        return { std::min(arrives, midnight), task.Patroller == 0 || arrives > midnight };
    }

    bool HasUnattendedCasualty(const KestrelPatrolComponent& patrol, u64 segment, u64 at)
    {
        return std::ranges::any_of(patrol.Tasks, [segment, at](const Task& task)
                                   { return task.Segment == segment && IsRescue(task) && task.ReportedAt <= at && at < HelpOf(task).At; });
    }

    std::optional<Response> ResponseOf(const Scene& scene)
    {
        const Component* patrol = Find(scene);
        return patrol ? std::optional(Response{ patrol->Today, patrol->Yesterday }) : std::nullopt;
    }

    ResponseDay DayEndingAt(const KestrelPatrolComponent& patrol, u64 at)
    {
        ResponseDay day = patrol.Today;
        for (const Task& task : patrol.Tasks)
        {
            // A patroller who gets there in that very second did reach the guest.
            const bool patrolled = task.State == TaskState::OnTheWay && task.ReachedAt <= at;
            if (IsRescue(task) && !Reached(task))
                CountResponse(day, at - std::min(at, task.ReportedAt), !patrolled);
        }
        return day;
    }

    // ── Calls ───────────────────────────────────────────────────────────────

    bool ReportCrash(Scene& scene, const Casualty& casualty)
    {
        Component* patrol = Find(scene);
        if (!patrol)
            return false;
        Task task;
        task.Subject = casualty.Guest;
        task.Segment = casualty.Segment;
        task.Node = task.End = casualty.End;
        task.WorkSeconds = Tuning::kTreatSeconds;
        task.ReportedAt = casualty.At;
        const auto* network = PisteNetwork::Find(scene);
        PisteNetwork::Point place = PlaceOf(scene, patrol->Ways, casualty.End);
        if (network)
        {
            const auto& segments = network->GetGraph().Segments;
            // A run taken off the network under its guest leaves the end node.
            if (const auto run = segments.find(casualty.Segment); run != segments.end() && run->second.Kind == PisteNetwork::SegmentKind::Ski)
            {
                const u64 usual = run->second.TravelSeconds;
                const u64 permille = std::min(casualty.Permille, 1'000u);
                task.Node = run->second.From;
                task.BeyondSeconds = static_cast<u32>(usual * permille / 1'000 * Tuning::kSkiPercent / 100);
                task.WorkSeconds += static_cast<u32>(usual * (1'000 - permille) / 1'000 * Tuning::kSledPercent / 100);
                place = AlongCorridor(network->GetCorridors().at(casualty.Segment), static_cast<u32>(permille));
            }
        }
        task.X = place.X;
        task.Z = place.Z;
        return AddTask(*patrol, task) != 0;
    }

    void FollowPiste(Scene& scene, const TArray<PisteNetwork::Stretch>& before, const TArray<PisteNetwork::Stretch>& after)
    {
        using PisteNetwork::kSameShare;
        using PisteNetwork::Stretch;
        Component* patrol = Find(scene);
        if (!patrol || !patrol->Started || before.IsEmpty() || after.IsEmpty())
            return;
        const u64 now = Clock::Now(scene);
        // What has been checked, as shares of the piste.
        std::vector<std::pair<f64, f64>> checked;
        std::vector<std::pair<u64, RunSweep>> known;
        for (const Stretch& part : before)
        {
            if (const RunSweep* run = FindRun(*patrol, part.Segment))
            {
                known.emplace_back(part.Segment, *run);
                if (run->State == SweepState::Swept)
                    checked.emplace_back(part.From, part.To);
            }
        }
        const auto knownOf = [&](u64 segment) -> const RunSweep*
        {
            const auto at = std::ranges::find(known, segment, &std::pair<u64, RunSweep>::first);
            return at == known.end() ? nullptr : &at->second;
        };

        // Who checks a part of it keeps the place and the pace, and goes on to the end of the part that is there now.
        struct Way
        {
            u64 Segment = 0;
            f64 At = 0.0;
            u64 Until = 0;
        };
        std::vector<Way> ways;
        bool changed = false;
        for (Patroller& patroller : patrol->Crew)
        {
            if (patroller.Does != Duty::Sweeping)
            {
                // Or stands, or soon will, at a junction that is gone.
                const auto end = std::ranges::find(before, patroller.At, &Stretch::End);
                if (end != before.end() && std::ranges::find(after, patroller.At, &Stretch::End) == after.end())
                {
                    patroller.At = PisteNetwork::StretchAt(after, end->To - kSameShare).End;
                    changed = true;
                }
                continue;
            }
            const auto was = std::ranges::find(before, patroller.Subject, &Stretch::Segment);
            if (was == before.end() || was->To <= was->From || patroller.Until <= patroller.Since)
                continue;
            const f64 pace = (was->To - was->From) / static_cast<f64>(patroller.Until - patroller.Since);
            const f64 gone = now > patroller.Since ? static_cast<f64>(now - patroller.Since) : 0.0;
            const f64 at = std::min(was->From + pace * gone, was->To - kSameShare);
            const RunSweep* run = knownOf(was->Segment);
            const bool counts = run && run->State == SweepState::Sweeping && run->At == patroller.Until;
            const Stretch& is = PisteNetwork::StretchAt(after, at);
            if (!PisteNetwork::SameStretch(is, *was))
            {
                const auto seconds = [pace](f64 share)
                { return std::llround(share / pace); };
                // One still on the way up starts at the top of the part, at the second it was to start.
                const i64 later = now < patroller.Since ? 0 : std::max<i64>(seconds(is.From - was->From), -static_cast<i64>(patroller.Since));
                patroller.Since += static_cast<u64>(later);
                patroller.Until = std::max(patroller.Since + static_cast<u64>(std::max<i64>(seconds(is.To - is.From), 1)), now + 1);
                patroller.Subject = is.Segment;
                patroller.At = is.End;
                changed = true;
            }
            if (counts)
            {
                checked.emplace_back(now < patroller.Since ? is.From : was->From, now < patroller.Since ? is.From : at);
                ways.push_back({ is.Segment, now < patroller.Since ? is.From : at, patroller.Until });
            }
        }
        std::ranges::sort(checked);
        const auto isChecked = [&](f64 from, f64 to)
        {
            for (const auto& [first, last] : checked)
            {
                if (first <= from + kSameShare)
                    from = std::max(from, last);
            }
            return from >= to - kSameShare;
        };

        for (const Stretch& part : after)
        {
            if (std::ranges::any_of(before, [&](const Stretch& was)
                                    { return PisteNetwork::SameStretch(part, was); }))
                continue;
            const RunSweep* was = knownOf(part.Segment);
            if (!was)
                was = knownOf(PisteNetwork::StretchAt(before, 0.5 * (part.From + part.To)).Segment);
            if (!was)
                continue;
            RunSweep run = *was;
            run.Segment = part.Segment;
            if (run.State != SweepState::Closed)
            {
                // Of several on it, the first one down that leaves nothing above it unchecked.
                const Way* way = nullptr;
                for (const Way& each : ways)
                {
                    if (each.Segment == part.Segment && isChecked(part.From, each.At) && (!way || each.Until < way->Until))
                        way = &each;
                }
                if (isChecked(part.From, part.To))
                {
                    run.At = run.State == SweepState::Swept ? run.At : now;
                    run.State = SweepState::Swept;
                }
                else if (way)
                {
                    run.State = SweepState::Sweeping;
                    run.At = way->Until;
                }
                else
                {
                    run.State = SweepState::Pending;
                    run.At = 0;
                }
            }
            EnsureRun(*patrol, part.Segment) = run;
            changed = true;
        }
        // A part that is gone: the next piste can take its ID, and nobody has checked that one.
        changed |= patrol->Runs.RemoveAll([&](const RunSweep& run)
                                          { return std::ranges::find(before, run.Segment, &Stretch::Segment) != before.end() &&
                                                   std::ranges::find(after, run.Segment, &Stretch::Segment) == after.end(); }) > 0;
        if (changed)
        {
            ++patrol->SweepRevision;
            ++patrol->Revision;
        }
    }

    u64 ReportAvalanche(Scene& scene, const AvalancheCall& call)
    {
        return AddAvalancheTask(scene, call, TaskKind::AvalancheRescue);
    }

    u64 OrderControl(Scene& scene, const AvalancheCall& call)
    {
        const Component* patrol = Find(std::as_const(scene));
        if (!patrol || call.Subject == 0)
            return 0;
        const auto open = std::ranges::find_if(patrol->Tasks, [&](const Task& task)
                                               { return task.Kind == TaskKind::AvalancheControl && task.Subject == call.Subject; });
        return open != patrol->Tasks.end() ? open->Id : AddAvalancheTask(scene, call, TaskKind::AvalancheControl);
    }

    std::optional<u64> ControlledAt(const Scene& scene, u64 sector)
    {
        const Component* patrol = Find(scene);
        if (!patrol)
            return std::nullopt;
        const auto it = std::lower_bound(patrol->Controls.begin(), patrol->Controls.end(), sector, [](const ControlRecord& record, u64 key)
                                         { return record.Sector < key; });
        return it != patrol->Controls.end() && it->Sector == sector ? std::optional(it->DoneAt) : std::nullopt;
    }

    // ── Module ──────────────────────────────────────────────────────────────

    bool SettleWages(Scene& scene, i32 year, u32 month)
    {
        Component* patrol = Find(scene);
        if (!patrol || patrol->UnpostedWages <= 0)
            return true;
        PostWages(scene, *patrol, { year, month });
        ++patrol->Revision;
        return patrol->UnpostedWages == 0;
    }

    Clock::SceneListener ClockListener()
    {
        // Wages write the ledger's channel and a rescue the guests'; both are
        // already declared on the clock system by their listeners.
        static constexpr std::array writes{ kStateChannel };
        return {
            .Name = "Patrol",
            .Writes = writes,
            .RngDomains = {},
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        RegisterState(registry);
        registry.AddCommand<SetPatrolCommand>(std::string(kSetPatrolCommand), &ValidatePatrol, &ApplyPatrol);
        registry.AddCommand<SetRunSweepCommand>(std::string(kSetRunSweepCommand), &ValidateRunSweep, &ApplyRunSweep);
    }
} // namespace Kestrel::Patrol
