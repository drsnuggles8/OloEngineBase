#include "OloEnginePCH.h"

#include "Kestrel/Time/KestrelClock.h"

#include "OloEngine/Core/Log.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace Kestrel
{
    namespace
    {
        WallClockMicroseconds s_WallClockForTesting = nullptr;

        [[nodiscard]] u64 WallNow()
        {
            if (s_WallClockForTesting)
                return s_WallClockForTesting();
            return static_cast<u64>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        }

        [[nodiscard]] bool Before(const ClockEvent& a, const ClockEvent& b) noexcept
        {
            return a.Due != b.Due ? a.Due < b.Due : a.Sequence < b.Sequence;
        }

        [[nodiscard]] u64 SaturatingAdd(u64 a, u64 b) noexcept
        {
            return a > Clock::kNever - b ? Clock::kNever : a + b;
        }

        [[nodiscard]] u64 SaturatingMul(u64 a, u64 b) noexcept
        {
            return b != 0 && a > Clock::kNever / b ? Clock::kNever : a * b;
        }
    } // namespace

    // ── ClockEventQueue ─────────────────────────────────────────────────────

    void ClockEventQueue::Push(const ClockEvent& event)
    {
        m_Heap.push_back(event);
        sizet i = m_Heap.size() - 1;
        while (i > 0)
        {
            const sizet parent = (i - 1) / 2;
            if (!Before(m_Heap[i], m_Heap[parent]))
                break;
            std::swap(m_Heap[i], m_Heap[parent]);
            i = parent;
        }
    }

    ClockEvent ClockEventQueue::Pop()
    {
        OLO_CORE_ASSERT(!m_Heap.empty(), "Pop on an empty clock event queue");
        const ClockEvent top = m_Heap.front();
        m_Heap.front() = m_Heap.back();
        m_Heap.pop_back();
        const sizet count = m_Heap.size();
        sizet i = 0;
        for (;;)
        {
            const sizet left = 2 * i + 1;
            const sizet right = left + 1;
            sizet smallest = i;
            if (left < count && Before(m_Heap[left], m_Heap[smallest]))
                smallest = left;
            if (right < count && Before(m_Heap[right], m_Heap[smallest]))
                smallest = right;
            if (smallest == i)
                break;
            std::swap(m_Heap[i], m_Heap[smallest]);
            i = smallest;
        }
        return top;
    }

    bool ClockEventQueue::Assign(std::vector<ClockEvent> heap)
    {
        for (sizet i = 1; i < heap.size(); ++i)
        {
            if (Before(heap[i], heap[(i - 1) / 2]))
                return false;
        }
        m_Heap = std::move(heap);
        return true;
    }

    // ── ClockListener defaults: no per-tick work, no handlers ───────────────

    bool ClockListener::TryCloseMonth(u64)
    {
        return true;
    }

    u64 ClockListener::NextElementaryTick(const ClockState&, u64) const
    {
        return Clock::kNever;
    }

    void ClockListener::OnTick(ClockState&, u64, u32) {}

    void ClockListener::OnEvent(ClockState&, const ClockEvent&) {}

    // ── Names ───────────────────────────────────────────────────────────────

    const char* ClockEventClassName(ClockEventClass eventClass) noexcept
    {
        switch (eventClass)
        {
            case ClockEventClass::Year:
                return "Year";
            case ClockEventClass::Season:
                return "Season";
            case ClockEventClass::Month:
                return "Month";
            case ClockEventClass::Day:
                return "Day";
            case ClockEventClass::SkiSeasonClose:
                return "SkiSeasonClose";
            case ClockEventClass::SkiSeasonOpen:
                return "SkiSeasonOpen";
            case ClockEventClass::LiftsOpen:
                return "LiftsOpen";
            case ClockEventClass::LiftsClose:
                return "LiftsClose";
            case ClockEventClass::Scheduled:
                return "Scheduled";
            case ClockEventClass::Alert:
                return "Alert";
            case ClockEventClass::MonthEnd:
                return "MonthEnd";
            case ClockEventClass::Count:
                break;
        }
        return "?";
    }

    const char* AdvanceStopName(AdvanceStop stop) noexcept
    {
        switch (stop)
        {
            case AdvanceStop::TicksSpent:
                return "TicksSpent";
            case AdvanceStop::Target:
                return "Target";
            case AdvanceStop::Event:
                return "Event";
            case AdvanceStop::InstantLimit:
                return "InstantLimit";
            case AdvanceStop::WallBudget:
                return "WallBudget";
            case AdvanceStop::MonthCloseFailed:
                return "MonthCloseFailed";
        }
        return "?";
    }

    void SetWallClockForTesting(WallClockMicroseconds clock)
    {
        s_WallClockForTesting = clock;
    }

    namespace Clock
    {
        u64 Schedule(ClockState& state, u64 due, ClockEventClass eventClass, u32 kind, u64 payload)
        {
            if (eventClass != ClockEventClass::Scheduled && eventClass != ClockEventClass::Alert)
            {
                OLO_CORE_ERROR("[Kestrel] Refused to queue a {} event: calendar events come from the calendar, only Scheduled and "
                               "Alert events are queued",
                               ClockEventClassName(eventClass));
                return 0;
            }
            // A due second already past would be delivered after events due later
            // that went before it: held to now, and said, since it is a caller's bug.
            if (due < state.Now)
            {
                OLO_CORE_ERROR("[Kestrel] A {} event (kind {}) was queued for simulated second {}, already past (the clock is at {}); "
                               "it is delivered now",
                               ClockEventClassName(eventClass), kind, due, state.Now);
                due = state.Now;
            }
            ClockEvent event;
            event.Due = due;
            event.Sequence = state.NextSequence++;
            event.Payload = payload;
            event.Kind = kind;
            event.Class = eventClass;
            state.Queue.Push(event);
            return event.Sequence;
        }

        u64 RaiseAlert(ClockState& state, u32 code, u64 payload)
        {
            return Schedule(state, state.Now, ClockEventClass::Alert, code, payload);
        }

        Boundary NextCalendarBoundary(u64 after, const CalendarConfig& config) noexcept
        {
            const u64 dayStart = after - after % kSecondsPerDay;
            const CalendarDate today = Calendar::DateOf(after, config);
            // Within today: the lifts open and close on ski-season days. Both lie
            // strictly inside the day (ValidateCalendarConfig), never on midnight.
            if (Calendar::IsSkiSeasonDay(today.Month, today.Day, config))
            {
                if (today.SecondOfDay < config.LiftsOpenSecond)
                    return { dayStart + config.LiftsOpenSecond, ClockEventBit(ClockEventClass::LiftsOpen) };
                if (today.SecondOfDay < config.LiftsCloseSecond)
                    return { dayStart + config.LiftsCloseSecond, ClockEventBit(ClockEventClass::LiftsClose) };
            }

            // Otherwise the next midnight, and everything that starts on it.
            const u64 midnight = dayStart + kSecondsPerDay;
            const CalendarDate next = Calendar::DateOf(midnight, config);
            u32 classes = ClockEventBit(ClockEventClass::Day);
            if (next.Day == 1)
            {
                classes |= ClockEventBit(ClockEventClass::MonthEnd) | ClockEventBit(ClockEventClass::Month);
                if (next.Month % 3 == 0)
                    classes |= ClockEventBit(ClockEventClass::Season);
                if (next.Month == 1)
                    classes |= ClockEventBit(ClockEventClass::Year);
            }
            const bool wasSeason = Calendar::IsSkiSeasonDay(today.Month, today.Day, config);
            const bool isSeason = Calendar::IsSkiSeasonDay(next.Month, next.Day, config);
            if (isSeason && !wasSeason)
                classes |= ClockEventBit(ClockEventClass::SkiSeasonOpen);
            if (wasSeason && !isSeason)
                classes |= ClockEventBit(ClockEventClass::SkiSeasonClose);
            return { midnight, classes };
        }

        u64 PendingMonthEnd(const ClockState& state, const CalendarConfig& config) noexcept
        {
            if (!state.StartDelivered || state.CalendarCursor / kSecondsPerDay >= state.Now / kSecondsPerDay ||
                !IsCalendarConfigUsable(config))
                return kNever;
            const Boundary pending = NextCalendarBoundary(state.CalendarCursor, config);
            return pending.Time <= state.Now && (pending.Classes & ClockEventBit(ClockEventClass::MonthEnd)) != 0
                       ? pending.Time
                       : kNever;
        }

        u64 LastInstant(const CalendarConfig& config) noexcept
        {
            const u64 last = kNever - kSecondsPerDay;
            return last - last % config.TickSeconds;
        }

        Boundary StartBoundary(const CalendarConfig& config) noexcept
        {
            const CalendarDate start = Calendar::DateOf(0, config);
            u32 classes = ClockEventBit(ClockEventClass::Day);
            if (start.Day == 1)
            {
                classes |= ClockEventBit(ClockEventClass::Month);
                if (start.Month % 3 == 0)
                    classes |= ClockEventBit(ClockEventClass::Season);
                if (start.Month == 1)
                    classes |= ClockEventBit(ClockEventClass::Year);
            }
            if (Calendar::IsSkiSeasonDay(start.Month, start.Day, config))
                classes |= ClockEventBit(ClockEventClass::SkiSeasonOpen);
            return { 0, classes };
        }

        namespace
        {
            // One Advance call's bookkeeping.
            struct Run
            {
                ClockState& State;
                const CalendarConfig& Config;
                const AdvanceRequest& Request;
                ClockListener* Listener;
                AdvanceResult Result;
                bool StopRequested = false;
                Boundary NextBoundary;
                u64 Cap = kMaxEventsPerInstant;

                void DeliverBoundary(const Boundary& boundary)
                {
                    // Finish the old month before any opening event. Event IDs
                    // stay stable for authored masks and the script view.
                    constexpr std::array order{
                        ClockEventClass::MonthEnd, ClockEventClass::Year, ClockEventClass::Season, ClockEventClass::Month,
                        ClockEventClass::Day, ClockEventClass::SkiSeasonClose, ClockEventClass::SkiSeasonOpen,
                        ClockEventClass::LiftsOpen, ClockEventClass::LiftsClose
                    };
                    for (const ClockEventClass eventClass : order)
                    {
                        if ((boundary.Classes & ClockEventBit(eventClass)) == 0)
                            continue;
                        ClockEvent event;
                        event.Due = boundary.Time;
                        event.Class = eventClass;
                        Deliver(event);
                    }
                }

                void Deliver(const ClockEvent& event)
                {
                    if (++State.DeliveredAtNow == Cap)
                    {
                        OLO_CORE_ERROR("[Kestrel] {} events were delivered at simulated second {}: a handler keeps scheduling events "
                                       "for the current instant. The rest wait for the next instant.",
                                       Cap, State.Now);
                    }
                    ++State.Delivered[static_cast<sizet>(event.Class)];
                    ++Result.EventsDelivered;
                    if (Listener)
                        Listener->OnEvent(State, event);
                    if (!StopRequested && (Request.StopMask & ClockEventBit(event.Class)) != 0)
                    {
                        StopRequested = true;
                        Result.StopEvent = event;
                    }
                }

                // Delivers everything due at or before State.Now, in canonical order:
                // by due time; at one due time calendar events first (in class order),
                // then queued events by sequence. Handlers may queue more for now.
                void Drain()
                {
                    if (!State.StartDelivered)
                    {
                        State.StartDelivered = true;
                        DeliverBoundary(StartBoundary(Config));
                    }
                    for (;;)
                    {
                        if (State.DeliveredAtNow >= Cap)
                            return; // logged by the delivery that reached the cap
                        const ClockEvent* queued = State.Queue.Top();
                        const bool calendarDue = NextBoundary.Time <= State.Now;
                        if (calendarDue && (!queued || NextBoundary.Time <= queued->Due))
                        {
                            const Boundary boundary = NextBoundary;
                            if (Listener && (boundary.Classes & ClockEventBit(ClockEventClass::MonthEnd)) != 0 &&
                                !Listener->TryCloseMonth(boundary.Time))
                            {
                                Result.Stop = AdvanceStop::MonthCloseFailed;
                                return;
                            }
                            State.CalendarCursor = boundary.Time;
                            NextBoundary = NextCalendarBoundary(boundary.Time, Config);
                            DeliverBoundary(boundary);
                            continue;
                        }
                        if (queued && queued->Due <= State.Now)
                        {
                            Deliver(State.Queue.Pop());
                            continue;
                        }
                        return;
                    }
                }
            };
        } // namespace

        AdvanceResult Advance(ClockState& state, const CalendarConfig& config, const AdvanceRequest& request, ClockListener* listener)
        {
            OLO_CORE_ASSERT(IsCalendarConfigUsable(config) && state.Now % config.TickSeconds == 0, "Clock::Advance with an unusable calendar or off its grid");
            const u64 tick = config.TickSeconds;
            const u64 wallStart = WallNow();

            Run run{ state, config, request, listener, {}, false, NextCalendarBoundary(state.CalendarCursor, config), std::min(request.MaxEventsPerInstant, kMaxEventsPerInstant) };

            // Never past the last instant the clock can hold, so a step can never wrap.
            const u64 limit = std::min(SaturatingAdd(state.Now, SaturatingMul(request.MaxTicks, tick)), LastInstant(config));
            const u64 target = request.Target == AdvanceRequest::kUnlimited ? Clock::kNever : Calendar::CeilToTick(request.Target, config);

            // Whatever came due at Now since the last call (an alert raised by a
            // command, an event queued for the current instant) is part of Now.
            run.Drain();

            for (;;)
            {
                if (run.Result.Stop == AdvanceStop::MonthCloseFailed)
                    break;
                if (run.StopRequested)
                {
                    run.Result.Stop = AdvanceStop::Event;
                    break;
                }
                if (state.Now >= target)
                {
                    run.Result.Stop = AdvanceStop::Target;
                    break;
                }
                if (state.Now >= limit)
                {
                    run.Result.Stop = AdvanceStop::TicksSpent;
                    break;
                }
                if (run.Result.Instants >= request.MaxInstants)
                {
                    run.Result.Stop = AdvanceStop::InstantLimit;
                    break;
                }
                // Before every instant but the first: an instant is atomic, one heavy
                // instant may use the whole budget, and the first is always run so
                // even a tiny budget makes progress. (A clock read costs tens of
                // nanoseconds; an instant with work costs far more.)
                if (request.WallBudgetMicroseconds != 0 && run.Result.Instants != 0)
                {
                    if (WallNow() - wallStart >= request.WallBudgetMicroseconds)
                    {
                        run.Result.Stop = AdvanceStop::WallBudget;
                        break;
                    }
                }

                const u64 now = state.Now;
                // Held to the grid and to the future, whatever the listener answers.
                const u64 workAt = listener ? std::max(now, Calendar::CeilToTick(listener->NextElementaryTick(state, now), config)) : kNever;
                const bool tickRuns = workAt == now;

                // The next instant: one tick on, or, when this tick needs no work and
                // the reference is not asked for, the first instant something happens.
                u64 next = now + tick;
                if (!tickRuns && !request.ElementaryTicks)
                {
                    u64 horizon = std::min({ target, limit, workAt, Calendar::CeilToTick(run.NextBoundary.Time, config) });
                    if (const ClockEvent* queued = state.Queue.Top())
                        horizon = std::min(horizon, Calendar::CeilToTick(std::max(queued->Due, now + 1), config));
                    next = std::max(next, horizon);
                }

                state.Accrued += Calendar::PhaseSecondsBetween(now, next, config);
                if (tickRuns)
                {
                    listener->OnTick(state, now, config.TickSeconds);
                    ++run.Result.ElementaryRuns;
                }
                state.Now = next;
                state.DeliveredAtNow = 0;
                run.Result.Ticks += (next - now) / tick;
                ++run.Result.Instants;
                run.Drain();
            }
            return run.Result;
        }
    } // namespace Clock
} // namespace Kestrel
