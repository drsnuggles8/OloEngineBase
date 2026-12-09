// KESTREL's simulation clock without a scene (issue #1842): the event queue, and
// Clock::Advance's promise that how far one call goes never changes what happens
// at an instant. Event-driven advance is checked against the step-by-step
// reference, and chunked advance (what a speed or a saturated budget does) against
// one long advance, by comparing the whole state at matched instants. The world
// under test draws random numbers in its per-tick work and its event handlers, and
// its agents reschedule themselves, so any difference in order or timing shows.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelRng.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClock.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <tuple>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        constexpr u32 kAgentKind = 1; // an agent that wakes and reschedules itself
        constexpr u32 kAlarmKind = 9; // raises alert kAlarmCode when delivered
        constexpr u32 kAlarmCode = 42;

        // The game-side state a listener changes: everything that must come out the
        // same at a matched instant.
        struct World
        {
            KestrelRng Rng = KestrelRng::FromSeed(0x1842, 7);
            u64 Sum = 0;
            u64 TickRuns = 0;
            std::vector<std::tuple<u64, u8, u32, u64>> Log; // (delivered at, class, kind, due)

            [[nodiscard]] bool operator==(const World&) const = default;
        };

        // Per-tick work while the lifts are open (skiers move then), agents that wake
        // at random intervals, and an alarm that raises an alert mid-instant.
        class TestListener final : public ClockListener
        {
          public:
            TestListener(World& world, const CalendarConfig& config, bool tickWork)
                : m_World(world), m_Config(config), m_TickWork(tickWork)
            {
            }

            [[nodiscard]] u64 NextElementaryTick(const ClockState&, u64 from) const override
            {
                if (!m_TickWork)
                    return Clock::kNever;
                // The answer for m_CacheFrom holds for every instant up to it: no
                // lift hour lies between. Without it the step-by-step reference
                // would scan the whole off-season at each of its 350 000 instants.
                if (from >= m_CacheFrom && from < m_CacheResult)
                    return m_CacheResult;
                if (Calendar::PhaseAt(from, m_Config) == OperatingPhase::LiftsOpen)
                    return from;
                Clock::Boundary b = Clock::NextCalendarBoundary(from, m_Config);
                while ((b.Classes & ClockEventBit(ClockEventClass::LiftsOpen)) == 0)
                    b = Clock::NextCalendarBoundary(b.Time, m_Config);
                m_CacheFrom = from;
                m_CacheResult = b.Time;
                return b.Time;
            }

            void OnTick(ClockState& state, u64 tickStart, u32) override
            {
                EXPECT_EQ(state.Now, tickStart);
                ++m_World.TickRuns;
                m_World.Sum += m_World.Rng.UniformU32(7) + tickStart % 13;
            }

            void OnEvent(ClockState& state, const ClockEvent& event) override
            {
                m_World.Log.emplace_back(state.Now, static_cast<u8>(event.Class), event.Kind, event.Due);
                m_World.Sum = m_World.Sum * 31 + state.Now + event.Kind;
                if (event.Class == ClockEventClass::Scheduled && event.Kind == kAgentKind)
                {
                    const u64 delay = 60ull * (1 + m_World.Rng.UniformU32(45)) + m_World.Rng.UniformU32(60);
                    (void)Clock::Schedule(state, state.Now + delay, ClockEventClass::Scheduled, kAgentKind, event.Payload);
                }
                if (event.Class == ClockEventClass::Scheduled && event.Kind == kAlarmKind)
                    (void)Clock::RaiseAlert(state, kAlarmCode, event.Payload);
            }

          private:
            World& m_World;
            const CalendarConfig& m_Config;
            bool m_TickWork;
            mutable u64 m_CacheFrom = 0;
            mutable u64 m_CacheResult = 0;
        };

        struct Sim
        {
            CalendarConfig Config;
            ClockState State;
            World Game;
            TestListener Listener;

            explicit Sim(const CalendarConfig& config, bool tickWork = true, u32 agents = 6)
                : Config(config), Listener(Game, Config, tickWork)
            {
                for (u32 i = 0; i < agents; ++i)
                    (void)Clock::Schedule(State, 37ull * i + 5, ClockEventClass::Scheduled, kAgentKind, i);
                // Scheduled events off the grid, at the same second, and far out.
                (void)Clock::Schedule(State, 3 * kSecondsPerDay + 1'234, ClockEventClass::Scheduled, 5, 1);
                (void)Clock::Schedule(State, 3 * kSecondsPerDay + 1'234, ClockEventClass::Scheduled, 6, 2);
                (void)Clock::Schedule(State, 200 * kSecondsPerDay + 7, ClockEventClass::Scheduled, 7, 3);
                // The world's first instant, as the first engine step delivers it.
                AdvanceRequest start;
                start.Target = 0;
                (void)Clock::Advance(State, Config, start, &Listener);
            }

            AdvanceResult To(u64 target, AdvanceRequest request = {})
            {
                request.Target = target;
                return Clock::Advance(State, Config, request, &Listener);
            }
        };

        // Matched instants across a year: month starts, mid-day, mid-night, the season
        // edges, and instants off the grid (an advance stops at the next grid instant).
        std::vector<u64> MatchedInstants(const CalendarConfig& config)
        {
            std::vector<u64> instants;
            for (u32 month = 1; month <= 12; ++month)
            {
                instants.push_back(Calendar::SecondsOf(1950, month, 1, 0, config));
                instants.push_back(Calendar::SecondsOf(1950, month, 9, 11 * 3600 + 17, config));
                instants.push_back(Calendar::SecondsOf(1950, month, 20, 22 * 3600, config));
            }
            instants.push_back(Calendar::SecondsOf(1950, 12, 15, 30, config));
            instants.push_back(Calendar::SecondsOf(1951, 1, 1, 0, config));
            std::ranges::sort(instants);
            instants.erase(instants.begin()); // 0: nothing has happened yet
            return instants;
        }
    } // namespace

    TEST(KestrelClockQueue, EventsComeOutByDueTimeThenSequenceAndTheLayoutIsCanonical)
    {
        ClockState state;
        const std::vector<u64> dues = { 50, 10, 30, 10, 70, 30, 10, 0, 90 };
        for (const u64 due : dues)
            (void)Clock::Schedule(state, due, ClockEventClass::Scheduled, static_cast<u32>(due));
        ClockState copy = state;
        EXPECT_EQ(copy, state) << "the heap array is the state; the same pushes give the same array";

        u64 lastDue = 0;
        u64 lastSequence = 0;
        while (!state.Queue.Empty())
        {
            const ClockEvent event = state.Queue.Pop();
            ASSERT_TRUE(event.Due > lastDue || (event.Due == lastDue && event.Sequence > lastSequence));
            lastDue = event.Due;
            lastSequence = event.Sequence;
        }

        std::vector<ClockEvent> notAHeap = copy.Queue.Events();
        std::swap(notAHeap.front(), notAHeap.back());
        EXPECT_FALSE(copy.Queue.Assign(notAHeap));
        EXPECT_EQ(copy.Queue.Size(), dues.size()) << "a refused array leaves the queue as it was";
        EXPECT_TRUE(copy.Queue.Assign(copy.Queue.Events()));

        EXPECT_EQ(Clock::Schedule(state, 5, ClockEventClass::Month, 0), 0u) << "calendar events are not queued";
        EXPECT_TRUE(state.Queue.Empty());

        // A due second already past is held to now, so delivery stays in due order.
        state.Now = 600;
        ASSERT_NE(Clock::Schedule(state, 100, ClockEventClass::Scheduled, 1), 0u);
        ASSERT_NE(state.Queue.Top(), nullptr);
        EXPECT_EQ(state.Queue.Top()->Due, 600u);
    }

    // AUD-02 / T-04: advance processes every intervening consequence, and the
    // event-driven jump agrees with the reference that visits every tick.
    TEST(KestrelClock, EventDrivenAdvanceMatchesTheStepByStepReferenceAtMatchedInstants)
    {
        const CalendarConfig config;
        Sim reference(config);
        Sim eventDriven(config);
        AdvanceRequest elementary;
        elementary.ElementaryTicks = true;
        u64 referenceInstants = 0;
        u64 drivenInstants = 0;
        for (const u64 instant : MatchedInstants(config))
        {
            const AdvanceResult a = reference.To(instant, elementary);
            const AdvanceResult b = eventDriven.To(instant);
            ASSERT_EQ(a.Stop, AdvanceStop::Target);
            ASSERT_EQ(b.Stop, AdvanceStop::Target);
            ASSERT_EQ(reference.State.Now, Calendar::CeilToTick(instant, config));
            ASSERT_EQ(eventDriven.State, reference.State) << "clock state at " << instant;
            ASSERT_EQ(eventDriven.Game, reference.Game) << "world state at " << instant;
            referenceInstants += a.Instants;
            drivenInstants += b.Instants;
        }
        // A year of 60 s ticks is 525 600 instants step by step. The event-driven
        // run visits only the lift hours, the boundaries and the agents' wakes.
        EXPECT_EQ(referenceInstants, 365u * 1440u);
        EXPECT_LT(drivenInstants, referenceInstants / 2) << "the event-driven run must actually jump";
        EXPECT_GT(reference.Game.TickRuns, 0u);
        EXPECT_EQ(reference.Game.TickRuns, eventDriven.Game.TickRuns);

        // Every phase of the year was accrued: 121 ski-season days of 8 lift hours.
        const PhaseSeconds& accrued = reference.State.Accrued;
        EXPECT_EQ(accrued.Total(), 365u * kSecondsPerDay);
        EXPECT_EQ(accrued.LiftsOpen, 121u * 8u * 3600u);
        EXPECT_EQ(accrued.OffSeason, (365u - 121u) * kSecondsPerDay);
        EXPECT_EQ(reference.State.Delivered[static_cast<sizet>(ClockEventClass::Day)], 366u) << "the start day and 365 midnights";
        EXPECT_EQ(reference.State.Delivered[static_cast<sizet>(ClockEventClass::MonthEnd)], 12u) << "no closing event at world start";
        EXPECT_EQ(reference.State.Delivered[static_cast<sizet>(ClockEventClass::SkiSeasonOpen)], 2u) << "the world starts in season, and it opens again on December 15";
        EXPECT_EQ(reference.State.Delivered[static_cast<sizet>(ClockEventClass::LiftsClose)], 121u) << "every night";
    }

    // With nothing needing ticks the whole year is a few thousand jumps; a coarse
    // grid and no tick work still agree with the reference.
    TEST(KestrelClock, EventDrivenAdvanceWithoutTickWorkMatchesOnACoarseGrid)
    {
        CalendarConfig config;
        config.TickSeconds = 900;
        config.LiftsOpenSecond = 8 * 3600 + 20 * 60; // off the 15-minute grid: delivered at 08:30
        Sim reference(config, false);
        Sim eventDriven(config, false);
        AdvanceRequest elementary;
        elementary.ElementaryTicks = true;
        for (const u64 instant : MatchedInstants(config))
        {
            (void)reference.To(instant, elementary);
            (void)eventDriven.To(instant);
            ASSERT_EQ(eventDriven.State, reference.State) << instant;
            ASSERT_EQ(eventDriven.Game, reference.Game) << instant;
        }
        // Accruals are exact even though the lifts' opening is delivered late.
        EXPECT_EQ(reference.State.Accrued.LiftsOpen, 121u * (8u * 3600u + 10u * 60u));
        for (const auto& [at, eventClass, kind, due] : reference.Game.Log)
        {
            ASSERT_GE(at, due);
            ASSERT_LT(at - due, config.TickSeconds) << "delivered at the first instant at or after it was due";
            ASSERT_EQ(at % config.TickSeconds, 0u);
        }
    }

    // What a speed, a frame's real time or a saturated budget does to one call
    // (how far it gets) never changes the outcome at an instant.
    TEST(KestrelClock, ChunkingTheAdvanceNeverChangesTheOutcome)
    {
        const CalendarConfig config;
        const u64 end = Calendar::SecondsOf(1950, 3, 1, 0, config);
        Sim whole(config);
        (void)whole.To(end);

        struct Chunking
        {
            const char* Name;
            u64 MaxTicks;
            u32 MaxInstants;
        };
        for (const Chunking chunking : { Chunking{ "one tick per call", 1, ~0u }, Chunking{ "7 ticks", 7, ~0u },
                                         Chunking{ "speed 5 at 60 Hz", 6, ~0u }, Chunking{ "3 instants per call", ~0ull, 3 },
                                         Chunking{ "1 instant per call", ~0ull, 1 } })
        {
            Sim chunked(config);
            AdvanceRequest request;
            request.MaxTicks = chunking.MaxTicks;
            request.MaxInstants = chunking.MaxInstants;
            u64 calls = 0;
            while (chunked.State.Now < end)
            {
                (void)chunked.To(end, request);
                ASSERT_LT(++calls, 10'000'000u) << chunking.Name << ": no progress";
            }
            EXPECT_EQ(chunked.State, whole.State) << chunking.Name;
            EXPECT_EQ(chunked.Game, whole.Game) << chunking.Name;
        }
    }

    TEST(KestrelClock, AnAdvanceStopsAtItsTargetOnTheGrid)
    {
        CalendarConfig config;
        config.TickSeconds = 300;
        Sim run(config, false, 0);
        const AdvanceResult result = run.To(10'001);
        EXPECT_EQ(result.Stop, AdvanceStop::Target);
        EXPECT_EQ(run.State.Now, 10'200u) << "the first grid instant at or after the target";
        EXPECT_EQ(run.To(10'200).Ticks, 0u) << "a target already reached does not move the clock";
    }

    // T-04: event-based advance with configurable stop conditions. The stop comes
    // after the whole instant is delivered, so stopping and resuming is the same as
    // never stopping.
    TEST(KestrelClock, AStopConditionStopsAfterItsInstantAndResumingChangesNothing)
    {
        const CalendarConfig config;
        Sim uninterrupted(config);
        Sim stopping(config);
        const u64 alarmDue = Calendar::SecondsOf(1950, 2, 3, 9 * 3600 + 15, config);
        (void)Clock::Schedule(uninterrupted.State, alarmDue, ClockEventClass::Scheduled, kAlarmKind, 77);
        (void)Clock::Schedule(stopping.State, alarmDue, ClockEventClass::Scheduled, kAlarmKind, 77);
        const u64 february = Calendar::SecondsOf(1950, 2, 1, 0, config);
        (void)Clock::Schedule(uninterrupted.State, february, ClockEventClass::Scheduled, 11, 0);
        (void)Clock::Schedule(stopping.State, february, ClockEventClass::Scheduled, 11, 0);
        const u64 end = Calendar::SecondsOf(1950, 6, 1, 0, config);
        (void)uninterrupted.To(end);

        AdvanceRequest request;
        // 1. An event class: the first month boundary. The day boundary at the same
        //    instant is delivered too: the instant is complete when the clock stops.
        request.StopMask = ClockEventBit(ClockEventClass::Month);
        AdvanceResult result = stopping.To(end, request);
        ASSERT_EQ(result.Stop, AdvanceStop::Event);
        EXPECT_EQ(result.StopEvent.Class, ClockEventClass::Month);
        EXPECT_EQ(stopping.State.Now, Calendar::SecondsOf(1950, 2, 1, 0, config));
        EXPECT_EQ(stopping.State.Delivered[static_cast<sizet>(ClockEventClass::Day)], 32u) << "January 1 to February 1";
        // At one due second the calendar's events come first, in class order, then
        // queued ones: kind 11 was queued for February 1 at 00:00.
        {
            std::vector<u8> atMidnight;
            // Only what was due exactly at midnight (an agent due at 23:59:xx is
            // delivered here too, but first, by its earlier due second).
            for (const auto& [at, eventClass, kind, due] : stopping.Game.Log)
                if (at == stopping.State.Now && due == at && (eventClass != static_cast<u8>(ClockEventClass::Scheduled) || kind == 11))
                    atMidnight.push_back(eventClass);
            const std::vector<u8> expected = { static_cast<u8>(ClockEventClass::MonthEnd), static_cast<u8>(ClockEventClass::Month), static_cast<u8>(ClockEventClass::Day),
                                               static_cast<u8>(ClockEventClass::Scheduled) };
            EXPECT_EQ(atMidnight, expected);
        }

        // 2. An alert raised by a handler in the middle of an instant.
        request.StopMask = ClockEventBit(ClockEventClass::Alert);
        result = stopping.To(end, request);
        ASSERT_EQ(result.Stop, AdvanceStop::Event);
        EXPECT_EQ(result.StopEvent.Class, ClockEventClass::Alert);
        EXPECT_EQ(result.StopEvent.Kind, kAlarmCode);
        EXPECT_EQ(result.StopEvent.Payload, 77u);
        EXPECT_EQ(stopping.State.Now, Calendar::CeilToTick(alarmDue, config));

        // 3. The ski season's close, then the date.
        request.StopMask = ClockEventBit(ClockEventClass::SkiSeasonClose);
        result = stopping.To(end, request);
        ASSERT_EQ(result.Stop, AdvanceStop::Event);
        EXPECT_EQ(stopping.State.Now, Calendar::SecondsOf(1950, 4, 15, 0, config));
        result = stopping.To(end, request);
        EXPECT_EQ(result.Stop, AdvanceStop::Target);

        EXPECT_EQ(stopping.State, uninterrupted.State);
        EXPECT_EQ(stopping.Game, uninterrupted.Game);
    }

    // Saturation: the instant budget stops a call short, never skips an instant.
    TEST(KestrelClock, ASaturatedBudgetDeliversEveryEventLater)
    {
        const CalendarConfig config;
        const u64 end = Calendar::SecondsOf(1950, 1, 8, 0, config);
        Sim reference(config);
        (void)reference.To(end);

        Sim saturated(config);
        AdvanceRequest request;
        request.MaxInstants = 2;
        request.ElementaryTicks = true;
        const auto totalDelivered = [](const ClockState& state)
        {
            u64 total = 0;
            for (const u64 count : state.Delivered)
                total += count;
            return total;
        };
        const u64 deliveredBefore = totalDelivered(saturated.State); // the world's first instant
        u64 calls = 0;
        u64 delivered = 0;
        for (;;)
        {
            const AdvanceResult result = saturated.To(end, request);
            delivered += result.EventsDelivered;
            ++calls;
            if (result.Stop == AdvanceStop::Target)
                break;
            ASSERT_EQ(result.Stop, AdvanceStop::InstantLimit);
            ASSERT_LE(result.Instants, 2u);
        }
        EXPECT_EQ(calls, 7u * 1440u / 2u) << "two instants per call, the last call reaching the target";
        EXPECT_EQ(saturated.State, reference.State);
        EXPECT_EQ(saturated.Game, reference.Game);
        EXPECT_EQ(delivered, totalDelivered(saturated.State) - deliveredBefore) << "every delivery counted once";
    }

    // The runaway-handler guard counts per instant, in the state: however many calls
    // land on the instant (a frame at speed 1 often advances no tick), the same
    // events are delivered there and the rest wait for the next instant.
    TEST(KestrelClock, TheRunawayGuardCountsPerInstantNotPerCall)
    {
        constexpr u32 kRunawayKind = 8;
        class Runaway final : public ClockListener
        {
          public:
            void OnEvent(ClockState& state, const ClockEvent& event) override
            {
                if (event.Class == ClockEventClass::Scheduled && event.Kind == kRunawayKind)
                    (void)Clock::Schedule(state, state.Now, ClockEventClass::Scheduled, kRunawayKind, event.Payload + 1);
            }
        };
        const CalendarConfig config;
        AdvanceRequest request;
        request.MaxEventsPerInstant = 100;
        const auto start = [&](ClockState& state, Runaway& listener)
        {
            request.Target = 120;
            (void)Clock::Advance(state, config, request, &listener);
            (void)Clock::Schedule(state, state.Now, ClockEventClass::Scheduled, kRunawayKind, 0);
        };

        ClockState once;
        Runaway a;
        start(once, a);
        request.Target = 600;
        (void)Clock::Advance(once, config, request, &a);

        ClockState manyCalls;
        Runaway b;
        start(manyCalls, b);
        request.Target = 600;
        request.MaxTicks = 0; // what a speed-1 frame between ticks asks for
        for (u32 i = 0; i < 50; ++i)
            (void)Clock::Advance(manyCalls, config, request, &b);
        EXPECT_EQ(manyCalls.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)], 100u) << "100 at second 120, however many calls";
        request.MaxTicks = AdvanceRequest::kUnlimited;
        (void)Clock::Advance(manyCalls, config, request, &b);
        EXPECT_EQ(manyCalls, once);
    }

    // The wall budget is checked before every instant after the first: one heavy
    // instant may use it all, and a step that asks for few instants is bounded too.
    TEST(KestrelClock, TheWallBudgetBoundsAStepOfFewHeavyInstants)
    {
        class HeavyTicks final : public ClockListener
        {
          public:
            [[nodiscard]] u64 NextElementaryTick(const ClockState&, u64 from) const override
            {
                return from;
            }
            void OnTick(ClockState&, u64, u32) override
            {
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
                while (std::chrono::steady_clock::now() < until)
                {
                }
            }
        };
        const CalendarConfig config;
        ClockState state;
        HeavyTicks listener;
        AdvanceRequest request;
        request.MaxTicks = 3;
        request.WallBudgetMicroseconds = 1'000;
        const AdvanceResult result = Clock::Advance(state, config, request, &listener);
        EXPECT_EQ(result.Stop, AdvanceStop::WallBudget);
        EXPECT_EQ(result.Instants, 1u) << "the first instant always runs; the budget stops the second";
        EXPECT_EQ(state.Now, 60u);
    }

    TEST(KestrelClock, AnAlertRaisedOutsideAnAdvanceIsDeliveredAtTheCurrentInstant)
    {
        const CalendarConfig config;
        Sim run(config, false, 0);
        (void)run.To(3'600);
        (void)Clock::RaiseAlert(run.State, 5);
        AdvanceRequest request;
        request.StopMask = ClockEventBit(ClockEventClass::Alert);
        const AdvanceResult result = run.To(7'200, request);
        EXPECT_EQ(result.Stop, AdvanceStop::Event);
        EXPECT_EQ(result.Ticks, 0u) << "the alert belongs to the instant it was raised at";
        EXPECT_EQ(run.State.Now, 3'600u);
        EXPECT_EQ(run.State.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 1u);
    }
} // namespace Kestrel::Tests
