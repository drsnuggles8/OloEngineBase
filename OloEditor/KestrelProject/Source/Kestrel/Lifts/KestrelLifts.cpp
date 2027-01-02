#include "OloEnginePCH.h"

#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "OloEngine/Core/PerformanceProfiler.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Reputation/KestrelReputationInputs.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <utility>

namespace Kestrel::Lifts
{
    using namespace OloEngine;

    namespace
    {
        using Verdict = GameCommandVerdict;
        using Component = KestrelLiftsComponent;

        // The book running costs post to: the resort's, the one construction uses.
        constexpr Ledger::BookKey kBook = Construction::kBook;

        // 1: lifts, queues, riders on the line, the day's figures (#1743).
        // 2: operator contracts and payroll (#1750).
        // 3: the seat the front of the queue missed (#2191).
        // 4: a lift's speed, and when each rider on the line got on (#1864).
        constexpr u32 kSaveVersion = 4;
        // A queue or a line longer than this is a malformed save, not a busy lift:
        // above kMaxQueue, and above the riders the fastest demand puts on the
        // longest line (100 000 an hour for its ride of up to 56 hours).
        constexpr u32 kMaxRiders = 1u << 24;
        // The longest carrier interval the schema allows: 1000 m at 0.1 m/s.
        constexpr u32 kMaxIntervalMs = 10'000'000;
        // The slowest a lift runs in wind, in percent of its speed (the schema's least WindSlowPercent).
        constexpr u32 kLeastSpeedPercent = 10;
        constexpr u32 kMaxRecentMinutes = 60;
        constexpr u32 kMaxDemandPerHour = 100'000;
        // Fixed-width fields of one rider, and the minimum of one lift record.
        constexpr u32 kRiderBytes = 8 + 8 + 1;
        constexpr u32 kMinLiftBytes = 8 + 4 + 8 + 4 + 4 + 8 + 4 + 4 + 4 + 3 * 8 + 4 + 4 + 4 + 8 + 4 + 4 + 4 + 8 + 8 + 6 * 8 + 8 + 4;

        constexpr u64 kSecondsPerHour = 3'600;
        // DemandCredit units per rider: 3 600 seconds x 100 percent.
        constexpr u64 kDemandUnitsPerRider = kSecondsPerHour * 100;
        // Compact a FIFO once this many consumed entries lead it.
        constexpr u32 kCompactAfter = 1'024;

        // The content fields the machine reads (LiftType schema 3).
        constexpr std::string_view kKind = "Kind";
        constexpr std::string_view kCarrierCapacity = "CarrierCapacity";
        constexpr std::string_view kRopeSpeed = "RopeSpeed";
        constexpr std::string_view kCarrierSpacing = "CarrierSpacing";
        constexpr std::string_view kRatedCapacity = "RatedCapacity";
        constexpr std::array<std::string_view, kSkillCount> kLoading = { "BeginnerLoading", "IntermediateLoading", "ExpertLoading" };
        constexpr std::string_view kUnloadSeconds = "UnloadSeconds";
        constexpr std::string_view kPowerKilowatts = "PowerKilowatts";
        constexpr std::string_view kEnergyCost = "EnergyCostPerHour";
        constexpr std::string_view kMaintenanceCost = "MaintenanceCostPerHour";
        constexpr std::string_view kWindSlow = "WindSlowKmh";
        constexpr std::string_view kWindStop = "WindStopKmh";
        constexpr std::string_view kWindSlowPercent = "WindSlowPercent";

        Component* FindWritable(Scene& scene)
        {
            return const_cast<Component*>(Find(std::as_const(scene)));
        }

        Lift* FindWritableLift(Component& lifts, u64 id)
        {
            return const_cast<Lift*>(FindLift(lifts, id));
        }

        std::string NameOf(const ContentDefinition& definition)
        {
            return std::string(definition.GetString("Name").value_or(definition.Id.ToView()));
        }

        // ── The gates ───────────────────────────────────────────────────────

        const ContentDefinition* TypeOf(const ContentDatabase* content, const Lift& lift)
        {
            const ContentDefinition* type = content ? content->Find(lift.Type.ToView()) : nullptr;
            return type && type->Type.ToView() == Content::kLiftType ? type : nullptr;
        }

        // The lift's machine from the world's pinned content, read again only
        // when the content's fingerprint changes; empty when its type is not a
        // LiftType there.
        const std::optional<Machine>& MachineFor(const ContentDatabase* content, const Lift& lift)
        {
            const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
            if (lift.CachedContent != fingerprint)
            {
                const ContentDefinition* type = TypeOf(content, lift);
                lift.CachedMachine = type ? MachineOf(*type) : std::nullopt;
                lift.CachedContent = fingerprint;
            }
            return lift.CachedMachine;
        }

        // The lift segment `segment` of the piste network, or null.
        const PisteNetwork::Segment* LiftSegment(const Scene& scene, u64 segment)
        {
            const auto* network = PisteNetwork::Find(scene);
            if (!network)
                return nullptr;
            const auto& segments = network->GetGraph().Segments;
            const auto found = segments.find(segment);
            return found != segments.end() && found->second.Kind == PisteNetwork::SegmentKind::Lift ? &found->second : nullptr;
        }

        bool InNetwork(const Scene& scene, u64 segment)
        {
            return LiftSegment(scene, segment) != nullptr;
        }

        // A machine must pass the same gates to hire an operator and to run.
        Status Eligibility(const Scene& scene, const Lift& lift, bool typeKnown)
        {
            auto stopped = [](StopCause cause)
            { return Status{ LiftState::Stopped, cause }; };
            if (!typeKnown)
                return stopped(StopCause::UnknownType);
            const PisteNetwork::Segment* line = LiftSegment(scene, lift.Id);
            if (!line)
                return stopped(StopCause::NotInNetwork);
            // The line was rebound to another construction object (an edit after
            // registration): the lift's own lifecycle no longer speaks for it.
            if (line->ConstructionObject != 0 && line->ConstructionObject != lift.ConstructionObject)
                return stopped(StopCause::LineRebound);
            const auto availability = Construction::QueryAvailability(scene, lift.ConstructionObject);
            if (!availability)
                return stopped(StopCause::NotBuilt);
            switch (availability->Status)
            {
                case Construction::Lifecycle::Red:
                    return stopped(StopCause::UnderConstruction);
                case Construction::Lifecycle::Yellow:
                    return { LiftState::TestRun, StopCause::TestRun };
                case Construction::Lifecycle::Green:
                    break;
            }
            if (availability->Closures != 0)
                return stopped(StopCause::TemporaryClosure);
            return { LiftState::Running, StopCause::None };
        }

        // Hire by contract, not by tick. A single pass issues unique slots to
        // eligible lines, including while paused. Changes to the sorted list
        // and policy invalidate the roster directly. A closed line releases its
        // slot for the next eligible ID. No per-guest search through the pool.
        void Reconcile(const Scene& scene, const Component& lifts, const ContentDatabase* content)
        {
            auto& roster = lifts.Roster;
            const auto* site = Construction::Find(scene);
            const u64 construction = site ? site->Revision : 0;
            const u64 network = PisteNetwork::RevisionOf(scene);
            const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
            if (roster.Valid && roster.Construction == construction && roster.Network == network && roster.Content == fingerprint)
                return;

            roster = { .Construction = construction, .Network = network, .Content = fingerprint, .Valid = true };
            if (content)
            {
                const auto models = content->GetDefinitions(Content::kEconomyModel);
                if (!models.IsEmpty())
                    roster.HourlyWage = models[0]->GetInteger("OperatorHourlyWage").value_or(0);
            }
            const u32 limit = lifts.Staffing == StaffingPolicy::Required && roster.HourlyWage > 0 ? lifts.OperatorLimit : 0;
            for (const Lift& line : lifts.Operated)
            {
                line.OperatorSlot = 0;
                if (roster.Hired < limit && Eligibility(scene, line, MachineFor(content, line).has_value()).Cause == StopCause::None)
                    line.OperatorSlot = ++roster.Hired;
            }
        }

        // The gates at simulated second `at`, which lies in `phase`.
        Status Evaluate(const Scene& scene, const Component& lifts, const Lift& lift, const std::optional<Machine>& machine, OperatingPhase phase, u64 at)
        {
            const Status eligible = Eligibility(scene, lift, machine.has_value());
            if (eligible.Cause != StopCause::None)
                return eligible;
            auto stopped = [](StopCause cause)
            { return Status{ LiftState::Stopped, cause }; };
            if (lifts.Staffing == StaffingPolicy::Required && lift.OperatorSlot == 0)
                return stopped(StopCause::NoOperators);
            // The season is over: like any other shut gate, nobody stays.
            if (phase == OperatingPhase::OffSeason)
                return stopped(StopCause::OutOfSeason);
            const u32 gust = LiftWind::GustAt(scene, lift, at);
            const u32 shown = gust >= machine->SlowWind ? LiftWind::KilometresPerHour(gust) : 0;
            // Too much wind (#1864): nobody boards, and it stands still once the last rider is up.
            if (gust >= machine->StopWind && (phase == OperatingPhase::LiftsOpen || lift.OnLine() > 0))
                return { lift.OnLine() > 0 ? LiftState::Closing : LiftState::Stopped, StopCause::Wind, shown };
            if (phase == OperatingPhase::LiftsOpen)
                return { LiftState::Running, StopCause::None, shown };
            // The day is over: the queue closes, and the riders already in it ride.
            if ((lift.QueueLength() > 0 && gust < machine->StopWind) || lift.OnLine() > 0)
                return { LiftState::Closing, StopCause::AfterHours, shown };
            return stopped(StopCause::AfterHours);
        }

