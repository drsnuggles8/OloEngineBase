// What the simulation clock and its scheduler cost at the slice's population
// (issue #1842, AUD-21: at least 20 000 simulated skiers). #1848's load harness
// does not exist yet, so this is the micro-benchmark the issue allows before it:
// 20 000 synthetic agents, each a queued event that wakes, draws its next wake
// from the Guests random-number domain, and reschedules itself.
//
// The plain run advances one simulated hour, so CI keeps the path working at that
// size. The timing run is opt-in, because a timing means nothing on a shared or
// busy machine, and on this project's box only runs at night (task loop §2c):
//
//     set OLO_KESTREL_CLOCK_COST=1
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelClockCost.*
//
// It prints min / median / p95 / max over repetitions of one simulated operating
// day (24 h, 1 440 ticks of 60 s) for:
//   1. the clock alone: no agents, event-driven (the calendar's boundaries only);
//   2. the clock alone, step by step: every one of the 1 440 ticks visited;
//   3. 20 000 agents waking every 1 to 30 minutes (about 1.9 million deliveries a
//      day), event-driven;
//   4. the same, step by step, with a per-tick pass over all 20 000 agents (the
//      shape skier movement will have), to put the scheduler beside per-tick work.
// and from each the simulated seconds per real second the clock could sustain.
// No assertion on the numbers (testing-architecture rule 5); the PR records them.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelRng.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Time/KestrelClock.h"

#include "OloEngine/Core/Environment.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        constexpr u32 kAgents = 20'000;
        constexpr u64 kSeed = 0x1842'2000'0000ull; // recorded in the PR with the numbers
        constexpr u32 kAgentKind = 1;

        class AgentListener final : public ClockListener
        {
          public:
            explicit AgentListener(bool perTickPass)
                : m_PerTickPass(perTickPass), m_Rng(Simulation::SeedDomain(kSeed, RngDomain::Guests)), m_Energy(kAgents, 0)
            {
            }

            [[nodiscard]] u64 NextElementaryTick(const ClockState&, u64 from) const override
            {
                return m_PerTickPass ? from : Clock::kNever;
            }

            void OnTick(ClockState&, u64, u32 tickSeconds) override
            {
                for (u32& energy : m_Energy)
                    energy += tickSeconds;
            }

            void OnEvent(ClockState& state, const ClockEvent& event) override
            {
                if (event.Class != ClockEventClass::Scheduled || event.Kind != kAgentKind)
                    return;
                m_Woke[event.Payload] = true;
                m_Energy[event.Payload] /= 2;
                const u64 delay = 60ull * (1 + m_Rng.UniformU32(30)) + m_Rng.UniformU32(60);
                (void)Clock::Schedule(state, state.Now + delay, ClockEventClass::Scheduled, kAgentKind, event.Payload);
            }

            // Agents that woke since the last call, and forget them.
            [[nodiscard]] u32 TakeWokenCount()
            {
                const auto count = static_cast<u32>(std::ranges::count(m_Woke, true));
                std::ranges::fill(m_Woke, false);
                return count;
            }

          private:
            std::vector<bool> m_Woke = std::vector<bool>(kAgents, false);
            bool m_PerTickPass;
            KestrelRng m_Rng;
            std::vector<u32> m_Energy;
        };

        void Populate(ClockState& state, u32 agents)
        {
            KestrelRng spread = Simulation::SeedDomain(kSeed, RngDomain::Events);
            state.Queue.Reserve(agents);
            for (u32 i = 0; i < agents; ++i)
                (void)Clock::Schedule(state, spread.UniformU32(1'800), ClockEventClass::Scheduled, kAgentKind, i);
        }

        struct Stats
        {
            f64 Min, Median, P95, Max;
        };

        Stats Summarise(std::vector<f64> ms)
        {
            std::ranges::sort(ms);
            const auto at = [&ms](f64 q)
            { return ms[std::min(ms.size() - 1, static_cast<sizet>(q * static_cast<f64>(ms.size())))]; };
            return { ms.front(), at(0.5), at(0.95), ms.back() };
        }

        struct Case
        {
            const char* Name;
            u32 Agents;
            bool ElementaryTicks;
            bool PerTickPass;
        };

        // One simulated span per repetition, from a state already run in for a day
        // so the queue is in its steady shape.
        void Measure(const Case& c, u64 simulatedSeconds, u32 repetitions)
        {
            const CalendarConfig config;
            std::vector<f64> ms;
            u64 deliveries = 0;
            for (u32 r = 0; r <= repetitions; ++r)
            {
                ClockState state;
                AgentListener listener(c.PerTickPass);
                Populate(state, c.Agents);
                AdvanceRequest warm;
                warm.Target = kSecondsPerDay;
                (void)Clock::Advance(state, config, warm, &listener);
                (void)listener.TakeWokenCount();

                AdvanceRequest request;
                request.Target = state.Now + simulatedSeconds;
                request.ElementaryTicks = c.ElementaryTicks;
                const auto start = std::chrono::steady_clock::now();
                const AdvanceResult result = Clock::Advance(state, config, request, &listener);
                const f64 elapsed = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
                EXPECT_EQ(result.Stop, AdvanceStop::Target);
                EXPECT_EQ(state.Queue.Size(), static_cast<sizet>(c.Agents)) << "every agent stays scheduled";
                // Every agent wakes at least every 31 minutes, so a measured hour must
                // have woken all of them: the scheduler's work was really measured.
                EXPECT_EQ(listener.TakeWokenCount(), c.Agents) << c.Name;
                if (r == 0)
                    continue; // the first repetition warms caches and the allocator
                ms.push_back(elapsed);
                deliveries = result.EventsDelivered;
            }
            if (ms.empty())
                return;
            const Stats s = Summarise(ms);
            const f64 simPerReal = static_cast<f64>(simulatedSeconds) / (s.Median / 1000.0);
            std::printf("[KestrelClockCost] %-44s %6u agents: min %8.3f  median %8.3f  p95 %8.3f  max %8.3f ms per %llu simulated s; "
                        "%llu deliveries; %.0f simulated s per real s at the median\n",
                        c.Name, c.Agents, s.Min, s.Median, s.P95, s.Max, static_cast<unsigned long long>(simulatedSeconds),
                        static_cast<unsigned long long>(deliveries), simPerReal);
        }

        const Case kCases[] = {
            { "clock alone, event-driven", 0, false, false },
            { "clock alone, step by step", 0, true, false },
            { "20 000 agents, event-driven", kAgents, false, false },
            { "20 000 agents, step by step + per-tick pass", kAgents, true, true },
        };
    } // namespace

    // CI: the 20 000-agent path works and keeps every agent scheduled.
    TEST(KestrelClockCost, TwentyThousandAgentsRunThroughTheScheduler)
    {
        for (const Case& c : kCases)
            Measure(c, 3'600, 1);
    }

    TEST(KestrelClockCost, TimingOfOneSimulatedDay)
    {
        if (!OloEngine::Env::Get("OLO_KESTREL_CLOCK_COST"))
            GTEST_SKIP() << "Set OLO_KESTREL_CLOCK_COST=1 to time the clock (a Release build on a quiet machine)";
        for (const Case& c : kCases)
            Measure(c, kSecondsPerDay, 15);
    }
} // namespace Kestrel::Tests