        OperatingPhase PhaseAt(const Scene& scene, u64 at)
        {
            const auto* clock = Clock::Find(scene);
            return Calendar::PhaseAt(at, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
        }

        // ── The machine ─────────────────────────────────────────────────────

        void Compact(TArray<Rider>& riders, u32& head)
        {
            if (head == static_cast<u32>(riders.Num()))
            {
                riders.Reset();
                head = 0;
            }
            else if (head >= kCompactAfter && head * 2 >= static_cast<u32>(riders.Num()))
            {
                riders.RemoveAt(0, static_cast<i32>(head), EAllowShrinking::No);
                head = 0;
            }
        }

        // A guest rider (kGuestRiderBit) goes back to the guests (#1745).
        void HandBack(TArray<Handoff>& handoffs, const Lift& lift, u64 rider, u64 at, HandoffKind kind, u64 boarded = 0)
        {
            if ((rider & kGuestRiderBit) != 0)
                handoffs.Add(Handoff{ rider, lift.Id, at, kind, boarded });
        }

        // Whoever is in front now has been offered no seat yet.
        void NewFront(Lift& lift)
        {
            lift.FrontOfferedMs = 0;
            lift.FrontOfferedSeat = 0;
        }

        void TurnAway(TArray<Handoff>& handoffs, Lift& lift, u64 at)
        {
            for (u32 i = lift.QueueHead; i < static_cast<u32>(lift.Queue.Num()); ++i)
                HandBack(handoffs, lift, lift.Queue[static_cast<i32>(i)].Id, at, HandoffKind::TurnedAway);
            lift.TurnedAwayToday += lift.QueueLength();
            lift.Queue.Reset();
            lift.QueueHead = 0;
            lift.Queued = {};
            lift.LoadCredit = 0;
            NewFront(lift);
        }

        // A rider joins the back of the queue, or is turned away from a full one.
        bool Enqueue(Lift& lift, const Rider& rider)
        {
            if (lift.QueueLength() >= kMaxQueue)
            {
                ++lift.TurnedAwayToday;
                return false;
            }
            lift.Queue.Add(rider);
            ++lift.Queued[static_cast<u32>(rider.Level)];
            return true;
        }

        // Everyone on the line is put off at once (a shut gate); a guest is at the
        // top station at `at`.
        void UnloadAll(TArray<Handoff>& handoffs, Lift& lift, u64 at)
        {
            for (u32 i = lift.LineHead; i < static_cast<u32>(lift.Line.Num()); ++i)
            {
                const auto& rider = lift.Line[static_cast<i32>(i)];
                HandBack(handoffs, lift, rider.Id, at, HandoffKind::Delivered, rider.Boarded);
            }
            lift.DeliveredToday += lift.OnLine();
            lift.Line.Reset();
            lift.LineHead = 0;
        }

        // The lift's speed from `at` on. Everything on the rope keeps its place: what is left of
        // the way, for a carrier and for a rider, takes as much longer or shorter as the speed says.
        void SetSpeed(Lift& lift, const Machine& nominal, u32 percent, u64 at)
        {
            if (lift.SpeedPercent == percent)
                return;
            const u64 before = AtSpeed(nominal, lift.SpeedPercent).IntervalMs;
            const u64 after = AtSpeed(nominal, percent).IntervalMs;
            lift.CarrierPhaseMs = static_cast<u32>(std::min(lift.CarrierPhaseMs % before * after / before, after - 1));
            for (u32 i = lift.LineHead; i < static_cast<u32>(lift.Line.Num()); ++i)
            {
                u64& arrives = lift.Line[static_cast<i32>(i)].Since;
                if (arrives > at)
                    arrives = at + std::max<u64>(1, ((arrives - at) * lift.SpeedPercent + percent / 2) / percent);
            }
            lift.SpeedPercent = percent;
        }

        // The test rider source: whole riders of each skill owed for the tick join
        // at its start, beginners first, then intermediates, then experts.
        void GenerateDemand(Component& lifts, Lift& lift, u64 start, u32 seconds)
        {
            if (lift.DemandPerHour == 0)
                return;
            const std::array<u64, kSkillCount> shares = { lift.BeginnerPercent, lift.IntermediatePercent,
                                                          100u - lift.BeginnerPercent - lift.IntermediatePercent };
            for (u32 skill = 0; skill < kSkillCount; ++skill)
            {
                u64& credit = lift.DemandCredit[skill];
                credit += static_cast<u64>(lift.DemandPerHour) * shares[skill] * seconds;
                const u64 riders = credit / kDemandUnitsPerRider;
                credit %= kDemandUnitsPerRider;
                for (u64 i = 0; i < riders; ++i)
                    (void)Enqueue(lift, Rider{ lifts.NextTestRider++, start, static_cast<Skill>(skill) });
            }
        }

        // A boarding, counted in the minute its carrier passed: a long tick spreads
        // its boardings over the minutes they happened in.
        void RecordBoarding(Lift& lift, u64 passesAt)
        {
            const u64 minute = passesAt / 60;
            if (!lift.RecentMinutes.IsEmpty() && lift.RecentMinutes.Last().Minute == minute)
                ++lift.RecentMinutes.Last().Riders;
            else
                lift.RecentMinutes.Add(MinuteCount{ minute, 1 });
        }

        // Carriers that pass the loading point after `start` and up to `to`, each offering
        // its seats to the front of the queue, to whoever joined before it passes. Running
        // to one second and on to the next gives the same as running to the last at once. A
        // guest's wait ends here, whatever becomes of its ride: `waits` counts it (#1860). One
        // turned away is counted by the guests, who take it back.
        void Dispatch(Component& lifts, Lift& lift, const Machine& machine, bool disruption, u64 start, u64 to, u64 partEnd, Reputation::Inputs* waits)
        {
            if (lift.CarrierPhaseMs >= machine.IntervalMs)
            {
                // The machine never leaves a phase of a whole interval; a save from
                // other content or a content reload in a live world can. Said, then
                // reduced modulo the interval.
                if (!std::exchange(lifts.PhaseErrorReported, true))
                    OLO_ERROR("[Kestrel.Lifts] Lift {} has a carrier phase of {} ms, past its {} ms interval; it is reduced modulo the interval.",
                              lift.Id, lift.CarrierPhaseMs, machine.IntervalMs);
                lift.CarrierPhaseMs %= machine.IntervalMs;
            }
            const u64 total = static_cast<u64>(lift.CarrierPhaseMs) + (to - start) * 1'000;
            if (total < machine.IntervalMs)
            {
                lift.CarrierPhaseMs = static_cast<u32>(total);
                return;
            }
            const u32 ride = RideSeconds(machine, lift.LengthMetres);
            const u64 carriers = total / machine.IntervalMs;
            for (u64 carrier = 1; carrier <= carriers && lift.QueueLength() > 0; ++carrier)
            {
                const u64 passesAtMs = start * 1'000 + carrier * machine.IntervalMs - lift.CarrierPhaseMs;
                const u64 passesAt = passesAtMs / 1'000;
                for (u32 seat = 0; seat < machine.CarrierCapacity && lift.QueueLength() > 0; ++seat)
                {
                    const Rider& front = lift.Queue[static_cast<i32>(lift.QueueHead)];
                    if (front.Since * 1'000 >= passesAtMs)
                        break; // it came as this carrier went
                    ++lift.SeatsOfferedToday;
                    lift.LoadCredit += disruption ? machine.LoadingPercent[static_cast<u32>(front.Level)] : 100u;
                    if (lift.LoadCredit < 100)
                    {
                        ++lift.SeatsMissedToday;
                        if (lift.FrontOfferedMs == 0)
                        {
                            lift.FrontOfferedMs = passesAtMs;
                            lift.FrontOfferedSeat = seat;
                        }
                        continue;
                    }
                    lift.LoadCredit -= 100;
                    const u64 waited = passesAt - front.Since;
                    lift.WaitSecondsToday += waited;
                    if ((front.Id & kGuestRiderBit) != 0)
                        Reputation::CountWait(waits, waited);
                    // FIFO by arrival: a machine that changed with the content (a
                    // shorter unload, a faster rope) never lets a rider overtake.
                    const u64 arrives = std::max(passesAt + ride, lift.OnLine() > 0 ? lift.Line.Last().Since : 0);
                    lift.Line.Add(Rider{ front.Id, arrives, front.Level, passesAt });
                    --lift.Queued[static_cast<u32>(front.Level)];
                    ++lift.QueueHead;
                    NewFront(lift);
                    ++lift.BoardedToday;
                    // A carrier passing at the tick's end instant boarded within it.
                    RecordBoarding(lift, std::min(passesAt, partEnd - 1));
                }
            }
            lift.CarrierPhaseMs = static_cast<u32>(total % machine.IntervalMs);
            Compact(lift.Queue, lift.QueueHead);
        }

        // Riders whose carrier reached the top station by `to`; a guest goes back
        // to the guests at its arrival second (#1745).
        void Deliver(TArray<Handoff>& handoffs, Lift& lift, u64 to)
        {
            if (lift.OnLine() == 0 || lift.Line[static_cast<i32>(lift.LineHead)].Since > to)
                return;
            while (lift.OnLine() > 0 && lift.Line[static_cast<i32>(lift.LineHead)].Since <= to)
            {
                const Rider& rider = lift.Line[static_cast<i32>(lift.LineHead)];
                lift.LastArrival = rider.Since;
                HandBack(handoffs, lift, rider.Id, rider.Since, HandoffKind::Delivered, rider.Boarded);
                ++lift.LineHead;
                ++lift.DeliveredToday;
            }
            Compact(lift.Line, lift.LineHead);
        }

        void PruneRecent(Lift& lift, u64 end)
        {
            // The buckets of the minutes [end - 60 min, end]: 61 when the tick ends
            // inside a minute (a tick shorter than 60 s).
            const u64 endMinute = end / 60;
            i32 stale = 0;
            while (stale < lift.RecentMinutes.Num() && lift.RecentMinutes[stale].Minute + kMaxRecentMinutes < endMinute)
                ++stale;
            if (stale > 0)
                lift.RecentMinutes.RemoveAt(0, stale, EAllowShrinking::No);
        }

        // ── The clock listener ──────────────────────────────────────────────

        bool HasArrears(const Component& lifts)
        {
            return lifts.UnpostedEnergy > 0 || lifts.UnpostedMaintenance > 0 || lifts.UnpostedWages > 0;
        }

        void PostExpenses(Scene& scene, Component& lifts, Ledger::LedgerMonth month)
        {
            constexpr std::string_view whose = "the lifts'";
            (void)Ledger::PostOwed(scene, kBook, month, Ledger::ExpenseCategory::Wages, lifts.UnpostedWages, lifts.WageErrorReported, whose);
            (void)Ledger::PostOwed(scene, kBook, month, Ledger::ExpenseCategory::Energy, lifts.UnpostedEnergy, lifts.EnergyErrorReported, whose);
            (void)Ledger::PostOwed(scene, kBook, month, Ledger::ExpenseCategory::Maintenance, lifts.UnpostedMaintenance, lifts.MaintenanceErrorReported, whose);
        }

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            const Component* lifts = Find(scene);
            if (!lifts)
                return Clock::kNever;
            // A refused posting is retried every tick, lifts or not.
            if (HasArrears(*lifts))
                return from;
            if (lifts->Operated.IsEmpty())
                return Clock::kNever;
            const auto content = Content::ForScene(scene);
            Reconcile(scene, *lifts, content.Raw());
            // A tick that holds any open second counts as open: hours need not lie
            // on the tick grid, and the lift must not miss the part after opening.
            const bool opens = Calendar::PhaseSecondsBetween(from, from + config.TickSeconds, config).LiftsOpen > 0;
            const OperatingPhase phase = opens ? OperatingPhase::LiftsOpen : Calendar::PhaseAt(from, config);
            u64 next = Clock::kNever;
            for (const Lift& lift : lifts->Operated)
            {
                const Status status = Evaluate(scene, *lifts, lift, MachineFor(content.Raw(), lift), phase, from);
                // One the wind holds is asked again every tick: it starts by itself.
                if (status.State == LiftState::Running || status.State == LiftState::Closing || status.Cause == StopCause::Wind || lift.QueueLength() > 0 || lift.OnLine() > 0)
                    return from;
                // Waiting only on the hours: the tick that holds the next opening,
                // which the clock's own opening event, delivered on the grid, would
                // otherwise skip when the hours lie off it. (An out-of-season lift
                // needs no wake: the season opens at midnight, on the grid, and the
                // clock asks again after delivering it, when the lift is AfterHours.)
                if (status.Cause == StopCause::AfterHours)
                {
                    const u64 day = from - from % kSecondsPerDay;
                    const u64 opening = from <= day + config.LiftsOpenSecond ? day + config.LiftsOpenSecond
                                                                             : day + kSecondsPerDay + config.LiftsOpenSecond;
                    next = std::min(next, std::max(from, opening - opening % config.TickSeconds));
                }
            }
            return next;
        }

        // The first instant after `at` where the operating phase can change: the
        // day's opening, its closing, or midnight (where the season changes).
        u64 NextPhaseBoundary(u64 at, const CalendarConfig& config)
        {
            const u64 day = at - at % kSecondsPerDay;
            for (const u64 boundary : { day + config.LiftsOpenSecond, day + config.LiftsCloseSecond })
            {
                if (boundary > at)
                    return boundary;
            }
            return day + kSecondsPerDay;
        }

        // Whether the wind changes the speed of any lift today.
        bool IsWindy(const Scene& scene, const Component& lifts, const ContentDatabase* content, u64 at)
        {
            return std::ranges::any_of(lifts.Operated, [&](const Lift& lift)
                                       {
                const auto& machine = MachineFor(content, lift);
                (void)LiftWind::GustAt(scene, lift, at);
                return machine && lift.Wind && lift.Wind->Strongest >= machine->SlowWind; });
        }

        // Hours need not lie on the tick grid: each part of the tick runs in its own
        // phase (one part on the default 60 s grid). The part that begins at `start`:
        // the gates are read there and hold until its end.
        void OpenPart(Scene& scene, Component& lifts, const ContentDatabase* content, const CalendarConfig& config, u64 start)
        {
            TickRun& tick = lifts.Tick;
            tick.At = tick.PartStart = start;
            tick.PartEnd = std::min(tick.End, NextPhaseBoundary(start, config));
            // The wind changes on its own grid, which a tick of more than ten minutes goes past.
            if (const u64 gusts = start - start % LiftWind::kStepSeconds + LiftWind::kStepSeconds; gusts < tick.PartEnd && IsWindy(scene, lifts, content, start))
                tick.PartEnd = gusts;
            tick.Serving = 0;
            const OperatingPhase phase = Calendar::PhaseAt(start, config);
            for (Lift& lift : lifts.Operated)
            {
                const auto& machine = MachineFor(content, lift);
                const Status status = Evaluate(scene, lifts, lift, machine, phase, start);
                lift.Serving = ServesQueue(status.State);
                lift.Finishing = status.State == LiftState::Closing;
                lift.LastArrival = start;
                if (!lift.Serving)
                {
                    // Stopped, or a test run with no public riders: nobody waits and
                    // nobody rides. Costs are the running lifts'; a test run's is the
                    // construction test expense (#1850).
                    TurnAway(lifts.GuestHandoffs, lift, start);
                    UnloadAll(lifts.GuestHandoffs, lift, start);
                    if (machine)
                        SetSpeed(lift, *machine, 100, start);
                    continue;
                }
                SetSpeed(lift, *machine, status.WindKmh > 0 ? machine->SlowPercent : 100u, start);
                if (status.Cause == StopCause::Wind)
                    TurnAway(lifts.GuestHandoffs, lift, start); // its last riders go up, and nobody follows them
                ++tick.Serving;
                if (!lift.Finishing)
                    GenerateDemand(lifts, lift, start, static_cast<u32>(tick.PartEnd - start));
            }
        }

        // What the part cost, once the lifts have run to its end.
        void ClosePart(Component& lifts)
        {
            TickRun& tick = lifts.Tick;
            for (Lift& lift : lifts.Operated)
            {
                if (!lift.Serving)
                    continue;
                PruneRecent(lift, tick.PartEnd);
                // An open lift costs its hours whether anyone rides (D-18); a closing
                // one stops costing when its last rider is off.
                u64 running = tick.PartEnd - tick.PartStart;
                if (lift.Finishing && lift.QueueLength() == 0 && lift.OnLine() == 0)
                    running = std::min(running, lift.LastArrival - tick.PartStart);
                const u32 seconds = static_cast<u32>(running);
                lift.CostedSeconds += seconds;
                // Only actual operators draw pay, including the last queue
                // after hours. The fixture never creates a paid worker.
                if (lift.OperatorSlot != 0)
                {
                    lifts.OperatorSeconds += seconds;
                    tick.Wages += Ledger::AccrueHourly(lifts.Roster.HourlyWage, seconds, lifts.WageRemainder);
                }
                const i64 energy = Ledger::AccrueHourly(lift.CachedMachine->EnergyPerHour, seconds, lift.EnergyRemainder);
                const i64 maintenance = Ledger::AccrueHourly(lift.CachedMachine->MaintenancePerHour, seconds, lift.MaintenanceRemainder);
                lift.CostToday += energy + maintenance;
                tick.Energy += energy;
                tick.Maintenance += maintenance;
            }
        }

        // Opens the tick and no more: from here the lifts and the guests go by the
        // seconds together (RunTo), and FinishTick ends it.
        void Tick(Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
        {
            const auto tick = OloEngine::ScopedHeadlessProfiler::Zone("Lifts::Tick");
            Component* lifts = FindWritable(scene);
            if (!lifts)
                return;
            if (lifts->Tick.Open)
            {
                OLO_ERROR("[Kestrel.Lifts] The tick at simulated second {} was never ended: the guests' clock listener has to follow the lifts' "
                          "(Clock::ListenerRegistry). It is ended now.",
                          lifts->Tick.Start);
                FinishTick(scene, config);
            }
            const auto content = Content::ForScene(scene);
            Reconcile(scene, *lifts, content.Raw());
            lifts->Tick = { .Open = true, .Start = start, .End = start + seconds };
            OpenPart(scene, *lifts, content.Raw(), config, start);
        }

        void OnEvent(Scene& scene, const CalendarConfig&, ClockState&, const ClockEvent& event)
        {
            if (event.Class != ClockEventClass::Day || event.Sequence != 0)
                return;
            Component* lifts = FindWritable(scene);
            if (!lifts)
                return;
            for (Lift& lift : lifts->Operated)
            {
                lift.BoardedToday = 0;
                lift.DeliveredToday = 0;
                lift.TurnedAwayToday = 0;
                lift.SeatsOfferedToday = 0;
                lift.SeatsMissedToday = 0;
                lift.WaitSecondsToday = 0;
                lift.CostToday = 0;
            }
            ++lifts->Revision;
        }

        // ── Commands ────────────────────────────────────────────────────────

        Verdict ValidateRemove(const Scene& scene, const RemoveLiftCommand& command)
        {
            const Component* lifts = Find(scene);
            const Lift* lift = lifts ? FindLift(*lifts, command.Lift) : nullptr;
            if (!lift)
                return Verdict::Refuse("There is no registered lift with that ID.");
            if (lift->QueueLength() > 0 || lift->OnLine() > 0)
                return Verdict::Refuse("Riders are queuing for or riding this lift. Close it and let it empty first.");
            return Verdict::Accept();
        }

        Verdict ApplyRemove(Scene& scene, const RemoveLiftCommand& command)
        {
            if (auto verdict = ValidateRemove(scene, command); !verdict.Accepted)
                return verdict;
            Component& lifts = *FindWritable(scene);
            const auto at = std::ranges::find(lifts.Operated, command.Lift, &Lift::Id);
            lifts.Roster.Valid = false;
            lifts.Operated.RemoveAt(static_cast<i32>(at - lifts.Operated.begin()));
            ++lifts.Revision;
            return Verdict::Accept();
        }

        Verdict ValidateSwitch(u32 enabled, u32 reserved)
        {
            return enabled <= 1 && reserved == 0 ? Verdict::Accept() : Verdict::Refuse("Enabled is 0 or 1 and Reserved is 0.");
        }

        Verdict ValidateDemand(const Scene& scene, const SetDemandCommand& command)
        {
            const Component* lifts = Find(scene);
            if (!lifts || !FindLift(*lifts, command.Lift))
                return Verdict::Refuse("There is no registered lift with that ID.");
            if (command.RidersPerHour > kMaxDemandPerHour || command.BeginnerPercent + command.IntermediatePercent > 100)
                return Verdict::Refuse(std::format("Demand is at most {} riders per hour, and the beginner and intermediate shares add up to at most 100 %.",
                                                   kMaxDemandPerHour));
            return Verdict::Accept();
        }

        // ── Save ────────────────────────────────────────────────────────────

        void SerializeRiders(FArchive& ar, TArray<Rider>& riders, u32& head, bool line)
        {
            u32 count = static_cast<u32>(riders.Num()) - head;
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || count > kMaxRiders || !CountFitsRemainingBytes(ar, static_cast<u64>(count) * kRiderBytes))
                {
                    ar.SetError();
                    return;
                }
                riders.SetNum(static_cast<i32>(count));
                head = 0;
            }
            for (u32 i = head; i < static_cast<u32>(riders.Num()); ++i)
            {
                Rider& rider = riders[static_cast<i32>(i)];
                u8 level = static_cast<u8>(rider.Level);
                ar << rider.Id << rider.Since << level;
                if (line)
                    ar << rider.Boarded;
                if (ar.IsLoading())
                {
                    if (level >= kSkillCount)
                        ar.SetError();
                    rider.Level = static_cast<Skill>(level);
                }
                if (ar.IsError())
                    return;
            }
        }

        void SerializeLift(FArchive& ar, Lift& lift)
        {
            ar << lift.Id << lift.Type << lift.ConstructionObject << lift.LengthMetres << lift.RiseMetres << lift.RegisteredAt;
            ar << lift.DemandPerHour << lift.BeginnerPercent << lift.IntermediatePercent;
            for (u64& credit : lift.DemandCredit)
                ar << credit;
            ar << lift.SpeedPercent << lift.CarrierPhaseMs << lift.LoadCredit << lift.FrontOfferedMs << lift.FrontOfferedSeat;
            SerializeRiders(ar, lift.Queue, lift.QueueHead, false);
            if (ar.IsError())
                return;
            SerializeRiders(ar, lift.Line, lift.LineHead, true);
            if (ar.IsError())
                return;
            ar << lift.EnergyRemainder << lift.MaintenanceRemainder;
            ar << lift.BoardedToday << lift.DeliveredToday << lift.TurnedAwayToday << lift.SeatsOfferedToday << lift.SeatsMissedToday
               << lift.WaitSecondsToday << lift.CostToday;
            u32 recent = static_cast<u32>(lift.RecentMinutes.Num());
            ar << recent;
            if (ar.IsLoading())
            {
                if (ar.IsError() || recent > kMaxRecentMinutes + 1)
                {
                    ar.SetError();
                    return;
                }
                lift.RecentMinutes.SetNum(static_cast<i32>(recent));
            }
            for (MinuteCount& minute : lift.RecentMinutes)
                ar << minute.Minute << minute.Riders;
        }

        // Why a loaded lift could not have been produced by this module, or empty.
        std::string CheckLoaded(const Lift& lift, const Lift* previous)
        {
            if (previous && previous->Id >= lift.Id)
                return "lifts are not in ID order";
            if (lift.Id == 0 || !lift.Type.ToView().starts_with("kestrel.lift.") || lift.ConstructionObject == 0)
                return "a lift lacks its segment, type or construction object";
            if (lift.LengthMetres == 0 || lift.LengthMetres > kMaxLengthMetres || lift.RiseMetres > lift.LengthMetres)
                return "a lift's length or rise is out of range";
            if (lift.DemandPerHour > kMaxDemandPerHour || static_cast<u64>(lift.BeginnerPercent) + lift.IntermediatePercent > 100)
                return "a lift's demand is out of range";
            if (lift.SpeedPercent < kLeastSpeedPercent || lift.SpeedPercent > 100)
                return "a lift's speed is out of range";
            if (std::ranges::any_of(lift.DemandCredit, [](u64 credit)
                                    { return credit >= kDemandUnitsPerRider; }) ||
                lift.LoadCredit >= 100 || lift.CarrierPhaseMs >= static_cast<u64>(kMaxIntervalMs) * 100 / lift.SpeedPercent || lift.EnergyRemainder >= kSecondsPerHour ||
                lift.MaintenanceRemainder >= kSecondsPerHour)
                return "a lift's accumulators are out of range";
            if (std::ranges::any_of(lift.Line, [](const Rider& rider)
                                    { return rider.Boarded > rider.Since; }))
                return "a rider reaches the top before it got on";
            if (lift.FrontOfferedMs == 0 ? lift.FrontOfferedSeat != 0 : lift.QueueLength() == 0 || lift.LoadCredit == 0)
                return "a lift's missed seat has nobody waiting for the next one";
            for (i32 i = 1; i < lift.Line.Num(); ++i)
            {
                if (lift.Line[i - 1].Since > lift.Line[i].Since)
                    return "a lift's line is not in arrival order";
            }
            for (i32 i = 0; i < lift.RecentMinutes.Num(); ++i)
            {
                if (lift.RecentMinutes[i].Riders == 0 || (i > 0 && lift.RecentMinutes[i - 1].Minute >= lift.RecentMinutes[i].Minute))
                    return "a lift's recent throughput is malformed";
            }
            if (lift.CostToday < 0 || lift.CostToday > 24 * 2 * Content::kMaxHourlyLiftCost)
                return "a lift's cost is outside the range for a day of energy and maintenance";
            if (lift.QueueLength() > kMaxQueue)
                return "a lift's queue is longer than a lift keeps";
            return {};
        }

        void SerializeSave(FArchive& ar, Component& lifts)
        {
            u32 version = kSaveVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveVersion)
            {
                OLO_ERROR("[Kestrel.Lifts] The save's lifts are format {}; this build reads format {}. The load is refused rather than "
                          "misreading the lifts, their queues and riders: load a save made by this build, or start a new game.",
                          version, kSaveVersion);
                lifts = {};
                ar.SetError();
                return;
            }
            u8 staffing = static_cast<u8>(lifts.Staffing);
            ar << staffing << lifts.LoadingDisruption << lifts.NextTestRider << lifts.UnpostedEnergy << lifts.UnpostedMaintenance;
            ar << lifts.OperatorLimit << lifts.WageRemainder << lifts.UnpostedWages;
            u32 count = static_cast<u32>(lifts.Operated.Num());
            ar << count;
            if (ar.IsLoading())
            {
                if (ar.IsError() || staffing > static_cast<u8>(StaffingPolicy::FixtureSatisfied) || count > kMaxLifts ||
                    !CountFitsRemainingBytes(ar, static_cast<u64>(count) * kMinLiftBytes))
                {
                    OLO_ERROR("[Kestrel.Lifts] The save's lift block is truncated or out of range ({} lifts); the load is refused.", count);
                    lifts = {};
                    ar.SetError();
                    return;
                }
                lifts.Roster = {};
                lifts.Staffing = static_cast<StaffingPolicy>(staffing);
                // A load may land on a component that already holds lifts: start
                // from fresh records, so no derived count or cache survives it.
                lifts.Operated.Reset();
                lifts.Operated.SetNum(static_cast<i32>(count));
                lifts.BuiltAtCache.Reset();
                lifts.BuiltAtRevision = ~0ull;
            }
            for (Lift& lift : lifts.Operated)
            {
                SerializeLift(ar, lift);
                if (ar.IsError())
                    break;
            }
            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                OLO_ERROR("[Kestrel.Lifts] The save's lift block is truncated or malformed; the load is refused.");
                lifts = {};
                return;
            }
            // A save is a file from outside the process: refuse lifts this module
            // could not have produced.
            for (i32 i = 0; i < lifts.Operated.Num(); ++i)
            {
                if (const auto problem = CheckLoaded(lifts.Operated[i], i > 0 ? &lifts.Operated[i - 1] : nullptr); !problem.empty())
                {
                    OLO_ERROR("[Kestrel.Lifts] The save's lifts are inconsistent at lift {}: {}; the load is refused.", i, problem);
                    lifts = {};
                    ar.SetError();
                    return;
                }
            }
            for (Lift& lift : lifts.Operated)
            {
                for (const Rider& rider : lift.Queue)
                    ++lift.Queued[static_cast<u32>(rider.Level)];
            }
            // The clock stops at a failed month boundary. Leave room even if
            // a malformed save starts a month with a full month's arrears.
            constexpr i64 maxHours = 31LL * 24 * kMaxLifts;
            constexpr i64 maxPayroll = maxHours * Content::kMaxOperatorWage;
            constexpr i64 maxCost = maxHours * Content::kMaxHourlyLiftCost;
            static_assert(maxPayroll + 2 * maxCost <= std::numeric_limits<i64>::max() / 2);
            if (lifts.OperatorLimit > kMaxLifts || lifts.WageRemainder >= kSecondsPerHour ||
                lifts.UnpostedWages < 0 || lifts.UnpostedWages > maxPayroll ||
                lifts.UnpostedEnergy < 0 || lifts.UnpostedEnergy > maxCost ||
                lifts.UnpostedMaintenance < 0 || lifts.UnpostedMaintenance > maxCost || lifts.NextTestRider == 0)
            {
                OLO_ERROR("[Kestrel.Lifts] The save's lift policy is inconsistent; the load is refused.");
                lifts = {};
                ar.SetError();
                return;
            }
            ++lifts.Revision;
        }

        // ── Views ───────────────────────────────────────────────────────────

        // The objects' build seconds, read again only when construction changed.
        void RefreshBuiltAt(const Scene& scene, Component& lifts, u64 revision)
        {
            if (lifts.BuiltAtRevision == revision)
                return;
            lifts.BuiltAtRevision = revision;
            lifts.BuiltAtCache.Reset();
            if (const auto* site = Construction::Find(scene))
            {
                for (const auto& record : site->Records)
                {
                    if (record.Present)
                        lifts.BuiltAtCache.Add(BuiltRecord{ record.Id, record.BuiltAt });
                }
            }
            std::ranges::sort(lifts.BuiltAtCache, {}, &BuiltRecord::Object);
        }

        // The object's build second, or empty when it does not exist.
        std::optional<u64> BuiltAt(const Component& lifts, u64 object)
        {
            const auto it = std::lower_bound(lifts.BuiltAtCache.begin(), lifts.BuiltAtCache.end(), object, [](const BuiltRecord& record, u64 key)
                                             { return record.Object < key; });
            return it != lifts.BuiltAtCache.end() && it->Object == object ? std::optional<u64>(it->BuiltAt) : std::nullopt;
        }

        // An estimate of the wait of a rider with the riders `ahead` (per skill) in front of
        // it: the next carrier, then the seats they need at their skills' loading shares at the
        // machine's carrier rate. The rider's own missed seats and the
        // lift's current loading credit are not counted.
        u32 ExpectedWaitSeconds(const Lift& lift, const std::array<u32, kSkillCount>& ahead, const Machine& machine, bool disruption)
        {
            u64 seatHundredths = 0;
            for (u32 skill = 0; skill < kSkillCount; ++skill)
                seatHundredths += static_cast<u64>(ahead[skill]) * (10'000 / (disruption ? machine.LoadingPercent[skill] : 100u));
            const u64 firstCarrier = machine.IntervalMs - std::min(lift.CarrierPhaseMs, machine.IntervalMs - 1);
            const u64 milliseconds = firstCarrier + seatHundredths * machine.IntervalMs / (100ull * machine.CarrierCapacity);
            return static_cast<u32>(std::min<u64>(milliseconds / 1'000, std::numeric_limits<u32>::max()));
        }

        // QueueWaitSeconds, with the machine at hand.
        u32 ShownWaitSeconds(const Lift& lift, const Machine& machine, bool disruption, const Status& status)
        {
            if (status.State == LiftState::Running)
                return ExpectedWaitSeconds(lift, lift.Queued, machine, disruption);
            // Closing for the wind, it serves nobody who still stands there.
            if (status.State != LiftState::Closing || status.Cause == StopCause::Wind || lift.QueueLength() == 0)
                return 0;
            // Nobody joins behind the last rider, so its wait is the longest.
            auto ahead = lift.Queued;
            --ahead[static_cast<u32>(lift.Queue.Last().Level)];
            return ExpectedWaitSeconds(lift, ahead, machine, disruption);
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* lifts = FindWritable(scene);
            auto& views = scene.GetGameState().Views;
            if (!lifts)
            {
                // The record is gone (removed in the inspector): so are its rows.
                if (!views.GetColumn<u64>(kView, "LiftId").empty() || !views.GetColumn<u32>(kPolicyView, "Staffing").empty())
                {
                    (void)views.BeginPublish(kView, 0);
                    (void)views.BeginPublish(kPolicyView, 0);
                }
                return;
            }
            const u64 now = Clock::Now(scene);
            const auto* site = Construction::Find(scene);
            const u64 construction = site ? site->Revision : 0;
            const auto content = Content::ForScene(scene);
            const OperatingPhase phase = PhaseAt(scene, now);
            // Everything a row reads: the lifts, the clock, the construction
            // lifecycle, the network and the content. An idle frame stops here.
            const u64 network = PisteNetwork::RevisionOf(scene);
            const u64 fingerprint = content ? content->GetFingerprint().Value : 0;
            if (lifts->PublishedRevision == lifts->Revision && lifts->PublishedNow == now && lifts->PublishedConstruction == construction &&
                lifts->PublishedNetwork == network && lifts->PublishedContent == fingerprint &&
                lifts->PublishedPhase == static_cast<u8>(phase) && views.GetVersion(kView) != 0)
                return;
            Reconcile(scene, *lifts, content.Raw());
            RefreshBuiltAt(scene, *lifts, construction);
            auto rows = views.BeginPublish(kView, static_cast<u32>(lifts->Operated.Num()));
            auto policy = views.BeginPublish(kPolicyView, 1);
            if (!rows.IsValid() || !policy.IsValid())
            {
                if (!std::exchange(lifts->ViewErrorReported, true))
                    OLO_ERROR("[Kestrel.Lifts] The active module does not declare the {} views; lifts cannot be shown.", kView);
                return;
            }
            const auto ids = rows.Column<u64>("LiftId");
            const auto types = rows.Column<u64>("TypeKey");
            const auto objects = rows.Column<u64>("ConstructionObject");
            const auto exists = rows.Column<u32>("Built");
            const auto built = rows.Column<u64>("BuiltAt");
            const auto kinds = rows.Column<u32>("Kind");
            const auto states = rows.Column<u32>("State");
            const auto causes = rows.Column<u32>("Cause");
            const auto rated = rows.Column<u32>("RatedPerHour");
            const auto actual = rows.Column<u32>("ActualPerHour");
            const auto queue = rows.Column<u32>("QueueLength");
            const auto beginners = rows.Column<u32>("QueueBeginners");
            const auto intermediates = rows.Column<u32>("QueueIntermediates");
            const auto wait = rows.Column<u32>("WaitSeconds");
            const auto onLine = rows.Column<u32>("OnLine");
            const auto length = rows.Column<u32>("LengthMetres");
            const auto rise = rows.Column<u32>("RiseMetres");
            const auto ride = rows.Column<u32>("RideSeconds");
            const auto boarded = rows.Column<u64>("BoardedToday");
            const auto turnedAway = rows.Column<u64>("TurnedAwayToday");
            const auto offered = rows.Column<u64>("SeatsOfferedToday");
            const auto missed = rows.Column<u64>("SeatsMissedToday");
            const auto averageWait = rows.Column<u32>("AverageWaitSecondsToday");
            const auto costToday = rows.Column<i64>("CostToday");
            const auto costPerHour = rows.Column<i64>("CostPerHour");
            u32 onDuty = 0;
            const auto staff = rows.Column<u32>("Staff");
            const auto power = rows.Column<u32>("PowerWatts");
            const auto guestsADay = rows.Column<u32>("GuestsADay");
            const auto wind = rows.Column<u32>("WindKmh");
            const auto shares = Economy::AbilityShares(content.Raw());
            for (i32 row = 0; row < lifts->Operated.Num(); ++row)
            {
                const Lift& lift = lifts->Operated[row];
                const auto& machine = MachineFor(content.Raw(), lift);
                const Status status = Evaluate(scene, *lifts, lift, machine, phase, now);
                staff[row] = lift.OperatorSlot != 0 ? 1u : 0u;
                if (status.State == LiftState::Running || status.State == LiftState::Closing)
                    onDuty += staff[row];
                ids[row] = lift.Id;
                types[row] = ContentRef::FromId(lift.Type.ToView()).Value;
                objects[row] = lift.ConstructionObject;
                const auto builtAt = BuiltAt(*lifts, lift.ConstructionObject);
                exists[row] = builtAt ? 1u : 0u;
                built[row] = builtAt.value_or(0);
                kinds[row] = machine && machine->Aerial ? 1u : 0u;
                states[row] = static_cast<u32>(status.State);
                causes[row] = static_cast<u32>(status.Cause);
                wind[row] = status.WindKmh;
                rated[row] = machine ? machine->RatedPerHour : 0;
                actual[row] = ActualPerHour(lift, now);
                queue[row] = lift.QueueLength();
                beginners[row] = lift.Queued[static_cast<u32>(Skill::Beginner)];
                intermediates[row] = lift.Queued[static_cast<u32>(Skill::Intermediate)];
                // A wait only while somebody boards.
                wait[row] = machine ? ShownWaitSeconds(lift, AtSpeed(*machine, lift.SpeedPercent), lifts->LoadingDisruption, status) : 0;
                onLine[row] = lift.OnLine();
                length[row] = lift.LengthMetres;
                rise[row] = lift.RiseMetres;
                ride[row] = machine ? RideSeconds(AtSpeed(*machine, lift.SpeedPercent), lift.LengthMetres) : 0;
                boarded[row] = lift.BoardedToday;
                turnedAway[row] = lift.TurnedAwayToday;
                offered[row] = lift.SeatsOfferedToday;
                missed[row] = lift.SeatsMissedToday;
                averageWait[row] = AverageWaitSecondsToday(lift);
                costToday[row] = lift.CostToday;
                costPerHour[row] = machine ? machine->EnergyPerHour + machine->MaintenancePerHour : 0;
                power[row] = machine ? machine->PowerWatts : 0;
                guestsADay[row] = machine ? Guests::GuestsADay(*machine, lift.LengthMetres, shares) : 0;
            }
            policy.Column<u32>("OperatorLimit")[0] = lifts->OperatorLimit;
            policy.Column<u32>("Hired")[0] = lifts->Roster.Hired;
            policy.Column<u32>("OnDuty")[0] = onDuty;
            policy.Column<i64>("HourlyWage")[0] = lifts->Roster.HourlyWage;
            policy.Column<i64>("UnpostedWages")[0] = lifts->UnpostedWages;
            policy.Column<u32>("Staffing")[0] = static_cast<u32>(lifts->Staffing);
            policy.Column<u32>("LoadingDisruption")[0] = lifts->LoadingDisruption ? 1u : 0u;
            policy.Column<i64>("UnpostedCost")[0] = lifts->UnpostedEnergy + lifts->UnpostedMaintenance;
            lifts->PublishedRevision = lifts->Revision;
            lifts->PublishedNow = now;
            lifts->PublishedConstruction = construction;
            lifts->PublishedNetwork = network;
            lifts->PublishedContent = fingerprint;
            lifts->PublishedPhase = static_cast<u8>(phase);
        }

        void DigestRiders(CanonicalHasher& hasher, const TArray<Rider>& riders, u32 head, bool line)
        {
            hasher.WriteU64(static_cast<u64>(riders.Num()) - head);
            for (u32 i = head; i < static_cast<u32>(riders.Num()); ++i)
            {
                const Rider& rider = riders[static_cast<i32>(i)];
                hasher.WriteU64(rider.Id);
                hasher.WriteU64(rider.Since);
                hasher.WriteU8(static_cast<u8>(rider.Level));
                if (line)
                    hasher.WriteU64(rider.Boarded);
            }
        }
    } // namespace

    std::string_view Describe(StopCause cause)
    {
        switch (cause)
        {
            case StopCause::None:
                return "Running.";
            case StopCause::NotInNetwork:
                return "Its line is not in the piste network.";
            case StopCause::NotBuilt:
                return "It has not been built.";
            case StopCause::UnderConstruction:
                return "Test it: it opens when the test is done."; // the lift's badge says closed
            case StopCause::TestRun:
                return Construction::Describe(Construction::Lifecycle::Yellow);
            case StopCause::TemporaryClosure:
                return "Closed for now.";
            case StopCause::NoOperators:
                return "It has no operator.";
            case StopCause::OutOfSeason:
                return "The ski season is closed.";
            case StopCause::AfterHours:
                return "Outside operating hours.";
            case StopCause::UnknownType:
                return "Its lift type is not in this world's content.";
            case StopCause::LineRebound:
                return "Its line belongs to another construction now.";
            case StopCause::Wind:
                return "Too much wind across its line.";
            case StopCause::Count:
                break;
        }
        return {};
    }

    std::string Describe(const Status& status, u32 closures)
    {
        if (status.State == LiftState::Closing)
            return status.Cause == StopCause::Wind ? "Too much wind: it stops when its last rider is up." : "Closing: it serves this queue, then stops.";
        if (status.Cause == StopCause::Wind && status.WindKmh > 0)
            return std::format("Gusts of {} km/h across the line.", status.WindKmh);
        if (status.State == LiftState::Running && status.WindKmh > 0)
            return std::format("Slower in gusts of {} km/h across the line.", status.WindKmh);
        if (status.Cause == StopCause::TemporaryClosure && closures != 0)
            return Construction::DescribeClosures(closures);
        return std::string(Describe(status.Cause));
    }

    std::optional<Machine> MachineOf(const ContentDefinition& type)
    {
        if (type.Type.ToView() != Content::kLiftType)
            return std::nullopt;
        const auto kind = type.GetString(kKind);
        const auto capacity = type.GetInteger(kCarrierCapacity);
        const auto speed = type.GetNumber(kRopeSpeed);
        const auto spacing = type.GetNumber(kCarrierSpacing);
        const auto rated = type.GetInteger(kRatedCapacity);
        const auto energy = type.GetInteger(kEnergyCost);
        const auto maintenance = type.GetInteger(kMaintenanceCost);
        const auto unload = type.GetInteger(kUnloadSeconds);
        const auto power = type.GetNumber(kPowerKilowatts);
        const auto windSlow = type.GetInteger(kWindSlow);
        const auto windStop = type.GetInteger(kWindStop);
        const auto slowPercent = type.GetInteger(kWindSlowPercent);
        if (!kind || !capacity || !speed || !spacing || !rated || !energy || !maintenance || !unload || !power || !std::isfinite(*speed) ||
            !std::isfinite(*spacing) || !std::isfinite(*power) || *speed <= 0.0 || *spacing <= 0.0 || *power <= 0.0 || *unload < 0 ||
            *unload > 120 || *capacity < 1 || *rated < 1 || *energy < 0 || *maintenance < 0 ||
            !windSlow || !windStop || !slowPercent || *windSlow < 1 || *windStop < *windSlow || *windStop > 1'000 || *slowPercent < kLeastSpeedPercent || *slowPercent > 100)
            return std::nullopt;
        Machine machine;
        machine.Aerial = *kind == "Aerial";
        machine.CarrierCapacity = static_cast<u32>(*capacity);
        // One rounding each, from the pinned definition: the machine is integers from here on.
        machine.RopeSpeedMm = static_cast<u32>(std::max<i64>(1, std::llround(*speed * 1'000.0)));
        machine.IntervalMs = static_cast<u32>(std::max<i64>(1, std::llround(*spacing / *speed * 1'000.0)));
        machine.RatedPerHour = static_cast<u32>(*rated);
        for (u32 skill = 0; skill < kSkillCount; ++skill)
        {
            const auto share = type.GetInteger(kLoading[skill]);
            if (!share || *share < 1 || *share > 100)
                return std::nullopt;
            machine.LoadingPercent[skill] = static_cast<u32>(*share);
        }
        machine.UnloadSeconds = static_cast<u32>(*unload);
        machine.PowerWatts = static_cast<u32>(std::llround(*power * 1'000.0));
        machine.EnergyPerHour = *energy;
        machine.MaintenancePerHour = *maintenance;
        machine.SlowWind = LiftWind::MillimetresPerSecond(static_cast<u32>(*windSlow));
        machine.StopWind = LiftWind::MillimetresPerSecond(static_cast<u32>(*windStop));
        machine.SlowPercent = static_cast<u32>(*slowPercent);
        return machine;
    }

    Machine AtSpeed(Machine machine, u32 percent)
    {
        if (percent >= 100 || percent == 0)
            return machine;
        machine.RopeSpeedMm = std::max(1u, static_cast<u32>(static_cast<u64>(machine.RopeSpeedMm) * percent / 100));
        machine.IntervalMs = static_cast<u32>(static_cast<u64>(machine.IntervalMs) * 100 / percent);
        machine.UnloadSeconds = (machine.UnloadSeconds * 100 + percent - 1) / percent;
        return machine;
    }

    u32 MachineCapacityPerHour(const Machine& machine)
    {
        return static_cast<u32>(static_cast<u64>(machine.CarrierCapacity) * kSecondsPerHour * 1'000 / machine.IntervalMs);
    }

    u32 RideSeconds(const Machine& machine, u32 lengthMetres)
    {
        const u64 millimetres = static_cast<u64>(lengthMetres) * 1'000;
        return static_cast<u32>((millimetres + machine.RopeSpeedMm - 1) / machine.RopeSpeedMm) + machine.UnloadSeconds;
    }

    u32 StandingCount(const Scene& scene)
    {
        const Component* lifts = Find(scene);
        const auto* site = Construction::Find(scene);
        return lifts ? static_cast<u32>(std::ranges::count_if(lifts->Operated, [site](const Lift& lift)
                                                              { return lift.ConstructionObject == 0 || (site && std::ranges::any_of(site->Records, [&lift](const auto& record)
                                                                                                                                    { return record.Id == lift.ConstructionObject && record.Present; })); }))
                     : 0u;
    }

    bool RunsOn(const Scene& scene, u64 constructionObject)
    {
        const Component* lifts = Find(scene);
        return lifts && std::ranges::any_of(lifts->Operated, [constructionObject](const Lift& lift)
                                            { return lift.ConstructionObject == constructionObject; });
    }

    const KestrelLiftsComponent* Find(const Scene& scene)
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

    KestrelLiftsComponent& Ensure(Scene& scene)
    {
        if (Component* existing = FindWritable(scene))
            return *existing;
        // On the world entity: a fixed id, the same in every run of the scene.
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    const Lift* FindLift(const KestrelLiftsComponent& lifts, u64 id)
    {
        const auto it = std::lower_bound(lifts.Operated.begin(), lifts.Operated.end(), id, [](const Lift& lift, u64 key)
                                         { return lift.Id < key; });
        return it != lifts.Operated.end() && it->Id == id ? &*it : nullptr;
    }

    Status StatusOf(const Scene& scene, const Lift& lift)
    {
        return StatusAt(scene, lift, Clock::Now(scene));
    }

    Status StatusAt(const Scene& scene, const Lift& lift, u64 at)
    {
        const Component* lifts = Find(scene);
        const auto content = Content::ForScene(scene);
        const Component empty;
        if (lifts)
            Reconcile(scene, *lifts, content.Raw());
        return Evaluate(scene, lifts ? *lifts : empty, lift, MachineFor(content.Raw(), lift), PhaseAt(scene, at), at);
    }

    std::optional<Lift> InWindFrom(const Scene& scene, const Lift& lift, const Status& status, u64 at)
    {
        if (!ServesQueue(status.State))
            return std::nullopt;
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        if (!machine)
            return std::nullopt;
        const u32 percent = status.WindKmh > 0 ? machine->SlowPercent : 100u;
        const bool stops = status.Cause == StopCause::Wind && lift.QueueLength() > 0;
        if (percent == lift.SpeedPercent && !stops)
            return std::nullopt;
        Lift ahead = lift;
        SetSpeed(ahead, *machine, percent, at);
        if (stops)
        {
            TArray<Handoff> nobody;
            TurnAway(nobody, ahead, at);
        }
        return ahead;
    }

    bool Release(Scene& scene, u64 liftId, u64 rider)
    {
        Component* lifts = FindWritable(scene);
        Lift* lift = lifts ? FindWritableLift(*lifts, liftId) : nullptr;
        if (!lift)
            return false;
        // Only the live part of each FIFO: entries below the head were consumed.
        for (u32 i = lift->QueueHead; i < static_cast<u32>(lift->Queue.Num()); ++i)
        {
            if (lift->Queue[static_cast<i32>(i)].Id != rider)
                continue;
            --lift->Queued[static_cast<u32>(lift->Queue[static_cast<i32>(i)].Level)];
            lift->Queue.RemoveAt(static_cast<i32>(i));
            if (i == lift->QueueHead)
                NewFront(*lift);
            ++lifts->Revision;
            return true;
        }
        for (u32 i = lift->LineHead; i < static_cast<u32>(lift->Line.Num()); ++i)
        {
            if (lift->Line[static_cast<i32>(i)].Id != rider)
                continue;
            lift->Line.RemoveAt(static_cast<i32>(i));
            ++lifts->Revision;
            return true;
        }
        return false;
    }

    void RunTo(Scene& scene, Component& lifts, const CalendarConfig& config, u64 at)
    {
        TickRun& tick = lifts.Tick;
        if (!tick.Open)
            return;
        at = std::min(at, tick.End);
        while (tick.At < at)
        {
            const u64 to = std::min(at, tick.PartEnd);
            if (tick.Serving > 0)
            {
                // Its channel is declared on the clock system by the guests' listener, which runs this.
                Reputation::Inputs* const waits = Reputation::FindInputs(scene);
                for (Lift& lift : lifts.Operated)
                {
                    if (!lift.Serving)
                        continue;
                    // Read from the content when the part began.
                    Dispatch(lifts, lift, AtSpeed(*lift.CachedMachine, lift.SpeedPercent), lifts.LoadingDisruption, tick.At, to, tick.PartEnd, waits);
                    Deliver(lifts.GuestHandoffs, lift, to);
                }
            }
            tick.At = to;
            if (to < tick.PartEnd)
                continue;
            ClosePart(lifts);
            if (to < tick.End)
                OpenPart(scene, lifts, Content::ForScene(scene).Raw(), config, to);
        }
    }

    void FinishTick(Scene& scene, const CalendarConfig& config)
    {
        Component* lifts = FindWritable(scene);
        if (!lifts || !lifts->Tick.Open)
            return;
        const auto finish = OloEngine::ScopedHeadlessProfiler::Zone("Lifts::FinishTick");
        RunTo(scene, *lifts, config, lifts->Tick.End);
        const TickRun tick = std::exchange(lifts->Tick, {});
        const CalendarDate date = Calendar::DateOf(tick.Start, config);
        lifts->UnpostedWages += tick.Wages;
        lifts->UnpostedEnergy += tick.Energy;
        lifts->UnpostedMaintenance += tick.Maintenance;
        PostExpenses(scene, *lifts, { date.Year, date.Month });
        ++lifts->Revision;
    }

    bool Join(Scene& scene, u64 liftId, u64 rider, Skill skill, std::string* outReason)
    {
        return JoinAt(scene, liftId, rider, skill, Clock::Now(scene), outReason);
    }

    bool JoinAt(Scene& scene, u64 liftId, u64 rider, Skill skill, u64 at, std::string* outReason)
    {
        Component* lifts = FindWritable(scene);
        Lift* lift = lifts ? FindWritableLift(*lifts, liftId) : nullptr;
        if (!lift || skill >= Skill::Count)
        {
            if (outReason)
                *outReason = lift ? "A rider's skill is beginner, intermediate or expert." : "There is no registered lift with that ID.";
            return false;
        }
        const auto content = Content::ForScene(scene);
        Reconcile(scene, *lifts, content.Raw());
        const Status status = Evaluate(scene, *lifts, *lift, MachineFor(content.Raw(), *lift), PhaseAt(scene, at), at);
        if (status.State != LiftState::Running)
        {
            if (outReason)
                *outReason = std::string(Describe(status.Cause));
            return false;
        }
        OLO_CORE_ASSERT(!lifts->Tick.Open || at == lifts->Tick.At, "A rider joins at the second the lifts have run to");
        if (!Enqueue(*lift, Rider{ rider, at, skill }))
        {
            ++lifts->Revision;
            // Turned away before it stood in it: no hand-off will tell the guests (#1860).
            if ((rider & kGuestRiderBit) != 0)
                Reputation::CountTurnedAway(Reputation::FindInputs(scene));
            if (outReason)
                *outReason = "The queue is full; the rider is turned away.";
            return false;
        }
        ++lifts->Revision;
        return true;
    }

    u32 ActualPerHour(const Lift& lift, u64 now)
    {
        const u64 minute = now / 60;
        u64 riders = 0;
        for (const MinuteCount& entry : lift.RecentMinutes)
        {
            if (entry.Minute + kMaxRecentMinutes >= minute)
                riders += entry.Riders;
        }
        return static_cast<u32>(std::min<u64>(riders, std::numeric_limits<u32>::max()));
    }

    u32 RatedPerHour(const Scene& scene, const Lift& lift)
    {
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        return machine ? machine->RatedPerHour : 0;
    }

    u32 WaitEstimateSeconds(const Scene& scene, const Lift& lift)
    {
        const Component* lifts = Find(scene);
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        return machine ? ExpectedWaitSeconds(lift, lift.Queued, AtSpeed(*machine, lift.SpeedPercent), !lifts || lifts->LoadingDisruption) : 0;
    }

    u32 QueueWaitSeconds(const Scene& scene, const Lift& lift, const Status& status)
    {
        const Component* lifts = Find(scene);
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        return machine ? ShownWaitSeconds(lift, AtSpeed(*machine, lift.SpeedPercent), !lifts || lifts->LoadingDisruption, status) : 0;
    }

    u32 QueueMissedPercent(const Scene& scene, const Lift& lift)
    {
        const Component* lifts = Find(scene);
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        if (!machine || (lifts && !lifts->LoadingDisruption))
            return 0;
        // In millionths of a seat: a share of 95 % is 5 % missed, not 4.
        constexpr u64 kSeat = 1'000'000;
        u64 seats = 0, riders = 0;
        for (u32 skill = 0; skill < kSkillCount; ++skill)
        {
            riders += lift.Queued[skill];
            seats += lift.Queued[skill] * (kSeat * 100 / machine->LoadingPercent[skill]);
        }
        return seats == 0 ? 0 : static_cast<u32>(((seats - riders * kSeat) * 100 + seats / 2) / seats);
    }

    u32 AverageWaitSecondsToday(const Lift& lift)
    {
        return lift.BoardedToday > 0 ? static_cast<u32>(std::min<u64>(lift.WaitSecondsToday / lift.BoardedToday, std::numeric_limits<u32>::max())) : 0;
    }

    std::optional<u32> RideSecondsOf(const Scene& scene, const Lift& lift)
    {
        const auto content = Content::ForScene(scene);
        const auto& machine = MachineFor(content.Raw(), lift);
        return machine ? std::optional<u32>(RideSeconds(AtSpeed(*machine, lift.SpeedPercent), lift.LengthMetres)) : std::nullopt;
    }

    GameCommandVerdict Validate(const Scene& scene, const RegisterLiftCommand& command)
    {
        std::string reason;
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return Verdict::Refuse(std::move(reason));
        const ContentDefinition* type = content->Find(command.Type);
        if (!type || type->Type.ToView() != Content::kLiftType || !MachineOf(*type))
            return Verdict::Refuse("This lift type is not in this world's content.");
        if (!Research::AreUnlocked(scene, *content, type->GetReferences(Research::kRequiresTechField), &reason))
            return Verdict::Refuse(std::move(reason));
        if (command.Segment == 0 || !InNetwork(scene, command.Segment))
            return Verdict::Refuse("The lift needs its line in the piste network: register a lift segment between two lift stations first.");
        const u64 bound = PisteNetwork::Find(scene)->GetGraph().Segments.at(command.Segment).ConstructionObject;
        if (bound != 0 && bound != command.Construction)
            return Verdict::Refuse("The lift's line is bound to another construction object; register the lift with the object its line names.");
        // The lift follows the lifecycle of the lift-kind construction record that
        // builds it (#1990): red stops it, yellow test-runs it, green opens it.
        const auto construction = Construction::QueryAvailability(scene, command.Construction);
        if (!construction)
            return Verdict::Refuse("The lift needs the construction object whose lifecycle it follows.");
        if (construction->Kind != Construction::Kind::Lift)
            return Verdict::Refuse("The lift follows a lift-kind construction record; this construction object is not a lift.");
        if (command.LengthMetres == 0 || command.LengthMetres > kMaxLengthMetres || command.RiseMetres > command.LengthMetres)
            return Verdict::Refuse(std::format("A lift is 1 to {} m long and rises no more than its length.", kMaxLengthMetres));
        // The lift is the one its record paid for: the record's own lift type, and
        // the length and rise of the record's line on the ground, to the metre.
        const auto line = Construction::LineOf(scene, command.Construction);
        if (!line)
            return Verdict::Refuse("The lift's construction record has no line on readable ground.");
        if (line->Definition.ToView() != type->Id.ToView())
            return Verdict::Refuse("The lift type differs from the type its construction record was built and paid for.");
        const auto metres = [](f64 value)
        { return std::llround(std::abs(value)); };
        if (std::abs(static_cast<i64>(command.LengthMetres) - metres(line->Length)) > 1 ||
            std::abs(static_cast<i64>(command.RiseMetres) - metres(line->Rise)) > 1)
            return Verdict::Refuse(std::format("The lift's length and rise must match its construction record's line: {} m long, rising {} m.",
                                               metres(line->Length), metres(line->Rise)));
        const Component* lifts = Find(scene);
        if (lifts && FindLift(*lifts, command.Segment))
            return Verdict::Refuse("This lift segment is already registered as a lift.");
        if (RunsOn(scene, command.Construction))
            return Verdict::Refuse("Another lift already runs on this construction record: one record builds one lift.");
        if (lifts && lifts->Operated.Num() >= static_cast<i32>(kMaxLifts))
            return Verdict::Refuse(std::format("A world operates at most {} lifts.", kMaxLifts));
        return Verdict::Accept();
    }

    GameCommandVerdict Apply(Scene& scene, const RegisterLiftCommand& command)
    {
        // Revalidated at apply: a queued command meets the world as it is now.
        if (auto verdict = Validate(scene, command); !verdict.Accepted)
            return verdict;
        const auto content = Content::ForScene(scene);
        Component& lifts = Ensure(scene);
        Lift lift;
        lift.Id = command.Segment;
        lift.Type = content->Find(command.Type)->Id;
        lift.ConstructionObject = command.Construction;
        lift.LengthMetres = command.LengthMetres;
        lift.RiseMetres = command.RiseMetres;
        lift.RegisteredAt = Clock::Now(scene);
        const auto at = std::lower_bound(lifts.Operated.begin(), lifts.Operated.end(), lift.Id, [](const Lift& existing, u64 key)
                                         { return existing.Id < key; });
        lifts.Roster.Valid = false;
        lifts.Operated.Insert(std::move(lift), static_cast<i32>(at - lifts.Operated.begin()));
        ++lifts.Revision;
        return Verdict::Accept();
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        // A scene without the component digests as the default one: the world's
        // start gives it exactly that.
        const Component* found = Find(scene);
        const Component empty;
        const Component& lifts = found ? *found : empty;
        hasher.WriteU8(static_cast<u8>(lifts.Staffing));
        hasher.WriteBool(lifts.LoadingDisruption);
        hasher.WriteU64(lifts.NextTestRider);
        hasher.WriteI64(lifts.UnpostedEnergy);
        hasher.WriteI64(lifts.UnpostedMaintenance);
        hasher.WriteU32(lifts.OperatorLimit);
        hasher.WriteU64(lifts.WageRemainder);
        hasher.WriteI64(lifts.UnpostedWages);
        hasher.WriteU64(static_cast<u64>(lifts.Operated.Num()));
        for (const Lift& lift : lifts.Operated)
        {
            hasher.WriteU64(lift.Id);
            hasher.WriteString(lift.Type.ToView());
            hasher.WriteU64(lift.ConstructionObject);
            hasher.WriteU32(lift.LengthMetres);
            hasher.WriteU32(lift.RiseMetres);
            hasher.WriteU64(lift.RegisteredAt);
            hasher.WriteU32(lift.DemandPerHour);
            hasher.WriteU32(lift.BeginnerPercent);
            hasher.WriteU32(lift.IntermediatePercent);
            for (const u64 credit : lift.DemandCredit)
                hasher.WriteU64(credit);
            hasher.WriteU32(lift.SpeedPercent);
            hasher.WriteU32(lift.CarrierPhaseMs);
            hasher.WriteU32(lift.LoadCredit);
            hasher.WriteU64(lift.FrontOfferedMs);
            hasher.WriteU32(lift.FrontOfferedSeat);
            DigestRiders(hasher, lift.Queue, lift.QueueHead, false);
            DigestRiders(hasher, lift.Line, lift.LineHead, true);
            hasher.WriteU64(lift.EnergyRemainder);
            hasher.WriteU64(lift.MaintenanceRemainder);
            hasher.WriteU64(lift.BoardedToday);
            hasher.WriteU64(lift.DeliveredToday);
            hasher.WriteU64(lift.TurnedAwayToday);
            hasher.WriteU64(lift.SeatsOfferedToday);
            hasher.WriteU64(lift.SeatsMissedToday);
            hasher.WriteU64(lift.WaitSecondsToday);
            hasher.WriteI64(lift.CostToday);
            hasher.WriteU64(static_cast<u64>(lift.RecentMinutes.Num()));
            for (const MinuteCount& minute : lift.RecentMinutes)
            {
                hasher.WriteU64(minute.Minute);
                hasher.WriteU32(minute.Riders);
            }
        }
    }

    bool SettleExpenses(Scene& scene, i32 year, u32 month)
    {
        auto* lifts = FindWritable(scene);
        if (!lifts || !HasArrears(*lifts))
            return true;

        // A retry can succeed for just one account. Post clears each balance
        // separately so another retry never charges a successful one again.
        PostExpenses(scene, *lifts, { year, month });
        ++lifts->Revision;
        return !HasArrears(*lifts);
    }

    Clock::SceneListener ClockListener()
    {
        // The running costs it posts write the ledger's channel, which the
        // ledger's own listener already declares on the clock system.
        static constexpr std::array writes{ kStateChannel };
        return {
            .Name = "Lifts",
            .Writes = writes,
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes("Kestrel.LiftsView");
        registry.AddCommand<RegisterLiftCommand>(std::string(kRegisterCommand), &Validate, &Apply);
        registry.AddCommand<RemoveLiftCommand>(std::string(kRemoveCommand), &ValidateRemove, &ApplyRemove);
        registry.AddCommand<LoadingDisruptionCommand>(
            std::string(kSetLoadingDisruptionCommand), [](const Scene&, const LoadingDisruptionCommand& command)
            { return ValidateSwitch(command.Enabled, command.Reserved); },
            [](Scene& scene, const LoadingDisruptionCommand& command)
            {
                Component& lifts = Ensure(scene);
                lifts.LoadingDisruption = command.Enabled != 0;
                ++lifts.Revision;
            });
        registry.AddCommand<SetOperatorLimitCommand>(
            std::string(kSetOperatorLimitCommand), [](const Scene&, const SetOperatorLimitCommand& command)
            { return command.Limit <= kMaxLifts ? Verdict::Accept() : Verdict::Refuse("The operator limit exceeds the maximum lift count."); },
            [](Scene& scene, const SetOperatorLimitCommand& command)
            {
                Component& lifts = Ensure(scene);
                lifts.OperatorLimit = command.Limit;
                lifts.Roster.Valid = false;
                ++lifts.Revision;
            });
        registry.AddCommand<SatisfyStaffingCommand>(
            std::string(kSatisfyStaffingCommand), [](const Scene&, const SatisfyStaffingCommand& command)
            { return ValidateSwitch(command.Enabled, command.Reserved); },
            [](Scene& scene, const SatisfyStaffingCommand& command)
            {
                Component& lifts = Ensure(scene);
                lifts.Roster.Valid = false;
                lifts.Staffing = command.Enabled != 0 ? StaffingPolicy::FixtureSatisfied : StaffingPolicy::Required;
                ++lifts.Revision;
                if (command.Enabled != 0)
                    OLO_WARN("[Kestrel.Lifts] The test-only staffing fixture policy is on: lifts run without operators. "
                             "This bypass pays no wages and is never a game default.");
            });
        registry.AddCommand<SetDemandCommand>(std::string(kSetDemandCommand), &ValidateDemand, [](Scene& scene, const SetDemandCommand& command)
                                              {
                                                  if (!ValidateDemand(scene, command).Accepted)
                                                      return;
                                                  Component& lifts = *FindWritable(scene);
                                                  Lift& lift = *FindWritableLift(lifts, command.Lift);
                                                  lift.DemandPerHour = command.RidersPerHour;
                                                  lift.BeginnerPercent = command.BeginnerPercent;
                                                  lift.IntermediatePercent = command.IntermediatePercent;
                                                  ++lifts.Revision; });
        registry.AddStateView({ std::string(kView),
                                { { "LiftId", GameViewColumnType::U64 },
                                  { "TypeKey", GameViewColumnType::U64 },
                                  { "ConstructionObject", GameViewColumnType::U64 },
                                  { "Built", GameViewColumnType::U32 },
                                  { "BuiltAt", GameViewColumnType::U64 },
                                  { "Kind", GameViewColumnType::U32 },
                                  { "State", GameViewColumnType::U32 },
                                  { "Cause", GameViewColumnType::U32 },
                                  { "RatedPerHour", GameViewColumnType::U32 },
                                  { "ActualPerHour", GameViewColumnType::U32 },
                                  { "QueueLength", GameViewColumnType::U32 },
                                  { "QueueBeginners", GameViewColumnType::U32 },
                                  { "QueueIntermediates", GameViewColumnType::U32 },
                                  { "WaitSeconds", GameViewColumnType::U32 },
                                  { "OnLine", GameViewColumnType::U32 },
                                  { "LengthMetres", GameViewColumnType::U32 },
                                  { "RiseMetres", GameViewColumnType::U32 },
                                  { "RideSeconds", GameViewColumnType::U32 },
                                  { "BoardedToday", GameViewColumnType::U64 },
                                  { "TurnedAwayToday", GameViewColumnType::U64 },
                                  { "SeatsOfferedToday", GameViewColumnType::U64 },
                                  { "SeatsMissedToday", GameViewColumnType::U64 },
                                  { "AverageWaitSecondsToday", GameViewColumnType::U32 },
                                  { "CostToday", GameViewColumnType::I64 },
                                  { "CostPerHour", GameViewColumnType::I64 },
                                  { "Staff", GameViewColumnType::U32 },
                                  { "PowerWatts", GameViewColumnType::U32 },
                                  { "GuestsADay", GameViewColumnType::U32 },
                                  { "WindKmh", GameViewColumnType::U32 } } });
        registry.AddStateView({ std::string(kPolicyView),
                                { { "Staffing", GameViewColumnType::U32 },
                                  { "LoadingDisruption", GameViewColumnType::U32 },
                                  { "OperatorLimit", GameViewColumnType::U32 },
                                  { "Hired", GameViewColumnType::U32 },
                                  { "OnDuty", GameViewColumnType::U32 },
                                  { "HourlyWage", GameViewColumnType::I64 },
                                  { "UnpostedWages", GameViewColumnType::I64 },
                                  { "UnpostedCost", GameViewColumnType::I64 } } });
    }
} // namespace Kestrel::Lifts
