// KESTREL's simulation clock on the real gameplay schedule (issue #1842): speed is
// pacing, never rules (T-04, G-17); advance-to-target stops for the reasons it
// reports; saturation reports the achieved rate and drops nothing; the clock is
// saved, digested and identical for the editor's Play copy and the server's scene
// load; and it drives the sun one way.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Playtest/FrameTrace.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelSimulationComponent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Input.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/SyntheticInput.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Renderer/Font.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/UI/UILayoutSystem.h"

#if OLO_ENABLE_CSHARP_SCRIPTING
#include <mono/metadata/class.h>
#include <mono/metadata/object.h>
#endif
#include <spdlog/details/log_msg.h>
#include <spdlog/sinks/base_sink.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr f32 k60Hz = 1.0f / 60.0f;

        // Counts the log lines written while it is alive that contain a marker. A
        // sink of its own, attached through Log::AttachSink (safe while other
        // threads log), rather than the process-wide ring of recent messages: a
        // line from an earlier test or a --gtest_repeat pass stays in that ring.
        class ScopedLogCapture
        {
          public:
            ScopedLogCapture()
            {
                Log::Get().AttachSink(m_Sink);
            }
            ~ScopedLogCapture()
            {
                Log::Get().DetachSink(m_Sink);
            }
            ScopedLogCapture(const ScopedLogCapture&) = delete;
            ScopedLogCapture& operator=(const ScopedLogCapture&) = delete;

            [[nodiscard]] u32 Count(std::string_view marker) const
            {
                return m_Sink->Count(marker);
            }

          private:
            class Sink final : public spdlog::sinks::base_sink<std::mutex>
            {
              public:
                [[nodiscard]] u32 Count(std::string_view marker)
                {
                    std::lock_guard lock(mutex_);
                    u32 count = 0;
                    for (const std::string& line : m_Lines)
                        count += line.find(marker) != std::string::npos ? 1u : 0u;
                    return count;
                }

              protected:
                void sink_it_(const spdlog::details::log_msg& msg) override
                {
                    m_Lines.emplace_back(msg.payload.data(), msg.payload.size());
                }
                void flush_() override {}

              private:
                std::vector<std::string> m_Lines;
            };
            std::shared_ptr<Sink> m_Sink = std::make_shared<Sink>();
        };

        // Everything authoritative the clock and the systems beside it hold.
        struct Snapshot
        {
            ClockState Clock;
            KestrelRngDomainSet Rng;
            KestrelRngLineage Lineage;
            std::string Digest;

            [[nodiscard]] bool operator==(const Snapshot&) const = default;
        };

        Snapshot Take(const Scene& scene)
        {
            const KestrelClockComponent* clock = Clock::Find(scene);
            const KestrelSimulationComponent* simulation = Simulation::Find(scene);
            EXPECT_NE(clock, nullptr);
            EXPECT_NE(simulation, nullptr);
            if (!clock || !simulation)
                return {};
            return { clock->State, simulation->Rng, simulation->Lineage, StateDigest::Compute(scene).ToString() };
        }

        Ref<Scene> NewScene()
        {
            Ref<Scene> scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            KestrelClockComponent& clock = Clock::Ensure(*scene);
            clock.StepBudgetMicroseconds = 0; // timings must not decide how far a step gets in a test
            // The first step: the world's first instant is delivered (its day, month,
            // year and ski season begin), as it is before a player can act.
            scene->OnUpdateRuntime(Timestep{ k60Hz });
            return scene;
        }

        template<typename T>
        void Submit(Scene& scene, std::string_view command, const T& payload)
        {
            const GameCommandReceipt receipt = scene.GetGameState().Commands.Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
        }

        template<typename T>
        std::string Refusal(Scene& scene, std::string_view command, const T& payload)
        {
            const GameCommandReceipt receipt = scene.GetGameState().Commands.Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            return receipt.Reason;
        }

        // Frames until the advance in progress ends; false if it never does.
        bool RunUntilStopped(Scene& scene, f32 dt, u32 maxFrames = 400'000)
        {
            for (u32 i = 0; i < maxFrames; ++i)
            {
                scene.OnUpdateRuntime(Timestep{ dt });
                if (!Clock::Find(scene)->Pacing.Advancing)
                    return true;
            }
            return false;
        }

        void AdvanceTo(Scene& scene, u64 target, u32 speed, f32 dt, u32 stopMask = 0)
        {
            Submit(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ target, stopMask, speed });
            ASSERT_TRUE(RunUntilStopped(scene, dt)) << "the advance to " << target << " never stopped";
        }

        template<typename T>
        T ViewValue(Scene& scene, std::string_view column)
        {
            const auto values = scene.GetGameState().Views.GetColumn<T>(Clock::kView, column);
            EXPECT_EQ(values.size(), 1u) << column;
            return values.empty() ? T{} : values[0];
        }

        u64 At(i32 year, u32 month, u32 day, u32 hour, u32 minute = 0)
        {
            return Calendar::SecondsOf(year, month, day, hour * 3600 + minute * 60, CalendarConfig{});
        }

        // One day of play: the same commands at the same simulated instants, played
        // at a given speed and frame rate. Each instant is reached by an advance at
        // that speed, as a player who pauses to act would reach it.
        struct PlanStep
        {
            u64 At;
            std::function<void(Scene&)> Act;
        };

        std::vector<PlanStep> ThePlan()
        {
            return {
                { At(1950, 1, 1, 7), [](Scene& s)
                  {
                      ReseedFutureUncertaintyCommand reseed;
                      reseed.NewSeed = 11;
                      reseed.DomainMask = RngDomainBit(RngDomain::Weather);
                      Submit(s, Simulation::kReseedCommand, reseed);
                  } },
                { At(1950, 1, 1, 8, 31), [](Scene& s)
                  { (void)Clock::Schedule(Clock::Find(s)->State, At(1950, 1, 1, 10, 6) + 13, ClockEventClass::Scheduled, 3, 99); } },
                { At(1950, 1, 1, 12), [](Scene& s)
                  { (void)Clock::RaiseAlert(Clock::Find(s)->State, 7); } },
                { At(1950, 1, 1, 16, 45), [](Scene& s)
                  {
                      ReseedFutureUncertaintyCommand reseed;
                      reseed.NewSeed = 22;
                      reseed.DomainMask = RngDomainBit(RngDomain::Events) | RngDomainBit(RngDomain::Guests);
                      Submit(s, Simulation::kReseedCommand, reseed);
                  } },
                { At(1950, 1, 2, 3), [](Scene&) {} },
            };
        }

        Snapshot PlayThePlan(u32 speed, f32 dt, u32 pausedFramesBetween = 0)
        {
            Ref<Scene> scene = NewScene();
            for (const PlanStep& step : ThePlan())
            {
                AdvanceTo(*scene, step.At, speed, dt);
                EXPECT_EQ(Clock::Now(*scene), step.At) << "speed " << speed;
                for (u32 i = 0; i < pausedFramesBetween; ++i)
                    scene->OnUpdateRuntime(Timestep{ dt });
                step.Act(*scene);
                scene->OnUpdateRuntime(Timestep{ dt }); // the command point; the clock is paused
                EXPECT_EQ(Clock::Now(*scene), step.At) << "a paused clock does not move";
            }
            return Take(*scene);
        }
    } // namespace

    using KestrelClockScene = KestrelSceneTest;

    TEST_F(KestrelClockScene, CompositeUsesTheEarliestTickAndDispatchesInRegistryOrder)
    {
        const CalendarConfig config;
        const std::array registry{
            Clock::SceneListener{
                .Name = "First",
                .Writes = {},
                .RngDomains = {},
                .NextTick = [](const Scene&, const CalendarConfig&, const ClockState&, u64 from) -> u64
                { return from <= 120 ? 120 : Clock::kNever; },
                .Tick = [](Scene&, const CalendarConfig&, ClockState& state, u64, u32)
                { state.NextSequence = state.NextSequence * 10 + 1; },
            },
            Clock::SceneListener{
                .Name = "Second",
                .Writes = {},
                .RngDomains = {},
                .NextTick = [](const Scene&, const CalendarConfig&, const ClockState&, u64 from) -> u64
                { return from <= 60 ? 60 : (from <= 120 ? 120 : Clock::kNever); },
                .Tick = [](Scene&, const CalendarConfig&, ClockState& state, u64, u32)
                { state.NextSequence = state.NextSequence * 10 + 2; },
            },
        };
        Clock::SceneListeners listeners(*m_Scene, config, registry);
        ClockState state;
        EXPECT_EQ(listeners.NextElementaryTick(state, 0), 60u);
        EXPECT_EQ(listeners.NextElementaryTick(state, 120), 120u);
        EXPECT_EQ(listeners.NextElementaryTick(state, 180), Clock::kNever);

        const auto result = Clock::Advance(state, config, AdvanceRequest{ .Target = 180 }, &listeners);
        EXPECT_EQ(result.ElementaryRuns, 2u);
        EXPECT_EQ(state.NextSequence, 1212u) << "Second at 60, then First and Second at 120";
    }

    TEST_F(KestrelClockScene, TheProductionListenerRegistryDeclaresItsOrderAndSchedulerChannels)
    {
        const auto listeners = Clock::ListenerRegistry();
        ASSERT_EQ(listeners.size(), 9u);
        EXPECT_EQ(listeners[0].Name, "Ledger");
        EXPECT_TRUE(listeners[0].RngDomains.empty());
        EXPECT_NE(listeners[0].CloseMonth, nullptr);
        EXPECT_EQ(listeners[1].Name, "Construction");
        EXPECT_EQ(listeners[1].CloseMonth, nullptr);
        EXPECT_TRUE(listeners[1].RngDomains.empty());
        EXPECT_EQ(listeners[2].Name, "Weather");
        EXPECT_EQ(listeners[2].CloseMonth, nullptr);
        ASSERT_EQ(listeners[2].RngDomains.size(), 1u);
        EXPECT_EQ(listeners[2].RngDomains.front(), RngDomain::Weather);
        EXPECT_EQ(listeners[3].Name, "Lifts") << "after the ledger, whose month it posts into";
        EXPECT_EQ(listeners[3].CloseMonth, nullptr);
        EXPECT_TRUE(listeners[3].RngDomains.empty()) << "the lift machine draws no random numbers";
        EXPECT_EQ(listeners[4].Name, "Economy") << "before guests so midnight harvests returning guests and morning demand runs in the same tick";
        EXPECT_EQ(listeners[4].CloseMonth, nullptr);
        ASSERT_EQ(listeners[4].RngDomains.size(), 1u);
        EXPECT_EQ(listeners[4].RngDomains.front(), RngDomain::Economy);
        EXPECT_EQ(listeners[5].Name, "Guests") << "after the lifts, whose tick it runs through and ends";
        EXPECT_EQ(listeners[5].CloseMonth, nullptr);
        ASSERT_EQ(listeners[5].RngDomains.size(), 1u);
        EXPECT_EQ(listeners[5].RngDomains.front(), RngDomain::Guests);
        EXPECT_EQ(listeners[6].Name, "Patrol") << "after the guests, whose crashes it answers in the same tick, and whose midnight reads its day";
        EXPECT_EQ(listeners[6].CloseMonth, nullptr);
        EXPECT_TRUE(listeners[6].RngDomains.empty()) << "the ski patrol draws no random numbers";
        EXPECT_EQ(listeners[7].Name, "SkiSchool") << "after the guests, whose lessons it posts in the same tick";
        EXPECT_EQ(listeners[7].CloseMonth, nullptr);
        EXPECT_TRUE(listeners[7].RngDomains.empty()) << "lessons draw no random numbers";
        EXPECT_EQ(listeners[8].Name, "Snowpack");
        ASSERT_EQ(listeners[8].RngDomains.size(), 1u);
        EXPECT_EQ(listeners[8].RngDomains.front(), RngDomain::Weather) << "the autumn before a new world draws the weather's days (#2169)";

        const auto systems = GameModuleHost::GetActive()->GetSystems();
        const auto clock = std::ranges::find(systems, Clock::kClockSystem, &GameSystemInfo::Name);
        ASSERT_NE(clock, systems.end());
        EXPECT_EQ(clock->Writes, (std::vector<std::string>{
                                     std::string(Clock::kClockChannel), std::string(Ledger::kStateChannel),
                                     "Kestrel.ConstructionState", // a lift opens when its test ends, and a piste goes when its last skier is down
                                     std::string(Guests::kStateChannel), std::string(Patrol::kStateChannel),
                                     std::string(Weather::kChannel), Simulation::RngChannel(RngDomain::Weather),
                                     std::string(Lifts::kStateChannel), std::string(Economy::kStateChannel),
                                     Simulation::RngChannel(RngDomain::Economy), std::string(Reputation::kStateChannel),
                                     Simulation::RngChannel(RngDomain::Guests), std::string(SkiSchool::kStateChannel),
                                     std::string(Snow::kChannel) }));
    }

    TEST_F(KestrelClockScene, TheFirstStepGivesTheWorldItsClockAtTheStartDateAndStartSpeed)
    {
        EXPECT_EQ(Clock::Find(*m_Scene), nullptr);
        RunFrames(1);
        const KestrelClockComponent* clock = Clock::Find(*m_Scene);
        ASSERT_NE(clock, nullptr);
        Entity entity = m_Scene->TryGetEntityWithUUID(UUID(Simulation::kSimulationEntityId)).value_or(Entity{});
        ASSERT_TRUE(static_cast<bool>(entity));
        EXPECT_EQ(&entity.GetComponent<KestrelClockComponent>(), clock) << "beside the simulation component";
        EXPECT_EQ(clock->Pacing.Speed, KestrelClockComponent{}.StartSpeed);
        // The first instant is delivered: the world starts on a new day, month and
        // year, inside the ski season.
        EXPECT_TRUE(clock->State.StartDelivered);
        for (const ClockEventClass started : { ClockEventClass::Day, ClockEventClass::Month, ClockEventClass::Year, ClockEventClass::SkiSeasonOpen })
            EXPECT_EQ(clock->State.Delivered[static_cast<sizet>(started)], 1u) << ClockEventClassName(started);
        EXPECT_EQ(clock->State.Delivered[static_cast<sizet>(ClockEventClass::Season)], 0u) << "winter began on December 1";
        EXPECT_EQ(ViewValue<i32>(*m_Scene, Clock::kViewYear), 1950);
        EXPECT_EQ(ViewValue<u32>(*m_Scene, Clock::kViewMonth), 1u);
        EXPECT_EQ(ViewValue<u32>(*m_Scene, Clock::kViewDay), 1u);
        EXPECT_EQ(ViewValue<u32>(*m_Scene, Clock::kViewPhase), static_cast<u32>(OperatingPhase::Night));
        EXPECT_EQ(ViewValue<u32>(*m_Scene, Clock::kViewSeason), static_cast<u32>(Season::Winter));
        EXPECT_EQ(ViewValue<u32>(*m_Scene, Clock::kViewDefaultStopMask), kDefaultStopMask);
        RunFrames(10);
        EXPECT_EQ(m_Scene->GetAllEntitiesWith<KestrelClockComponent>().size(), 1u);
    }

    // The owner's speeds of 2026-12-25 (#2283), beside the watch speed's 1.
    TEST(KestrelClockSpeeds, TheRatesAreTheOwners)
    {
        const KestrelClockComponent clock;
        constexpr std::array<u64, 5> rates{ 10, 30, 60, 600, 3600 };
        for (u32 speed = 1; speed <= Clock::kMaxSpeed; ++speed)
            EXPECT_EQ(Clock::RateOf(clock, speed), rates[speed - 1]) << "speed " << speed;
        EXPECT_EQ(Clock::RateOf(clock, Clock::kWatchSpeed), 1u);
    }

    // T-01: each speed is a rate of simulated seconds per real second, and nothing
    // else. The clock keeps exact count of the real time fed in.
    TEST_F(KestrelClockScene, EachSpeedRunsAtItsRateAndReportsTheRateItAchieved)
    {
        for (u32 speed = 0; speed <= Clock::kMaxSpeed; ++speed)
        {
            Ref<Scene> scene = NewScene();
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
            constexpr u32 kFrames = 600;
            for (u32 i = 0; i < kFrames; ++i)
                scene->OnUpdateRuntime(Timestep{ k60Hz });

            const KestrelClockComponent& clock = *Clock::Find(*scene);
            const u64 rate = Clock::RateOf(clock, speed);
            const u64 realMicros = static_cast<u64>(std::llround(static_cast<f64>(k60Hz) * 1e6));
            const u64 tickMicros = 60ull * 1'000'000ull;
            // NewScene's first step ran at the start speed (1) and left its
            // owed time; every step after it ran at `speed`.
            const u64 owed = realMicros * Clock::RateOf(clock, 1) + kFrames * realMicros * rate;
            EXPECT_EQ(clock.State.Now, owed / tickMicros * 60ull) << "speed " << speed;
            EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewSpeed), speed);
            EXPECT_EQ(ViewValue<f32>(*scene, Clock::kViewTargetRate), static_cast<f32>(rate));
            const f32 achieved = ViewValue<f32>(*scene, Clock::kViewAchievedRate);
            EXPECT_NEAR(achieved, static_cast<f32>(rate), 0.05f * static_cast<f32>(rate) + 1e-3f) << "speed " << speed;
            EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewSaturated), 0u);
            std::cout << std::format("[KestrelClock] speed {}: target {} simulated s per real s, achieved {:.1f}\n", speed, rate, achieved);
        }
    }

    // T-04, G-17, the issue's acceptance: the same commands at the same simulated
    // instants give identical authoritative state at every speed and frame rate,
    // with or without pauses. Full state, and the digest form of it.
    TEST_F(KestrelClockScene, EverySpeedAndFrameRateGivesTheSameStateForTheSameCommands)
    {
        const Snapshot reference = PlayThePlan(5, k60Hz);
        EXPECT_EQ(reference.Lineage.Reseeds.size(), 2u);
        if (reference.Lineage.Reseeds.size() == 2)
        {
            EXPECT_EQ(reference.Lineage.Reseeds[0].SimulatedSecond, At(1950, 1, 1, 7));
            EXPECT_EQ(reference.Lineage.Reseeds[1].SimulatedSecond, At(1950, 1, 1, 16, 45));
        }
        EXPECT_EQ(reference.Clock.Delivered[static_cast<sizet>(ClockEventClass::Alert)], 1u);
        EXPECT_EQ(reference.Clock.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)], 1u);
        EXPECT_EQ(reference.Clock.Delivered[static_cast<sizet>(ClockEventClass::LiftsOpen)], 1u);
        EXPECT_EQ(reference.Clock.Delivered[static_cast<sizet>(ClockEventClass::LiftsClose)], 1u);

        struct Variant
        {
            const char* Name;
            u32 Speed;
            f32 Dt;
            u32 PausedFrames;
        };
        for (const Variant& v : { Variant{ "speed 1 at 5 Hz", 1, 0.2f, 0 }, Variant{ "speed 2 at 10 Hz", 2, 0.1f, 0 },
                                  Variant{ "speed 4 at 144 Hz", 4, 1.0f / 144.0f, 0 }, Variant{ "speed 3 at 15 Hz", 3, 1.0f / 15.0f, 0 },
                                  Variant{ "speed 4 with pauses", 4, k60Hz, 90 }, Variant{ "as fast as possible", 0, k60Hz, 0 } })
        {
            const Snapshot other = PlayThePlan(v.Speed, v.Dt, v.PausedFrames);
            EXPECT_EQ(other.Clock, reference.Clock) << v.Name;
            EXPECT_EQ(other.Rng, reference.Rng) << v.Name;
            EXPECT_EQ(other.Lineage, reference.Lineage) << v.Name;
            EXPECT_EQ(other.Digest, reference.Digest) << v.Name;
        }
    }

    // T-04: advance-to-target, to a date or until a stop condition, reporting why.
    TEST_F(KestrelClockScene, AnAdvanceToADateStopsThereAndReportsIt)
    {
        Ref<Scene> scene = NewScene();
        const u64 target = At(1950, 3, 14, 13, 7) + 20; // off the grid: stops at 13:08
        AdvanceTo(*scene, target, 0, k60Hz);
        const KestrelClockComponent& clock = *Clock::Find(*scene);
        EXPECT_EQ(clock.State.Now, At(1950, 3, 14, 13, 8));
        EXPECT_EQ(clock.Pacing.Speed, 0u) << "an advance ends paused";
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Target);
        EXPECT_EQ(clock.Pacing.LastStop.At, clock.State.Now);
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewStopReason), static_cast<u32>(ClockStopReason::Target));
        EXPECT_EQ(ViewValue<u64>(*scene, Clock::kViewStopAt), clock.State.Now);
        // The advance finished within one step; its own rate is published, not one
        // diluted by the paused steps after it.
        EXPECT_GT(ViewValue<f32>(*scene, Clock::kViewAchievedRate), 1e6f);
        EXPECT_EQ(ViewValue<f32>(*scene, Clock::kViewTargetRate), 0.0f) << "0: as fast as possible";
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewMonth), 3u);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewPhase), static_cast<u32>(OperatingPhase::LiftsOpen));
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Day)], 1u + 31u + 28u + 13u) << "the start day, then every midnight";
    }

    TEST_F(KestrelClockScene, AnAdvanceStopsForAnEventClassAndReportsWhichEvent)
    {
        Ref<Scene> scene = NewScene();
        AdvanceTo(*scene, 0, 0, k60Hz, kDefaultStopMask);
        const KestrelClockComponent& clock = *Clock::Find(*scene);
        EXPECT_EQ(clock.State.Now, At(1950, 4, 15, 0)) << "the first default stop: the ski season closes";
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Event);
        EXPECT_EQ(clock.Pacing.LastStop.EventClass, ClockEventClass::SkiSeasonClose);
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewStopClass), static_cast<u32>(ClockEventClass::SkiSeasonClose));

        // Through the off-season, every consequence processed, to the next opening.
        AdvanceTo(*scene, 0, 0, k60Hz, kDefaultStopMask);
        EXPECT_EQ(clock.State.Now, At(1950, 12, 15, 0));
        EXPECT_EQ(clock.Pacing.LastStop.EventClass, ClockEventClass::SkiSeasonOpen);
        EXPECT_EQ(clock.State.Accrued.OffSeason, (At(1950, 12, 15, 0) - At(1950, 4, 15, 0)));
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Month)], 12u) << "January (the start) to December";
    }

    TEST_F(KestrelClockScene, AnAdvanceStopsForAnAlertAndReportsItsCode)
    {
        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        // Due a second before a tick: the stop is at the tick, the due second is its own.
        (void)Clock::Schedule(clock.State, At(1950, 1, 9, 10, 30) - 1, ClockEventClass::Alert, 1234, 5);
        AdvanceTo(*scene, At(1950, 2, 1, 0), 5, k60Hz, ClockEventBit(ClockEventClass::Alert));
        EXPECT_EQ(clock.State.Now, At(1950, 1, 9, 10, 30));
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Event);
        EXPECT_EQ(clock.Pacing.LastStop.EventClass, ClockEventClass::Alert);
        EXPECT_EQ(clock.Pacing.LastStop.Code, 1234u);
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewStopCode), 1234u);
        EXPECT_EQ(ViewValue<u64>(*scene, Clock::kViewStopAt), At(1950, 1, 9, 10, 30));
        EXPECT_EQ(ViewValue<u64>(*scene, Clock::kViewStopDue), At(1950, 1, 9, 10, 30) - 1) << "when the stopping event was due, not when it stopped";

        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ At(1950, 2, 1, 0), 0, 4 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewAdvancing), 1u);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewAdvanceSpeed), 4u) << "the speed the advance runs at";
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewSpeed), 0u) << "the player's own speed, which an ended advance left at 0";
    }

    TEST_F(KestrelClockScene, ChoosingASpeedCancelsAnAdvanceAndBadAdvancesAreRefused)
    {
        Ref<Scene> scene = NewScene();
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ At(1951, 1, 1, 0), 0, 1 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        ASSERT_TRUE(Clock::Find(*scene)->Pacing.Advancing);
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 2, 0 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        const KestrelClockComponent& clock = *Clock::Find(*scene);
        EXPECT_FALSE(clock.Pacing.Advancing);
        EXPECT_EQ(clock.Pacing.LastStop.Reason, ClockStopReason::Cancelled);
        EXPECT_EQ(clock.Pacing.Speed, 2u);

        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 0, 0, 0 }).find("never stop"), std::string::npos);
        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 0, 1u << 20u, 0 }).find("stop mask"), std::string::npos);
        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 1'000'000, 0, 6 }).find("speed"), std::string::npos);
        // The reserved "no target" value, and targets the grid cannot reach.
        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ AdvanceRequest::kUnlimited, 0, 0 }).find("last instant"),
                  std::string::npos);
        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ AdvanceRequest::kUnlimited - 5, kDefaultStopMask, 0 }).find("last instant"),
                  std::string::npos);
        AdvanceTo(*scene, 600, 0, k60Hz);
        EXPECT_NE(Refusal(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ 600, 0, 0 }).find("not in the future"), std::string::npos);
        EXPECT_NE(Refusal(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 7, 0 }).find("speed"), std::string::npos);
    }

    // The watch speed (#2182): a simulated second takes a real one. The clock ticks once
    // a minute, the sun moves between the ticks, the rate it reports is its own, a save
    // inside a minute keeps the part that has passed, and the state is any speed's.
    TEST_F(KestrelClockScene, TheWatchSpeedRunsAtThePaceOfLife)
    {
        Ref<Scene> scene = NewScene();
        auto& timeOfDay = scene->CreateEntity("Sun").AddComponent<TimeOfDayComponent>();
        AdvanceTo(*scene, At(1950, 1, 1, 9), 0, k60Hz);
        const u64 from = Clock::Now(*scene);
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 });
        ScopedLogCapture log;
        const KestrelClockComponent& clock = *Clock::Find(*scene);
        for (u32 i = 1; i <= 150 * 60; ++i)
        {
            scene->OnUpdateRuntime(Timestep{ k60Hz });
            const f64 seconds = static_cast<f64>(clock.State.Now - from) + static_cast<f64>(clock.Pacing.OwedMicroseconds) * 1e-6;
            ASSERT_NEAR(seconds, i / 60.0, 0.01) << "frame " << i;
            ASSERT_NEAR(timeOfDay.m_TimeOfDayHours, 9.0 + seconds / 3600.0, 1e-3);
        }
        EXPECT_EQ(clock.State.Now, from + 120);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewSpeed), Clock::kWatchSpeed);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewLastRunningSpeed), Clock::kWatchSpeed);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewMaxSpeed), 5u) << "it is not one of the numbered speeds";
        EXPECT_EQ(ViewValue<f32>(*scene, Clock::kViewTargetRate), 1.0f);
        EXPECT_NEAR(ViewValue<f32>(*scene, Clock::kViewAchievedRate), 1.0f, 0.02f) << "over a minute, not 0 for 59 seconds of it";
        EXPECT_EQ(log.Count("saturated"), 0u);

        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        Ref<Scene> loaded = NewScene();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        EXPECT_EQ(Clock::Find(*loaded)->Pacing, clock.Pacing);
        for (Ref<Scene> world : { scene, loaded })
        {
            for (u32 i = 0; i < 31 * 60; ++i)
                world->OnUpdateRuntime(Timestep{ k60Hz });
            EXPECT_EQ(Clock::Now(*world), from + 180) << "the half minute that had passed counts";
        }
        Ref<Scene> fast = NewScene();
        AdvanceTo(*fast, from + 180, 0, k60Hz);
        EXPECT_EQ(Clock::Find(*fast)->State, clock.State);
        EXPECT_EQ(StateDigest::Compute(*fast), StateDigest::Compute(*scene));

        // An advance is not watched, and what stops it leaves the player watching again.
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ from + 600, 0, 0 });
        ASSERT_TRUE(RunUntilStopped(*scene, k60Hz));
        EXPECT_EQ(clock.Pacing.Speed, 0u);
        EXPECT_EQ(clock.Pacing.LastRunningSpeed, Clock::kWatchSpeed);
        EXPECT_TRUE(Clock::IsWatching(clock));
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 1, 0 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_FALSE(Clock::IsWatching(clock));
    }

    // Clouds, their shadows and snowfall stand still in a pause and at no other time (#2281).
    TEST_F(KestrelClockScene, TheWeatherStandsStillInAPause)
    {
        Ref<Scene> scene = NewScene();
        AdvanceTo(*scene, At(1950, 1, 1, 9), 0, k60Hz);
        const auto standsAt = [&](u32 speed)
        {
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
            scene->OnUpdateRuntime(Timestep{ k60Hz });
            return scene->IsWeatherPaused();
        };
        EXPECT_FALSE(standsAt(1));
        EXPECT_TRUE(standsAt(0)) << "a pause of speed 1";
        EXPECT_FALSE(standsAt(Clock::kWatchSpeed));
        EXPECT_TRUE(standsAt(0)) << "a pause of the watch speed";
        // An advance runs at speed 0 too: as fast as it can.
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*scene) + 30 * kSecondsPerDay, 0, 1 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_FALSE(scene->IsWeatherPaused());
    }

    // When the step budget cannot keep up with the speed, the clock reports the
    // rate it achieved, logs it, and delivers every event, only later in real time.
    TEST_F(KestrelClockScene, ASaturatedClockReportsTheAchievedRateLogsItAndDropsNoEvent)
    {
        const u64 end = At(1950, 1, 1, 8);
        const auto scheduleEvents = [](Scene& scene)
        {
            for (u64 minute = 1; minute < 360; minute += 2)
                (void)Clock::Schedule(Clock::Find(scene)->State, minute * 60 + 17, ClockEventClass::Scheduled, static_cast<u32>(minute));
        };
        Ref<Scene> reference = NewScene();
        scheduleEvents(*reference);
        AdvanceTo(*reference, end, 0, k60Hz);

        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        clock.MaxInstantsPerStep = 2;
        clock.ElementaryTicks = true;
        clock.Speed5Rate = 21'600;
        scheduleEvents(*scene);
        ScopedLogCapture log;
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        for (u32 i = 0; i < 3 * 60; ++i)
            scene->OnUpdateRuntime(Timestep{ k60Hz });

        // The clock's own speed 5 is one tick a step, less than the 2 instants a step it
        // may take here: this one asks 21 600 simulated s per real s, 6 ticks per step,
        // and gets 2 ticks: 7 200 s per real s.
        EXPECT_TRUE(clock.Rate.Saturated);
        EXPECT_EQ(ViewValue<u32>(*scene, Clock::kViewSaturated), 1u);
        const f32 achieved = ViewValue<f32>(*scene, Clock::kViewAchievedRate);
        EXPECT_NEAR(achieved, 7200.0f, 7200.0f * 0.01f);
        EXPECT_EQ(ViewValue<f32>(*scene, Clock::kViewTargetRate), 21600.0f);
        EXPECT_LT(clock.Pacing.OwedMicroseconds, 60ull * 1'000'000ull) << "real time it could not keep up with is let go, not banked";
        EXPECT_EQ(log.Count("The simulation is saturated at speed 5"), 1u) << "the saturation is logged, once on entering it";
        std::cout << std::format("[KestrelClock] saturated: {:.0f} simulated s per real s of 21600\n", achieved);

        // Pausing is not recovery: no "keeps up again", and the saturation flag
        // clears without a rate being claimed for the pause.
        {
            ScopedLogCapture pauseLog;
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            for (u32 i = 0; i < 2 * 60; ++i)
                scene->OnUpdateRuntime(Timestep{ k60Hz });
            EXPECT_EQ(pauseLog.Count("keeps up again"), 0u);
            EXPECT_FALSE(clock.Rate.Saturated);
            EXPECT_EQ(ViewValue<f32>(*scene, Clock::kViewTargetRate), 21600.0f) << "the last running window stays published";
        }

        // Run on until the same instant: the same events, the same state.
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ end, 0, 5 });
        ASSERT_TRUE(RunUntilStopped(*scene, k60Hz));
        EXPECT_EQ(clock.State, Clock::Find(*reference)->State);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::Scheduled)], 180u);
    }

    // A host that steps time itself (a film) gets the same progress from every step
    // on any machine: the wall-clock budget, which cuts a slow step short, is off.
    TEST_F(KestrelClockScene, AHostThatStepsTimeItselfIsNotCutShortByTheWallClock)
    {
        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        clock.ElementaryTicks = true;
        clock.StepBudgetMicroseconds = 1;
        clock.Speed5Rate = 21'600; // more than one tick a step, whatever the game's own speed 5 is
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        // 21 600 simulated s per real s is 6 ticks a step. The control's wall clock moves a
        // millisecond at every read, so the budget cuts the step short however fast the machine is.
        struct FastWallClock
        {
            FastWallClock()
            {
                Kestrel::SetWallClockForTesting([]
                                                {
                                                    static u64 now = 0;
                                                    return now += 1000; });
            }
            ~FastWallClock()
            {
                Kestrel::SetWallClockForTesting(nullptr);
            }
        };
        u64 before = clock.State.Now;
        {
            const FastWallClock fast;
            scene->OnUpdateRuntime(Timestep{ k60Hz });
        }
        EXPECT_LT(clock.State.Now - before, 6u * clock.TickSeconds) << "the control: this budget does cut a step short";

        clock.Pacing.OwedMicroseconds = 0;
        const GameModuleHost::ScopedFixedHostTime fixed;
        const FastWallClock fast; // the same clock that cut the control short
        for (u32 step = 0; step < 10; ++step)
        {
            before = clock.State.Now;
            scene->OnUpdateRuntime(Timestep{ 1.0f / 64.0f });
            // 21 600 / 64 s a step, delivered in whole ticks.
            EXPECT_GE(clock.State.Now - before, 5u * clock.TickSeconds) << "step " << step;
        }
        EXPECT_FALSE(clock.Rate.Saturated);
    }

    // The clock is saved with the game and restored exactly; a restored game goes
    // on to the same state the saved one would have reached.
    TEST_F(KestrelClockScene, ASaveGameRestoresTheClockAndTheGameGoesOnIdentically)
    {
        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        clock.TickSeconds = 300;
        for (u32 i = 0; i < 50; ++i)
            (void)Clock::Schedule(clock.State, 7'000ull * i + 11, ClockEventClass::Scheduled, i, i * 3);
        AdvanceTo(*scene, At(1950, 1, 3, 9), 0, k60Hz);
        Submit(*scene, Clock::kAdvanceToCommand, AdvanceToCommand{ At(1950, 2, 1, 0), kDefaultStopMask, 5 });
        scene->OnUpdateRuntime(Timestep{ k60Hz });

        const KestrelClockComponent saved = *Clock::Find(*scene);
        ASSERT_TRUE(saved.Pacing.Advancing);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
        ASSERT_FALSE(save.empty());
        ASSERT_TRUE(RunUntilStopped(*scene, k60Hz));
        const ClockState continued = Clock::Find(*scene)->State;

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*scene, save));
        const KestrelClockComponent* restored = Clock::Find(*scene);
        ASSERT_NE(restored, nullptr);
        EXPECT_EQ(restored->State, saved.State);
        EXPECT_EQ(restored->Pacing, saved.Pacing);
        EXPECT_EQ(restored->TickSeconds, 300u);
        ASSERT_TRUE(RunUntilStopped(*scene, k60Hz));
        EXPECT_EQ(Clock::Find(*scene)->State, continued) << "the restored game reaches the same state";
    }

    TEST_F(KestrelClockScene, AnOlderClockSaveIsRejected)
    {
        Ref<Scene> scene = NewScene();
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelClockComponent");
        ASSERT_NE(info, nullptr);
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, Clock::Find(*scene));
        ASSERT_FALSE(writer.IsError());
        ASSERT_GT(bytes.size(), sizeof(u32));
        const u32 version = 2;
        std::memcpy(bytes.data(), &version, sizeof(version));
        FMemoryReader reader(bytes);
        KestrelClockComponent restored;
        info->SerializeSaveGame(reader, &restored);
        EXPECT_TRUE(reader.IsError());
    }

    // A save the build cannot simulate from is refused, not loaded wrong.
    TEST_F(KestrelClockScene, ASaveTheBuildCannotSimulateFromIsRefused)
    {
        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        const auto refused = [&](const char* what, auto&& spoil)
        {
            const KestrelClockComponent good = clock;
            spoil(clock);
            const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*scene);
            clock = good;
            ASSERT_FALSE(save.empty());
            Ref<Scene> other = NewScene();
            EXPECT_FALSE(SaveGameSerializer::RestoreSceneState(*other, save)) << what;
        };
        refused("a tick that does not divide a day", [](KestrelClockComponent& c)
                { c.TickSeconds = 7; });
        refused("lift minutes that would wrap when made seconds", [](KestrelClockComponent& c)
                { c.LiftsCloseMinute = 0x0444'4445u; });
        refused("a speed with a rate of 0", [](KestrelClockComponent& c)
                { c.Speed3Rate = 0; });
        refused("no instants per step", [](KestrelClockComponent& c)
                { c.MaxInstantsPerStep = 0; });
        refused("a clock past the last instant it can hold", [](KestrelClockComponent& c)
                { c.State.Now = 0xFFFF'FFFF'FFFF'FFC0ull; });
        refused("a clock off its grid", [](KestrelClockComponent& c)
                { c.State.Now = 61; });
        refused("a calendar delivered past the clock", [](KestrelClockComponent& c)
                { c.State.CalendarCursor = 120; });
        refused("a speed that is none", [](KestrelClockComponent& c)
                { c.Pacing.Speed = Clock::kWatchSpeed + 1; });
        refused("a last running speed that is none", [](KestrelClockComponent& c)
                { c.Pacing.LastRunningSpeed = Clock::kWatchSpeed + 1; });
        refused("an advance at the watch speed", [](KestrelClockComponent& c)
                {
                    c.Pacing.Advancing = true;
                    c.Pacing.AdvanceTarget = 600;
                    c.Pacing.AdvanceSpeed = Clock::kWatchSpeed; });
        refused("a clock that ran without delivering its first instant", [](KestrelClockComponent& c)
                {
                    c.State.Now = 600;
                    c.State.StartDelivered = false; });
        refused("more deliveries at one instant than the guard allows", [](KestrelClockComponent& c)
                { c.State.DeliveredAtNow = Clock::kMaxEventsPerInstant; });
        refused("an advance that would never stop", [](KestrelClockComponent& c)
                {
                    c.Pacing.Advancing = true;
                    c.Pacing.AdvanceTarget = AdvanceRequest::kUnlimited;
                    c.Pacing.AdvanceStopMask = 0; });

        // A truncated block that claims a million queued events is refused before
        // anything is allocated for them. The event count sits just before the
        // pacing in the block layout of KestrelClockSystem.cpp.
        {
            const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelClockComponent");
            ASSERT_NE(info, nullptr);
            KestrelClockComponent source = clock;
            source.State.Queue.Clear();
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &source);
            constexpr sizet kPacingBytes = 1 + 4 + 8 + 1 + 4 + 8 + 4 + 1 + 1 + 2 + 4 + 8 + 8 + 8 + 4;
            ASSERT_GT(bytes.size(), kPacingBytes + 4);
            const sizet countAt = bytes.size() - kPacingBytes - 4;
            u32 count = 0;
            std::memcpy(&count, bytes.data() + countAt, sizeof(count));
            ASSERT_EQ(count, 0u) << "the layout moved: find the event count again";
            count = 1'000'000;
            std::memcpy(bytes.data() + countAt, &count, sizeof(count));
            bytes.resize(countAt + 4);
            KestrelClockComponent target;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &target);
            EXPECT_TRUE(reader.IsError());
            EXPECT_TRUE(target.State.Queue.Empty());
        }

        const std::vector<u8> control = SaveGameSerializer::CaptureSceneState(*scene);
        EXPECT_TRUE(SaveGameSerializer::RestoreSceneState(*NewScene(), control)) << "the unspoilt control loads";
    }

    // The editor plays a copy of the edit scene; the server loads the scene file.
    // The same commands at the same instants reach the same state either way.
    TEST_F(KestrelClockScene, TheEditorPlayCopyAndTheServerSceneLoadReachTheSameClock)
    {
        Entity world = m_Scene->CreateEntity("World");
        world.AddComponent<KestrelSimulationComponent>().WorldSeed = 0xC10Cull;
        auto& authored = world.AddComponent<KestrelClockComponent>();
        authored.StartYear = 1951;
        authored.TickSeconds = 120;
        authored.LiftsOpenMinute = 9 * 60;
        authored.StepBudgetMicroseconds = 0;
        const std::string yaml = SceneSerializer(m_Scene).SerializeToYAML();
        EXPECT_NE(yaml.find("KestrelClockComponent"), std::string::npos);

        Ref<Scene> editorPlay = Scene::Copy(m_Scene);
        editorPlay->SetRenderingEnabled(false);
        Ref<Scene> serverLoad = Scene::Create();
        serverLoad->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(serverLoad).DeserializeFromYAML(yaml));
        ASSERT_NE(Clock::Find(*serverLoad), nullptr);
        EXPECT_EQ(Clock::Find(*serverLoad)->LiftsOpenMinute, 9u * 60u);

        std::string errors;
        const u64 target = Calendar::SecondsOf(1951, 1, 2, 10 * 3600, Clock::ConfigOf(authored, errors));
        ASSERT_TRUE(errors.empty()) << errors;
        AdvanceTo(*editorPlay, target, 4, 1.0f / 144.0f);
        AdvanceTo(*serverLoad, target, 0, k60Hz);
        EXPECT_EQ(Take(*editorPlay), Take(*serverLoad));
        EXPECT_EQ(Clock::Find(*serverLoad)->State.Delivered[static_cast<sizet>(ClockEventClass::LiftsOpen)], 2u);
    }

    // The clock drives the engine's TimeOfDay presentation, one way: the sun follows
    // simulated time at every speed, and moving the sun changes no simulated state.
    TEST_F(KestrelClockScene, TheSunFollowsSimulatedTimeAndNeverFeedsBack)
    {
        for (const u32 speed : { 1u, 3u })
        {
            Ref<Scene> scene = NewScene();
            Entity sun = scene->CreateEntity("Sun");
            auto& timeOfDay = sun.AddComponent<TimeOfDayComponent>();
            timeOfDay.m_TimeOfDayHours = 3.0f;
            timeOfDay.m_DayOfYear = 300;

            AdvanceTo(*scene, At(1950, 2, 10, 13, 30), 0, k60Hz);
            scene->OnUpdateRuntime(Timestep{ k60Hz }); // paused: presents the stopped instant
            EXPECT_NEAR(timeOfDay.m_TimeOfDayHours, 13.5f, 1e-4f) << "speed " << speed;
            EXPECT_EQ(timeOfDay.m_DayOfYear, 41);
            EXPECT_TRUE(timeOfDay.m_Paused) << "the engine's own clock does not move it";

            // Running: the sun keeps up with the clock, including the part of a tick
            // owed but not yet simulated.
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
            for (u32 i = 0; i < 600; ++i)
            {
                scene->OnUpdateRuntime(Timestep{ k60Hz });
                const KestrelClockComponent& clock = *Clock::Find(*scene);
                const f64 expected = (static_cast<f64>(clock.State.Now % kSecondsPerDay) + static_cast<f64>(clock.Pacing.OwedMicroseconds) * 1e-6) / 3600.0;
                ASSERT_NEAR(timeOfDay.m_TimeOfDayHours, expected, 1e-3) << "speed " << speed << ", frame " << i;
            }

            const std::string before = StateDigest::Compute(*scene).ToString();
            timeOfDay.m_TimeOfDayHours = 22.0f;
            timeOfDay.m_DayOfYear = 200;
            EXPECT_EQ(StateDigest::Compute(*scene).ToString(), before);
            const ClockState clockBefore = Clock::Find(*scene)->State;
            Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            scene->OnUpdateRuntime(Timestep{ k60Hz });
            EXPECT_EQ(Clock::Find(*scene)->State, clockBefore) << "the clock never reads the sun back";

            // Turning the drive off hands the sun back to the engine's own clock.
            Clock::Find(*scene)->DriveTimeOfDay = false;
            scene->OnUpdateRuntime(Timestep{ k60Hz });
            EXPECT_FALSE(timeOfDay.m_Paused);
        }
    }

    // With two suns, the clock drives the one the engine renders: the first enabled
    // TimeOfDayComponent in the engine's own (single-component) view order, whatever
    // order the entities and the clock were created in.
    TEST_F(KestrelClockScene, TheClockDrivesTheSunTheEngineRenders)
    {
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        Entity a = scene->CreateEntity("A");
        Entity b = scene->CreateEntity("B");
        a.AddComponent<KestrelSimulationComponent>();
        a.AddComponent<KestrelClockComponent>().StepBudgetMicroseconds = 0;
        b.AddComponent<TimeOfDayComponent>().m_TimeOfDayHours = 3.0f;
        a.AddComponent<TimeOfDayComponent>().m_TimeOfDayHours = 3.0f;
        AdvanceTo(*scene, At(1950, 1, 1, 12), 0, k60Hz);
        scene->OnUpdateRuntime(Timestep{ k60Hz });

        entt::entity engineSun = entt::null;
        for (const auto entity : scene->GetAllEntitiesWith<TimeOfDayComponent>())
        {
            if (scene->GetAllEntitiesWith<TimeOfDayComponent>().get<TimeOfDayComponent>(entity).m_Enabled)
            {
                engineSun = entity;
                break;
            }
        }
        ASSERT_NE(engineSun, entt::null);
        for (Entity sun : { a, b })
        {
            const auto& timeOfDay = sun.GetComponent<TimeOfDayComponent>();
            if (static_cast<entt::entity>(sun) == engineSun)
                EXPECT_NEAR(timeOfDay.m_TimeOfDayHours, 12.0f, 1e-4f) << "the rendered sun follows the clock";
            else
                EXPECT_NEAR(timeOfDay.m_TimeOfDayHours, 3.0f, 1e-4f) << "the other is left alone";
        }

        // The driven sun is disabled: the clock drives the other, and hands the
        // first back to the engine's own clock rather than leaving it paused.
        Entity first = static_cast<entt::entity>(a) == engineSun ? a : b;
        Entity second = static_cast<entt::entity>(a) == engineSun ? b : a;
        ASSERT_TRUE(first.GetComponent<TimeOfDayComponent>().m_Paused);
        first.GetComponent<TimeOfDayComponent>().m_Enabled = false;
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_FALSE(first.GetComponent<TimeOfDayComponent>().m_Paused) << "released";
        EXPECT_TRUE(second.GetComponent<TimeOfDayComponent>().m_Paused);
        EXPECT_NEAR(second.GetComponent<TimeOfDayComponent>().m_TimeOfDayHours, 12.0f, 1e-4f);
    }

    // A world authored to start paused still has its first instant delivered at its
    // first step, without any time passing.
    TEST_F(KestrelClockScene, AWorldThatStartsPausedStillDeliversItsFirstInstant)
    {
        Ref<Scene> scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        Entity world = scene->CreateEntity("World");
        world.AddComponent<KestrelSimulationComponent>();
        world.AddComponent<KestrelClockComponent>().StartSpeed = 0;
        for (u32 i = 0; i < 30; ++i)
            scene->OnUpdateRuntime(Timestep{ k60Hz });
        const KestrelClockComponent& clock = *Clock::Find(*scene);
        EXPECT_EQ(clock.Pacing.Speed, 0u);
        EXPECT_EQ(clock.State.Now, 0u);
        EXPECT_TRUE(clock.State.StartDelivered);
        EXPECT_EQ(clock.State.Delivered[static_cast<sizet>(ClockEventClass::SkiSeasonOpen)], 1u);
    }

    // A tick changed during Play leaves the clock off its grid: it stops, and says
    // so once, rather than drifting from its own step-by-step reference.
    TEST_F(KestrelClockScene, ATickChangedDuringPlayStopsTheClockLoudly)
    {
        Ref<Scene> scene = NewScene();
        AdvanceTo(*scene, 120, 0, k60Hz);
        KestrelClockComponent& clock = *Clock::Find(*scene);
        Entity sun = scene->CreateEntity("Sun");
        auto& timeOfDay = sun.AddComponent<TimeOfDayComponent>();
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        ASSERT_TRUE(timeOfDay.m_Paused) << "driven by the clock";
        clock.TickSeconds = 3600;
        ScopedLogCapture log;
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        for (u32 i = 0; i < 60; ++i)
            scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(clock.State.Now, 120u);
        EXPECT_EQ(log.Count("off the 3600 s tick grid"), 1u) << "said once, not every step";
        EXPECT_FALSE(timeOfDay.m_Paused) << "a stopped clock hands the sun back instead of freezing it";

        clock.TickSeconds = 60; // restored: it runs again
        scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_GT(clock.State.Now, 120u);
    }

    // An unusable calendar stops the clock and says so once, rather than running on
    // a guess.
    TEST_F(KestrelClockScene, AnUnusableCalendarStopsTheClockLoudly)
    {
        Ref<Scene> scene = NewScene();
        KestrelClockComponent& clock = *Clock::Find(*scene);
        clock.StartMonth = 2;
        clock.StartDay = 31;
        ScopedLogCapture log;
        Submit(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 5, 0 });
        for (u32 i = 0; i < 120; ++i)
            scene->OnUpdateRuntime(Timestep{ k60Hz });
        EXPECT_EQ(clock.State.Now, 0u);
        EXPECT_TRUE(clock.Rate.ConfigErrorReported);
        EXPECT_EQ(log.Count("The simulation clock is stopped: its calendar is not usable"), 1u) << "said once, not every step";
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelHudScript : public KestrelScriptTest
    {
      protected:
        Entity MakeLabel(std::string_view name)
        {
            Entity label = m_Scene->CreateEntity(std::string(name));
            label.AddComponent<UITextComponent>();
            return label;
        }

        UUID AddScript(std::string_view name)
        {
            Entity script = m_Scene->CreateEntity(std::string(name));
            script.AddComponent<ScriptComponent>().ClassName = std::string(name);
            return script.GetUUID();
        }

        Ref<ScriptInstance> StartScript(UUID id)
        {
            if (auto entity = m_Scene->TryGetEntityWithUUID(id))
                ScriptEngine::OnCreateEntity(*entity);
            return ScriptEngine::GetEntityScriptInstance(id);
        }
    };

    TEST_F(KestrelHudScript, PresenterAndControlFixture)
    {
        ScriptClass checks("Kestrel.UI", "HudSeamChecks");
        MonoMethod* run = checks.GetMethod("Run", 0);
        ASSERT_NE(run, nullptr);
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, run, nullptr, &threw);
        EXPECT_FALSE(threw) << "HudSeamChecks.Run logs the failed expectations";
    }

    // The module calls the build mode's method by its name: a renamed one would leave every slow
    // stretch in a playtest's report without the tool that was open (#2281).
    TEST_F(KestrelHudScript, TheBuildModeSaysWhatIsOpen)
    {
        EXPECT_EQ(WhatIsOpen(), "") << "no build mode in this scene";
        Entity camera = m_Scene->CreateEntity("Strategy Camera");
        camera.AddComponent<CameraComponent>().Primary = true;
        camera.AddComponent<ScriptComponent>().ClassName = "Kestrel.StrategyBuildMode";
        ASSERT_TRUE(StartScript(camera.GetUUID()));
        RunFrames(1);
        const std::string open = WhatIsOpen();
        EXPECT_NE(open.find("tool=none"), std::string::npos) << open;
        EXPECT_NE(open.find("pointer-on-ground="), std::string::npos) << open;
    }

    TEST_F(KestrelHudScript, DisplaysPublishedClockAndUnavailableFieldsAndSubmitsSpeedCommands)
    {
        m_Scene->CreateEntity("Strategy Camera").AddComponent<CameraComponent>();
        Entity indicators = MakeLabel("HUD Indicators");
        Entity status = MakeLabel("HUD Clock");
        Entity feed = MakeLabel("Feed Text 0");
        std::array<Entity, 5> resort;
        for (sizet i = 0; i < resort.size(); ++i)
            resort[i] = MakeLabel(std::format("Resort Text {}", i));
        Entity hud = m_Scene->CreateEntity("Kestrel HUD");
        hud.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        const UUID hudId = hud.GetUUID();
        const UUID probeId = AddScript("Kestrel.UI.NativeHudSeamProbe");
        ASSERT_TRUE(StartScript(hudId));
        Ref<ScriptInstance> probe = StartScript(probeId);
        ASSERT_TRUE(probe);
        KestrelClockComponent& clock = Clock::Ensure(*m_Scene);
        clock.StepBudgetMicroseconds = 0;
        Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        RunFrames(1);
        EXPECT_EQ(indicators.GetComponent<UITextComponent>().m_Text,
                  "Sun 1 Jan 1950  00:00   |   Weather unavailable   |   Funds unavailable   |   Guests 0   |   Rating unavailable");
        EXPECT_EQ(feed.GetComponent<UITextComponent>().m_Text, "") << "nothing happened, so the feed says nothing (#2207)";
        {
            ScriptClass checks("Kestrel.UI", "ThemeChecks");
            MonoMethod* open = checks.GetMethod("SetResortPanelOpen", 1);
            ASSERT_NE(open, nullptr);
            bool shown = true;
            void* args[] = { &shown };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, open, args, &threw);
            ASSERT_FALSE(threw);
            RunFrames(1);
            EXPECT_EQ(resort[0].GetComponent<UITextComponent>().m_Text, "No guests yet today");
            EXPECT_EQ(resort[3].GetComponent<UITextComponent>().m_Text, "Unavailable") << "the lifts' view is not published";
            EXPECT_EQ(resort[4].GetComponent<UITextComponent>().m_Text, "Unavailable") << "no demand, no forecast (#2293)";
        }
        EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Paused");
        EXPECT_EQ(probe->GetFieldValue<i32>("MaxSpeed"), 5);
        {
            // The guest indicator reads the Kestrel.Guests view (#1745): one guest
            // waiting at the base area while the clock is paused.
            auto& guests = Guests::Ensure(*m_Scene);
            Guests::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | 1;
            guest.Home = guest.Where = 1;
            guest.StaminaSeconds = 3'600;
            guest.Mood = 700;
            guests.ArrivedToday = 1;
            guest.Day.Complaints = Guests::ReasonBit(Guests::Reason::Queue);
            guests.Day.Complaints[static_cast<u32>(Guests::Reason::Queue)] = 1;
            guests.Present.Add(guest);
            guests.NextSerial = 2;
            Guests::Recount(guests);
            ++guests.Revision;
            RunFrames(1);
            EXPECT_NE(indicators.GetComponent<UITextComponent>().m_Text.find("Guests 1   |"), std::string::npos)
                << indicators.GetComponent<UITextComponent>().m_Text;
            EXPECT_EQ(resort[0].GetComponent<UITextComponent>().m_Text, "70 %, the average of today's guests");
            EXPECT_EQ(resort[1].GetComponent<UITextComponent>().m_Text, "1 about queues") << "a number says what it counts";
            EXPECT_TRUE(resort[2].GetComponent<UITextComponent>().m_Text.starts_with("0 sold")) << resort[2].GetComponent<UITextComponent>().m_Text;
            EXPECT_EQ(feed.GetComponent<UITextComponent>().m_Text, "") << "how guests feel is a state, not an event";
            guests.ArrivedToday = 0;
            guests.Day = {};
            guests.Present.Reset();
            Guests::Recount(guests);
            ++guests.Revision;
            RunFrames(1);
        }
        RunFrames(1);
        EXPECT_TRUE(probe->GetFieldValue<bool>("StableRevision")) << "an identical publish does not change the UI revision";

        probe->SetFieldValue<i32>("Request", 4);
        RunFrames(1);
        EXPECT_EQ(clock.Pacing.Speed, 0u);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), 1u);
        RunFrames(1);
        EXPECT_EQ(clock.Pacing.Speed, 4u);
        EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Speed 4");

        probe->SetFieldValue<bool>("SendToHud", true);
        probe->SetFieldValue<i32>("Request", static_cast<i32>(Clock::kWatchSpeed) + 1);
        RunFrames(2);
        EXPECT_TRUE(probe->GetFieldValue<bool>("Refused"));
        EXPECT_TRUE(feed.GetComponent<UITextComponent>().m_Text == "Speed refused: the speed is 0 (paused) to 5, or 6 to watch, and 7 is not")
            << feed.GetComponent<UITextComponent>().m_Text;
        EXPECT_EQ(clock.Pacing.Speed, 4u);

        // Range validation for this command is state-independent. Feed the
        // outcome path a deferred refusal over a real queued receipt.
        probe->SetFieldValue<bool>("SendToHud", false);
        probe->SetFieldValue<i32>("Request", 4);
        RunFrames(1);
        probe->SetFieldValue<bool>("SimulateLateRefusal", true);
        RunFrames(1);
        EXPECT_TRUE(probe->GetFieldValue<bool>("LateRefused"));
    }

    TEST_F(KestrelHudScript, ShowsTheNativeWeatherForecastWithoutInventingSnowDepth)
    {
        Entity indicators = MakeLabel("HUD Indicators");
        Entity terrain = m_Scene->CreateEntity("Fixture terrain");
        terrain.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = 800.0f;
        Entity weather = m_Scene->CreateEntity("Weather");
        weather.AddComponent<KestrelWeatherComponent>();
        ASSERT_TRUE(StartScript(AddScript("Kestrel.UI.KestrelHud")));
        Clock::Ensure(*m_Scene).StepBudgetMicroseconds = 0;
        Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        RunFrames(2);
        const auto& text = indicators.GetComponent<UITextComponent>().m_Text;
        EXPECT_EQ(text.find("Weather unavailable"), std::string::npos);
        EXPECT_NE(text.find("tomorrow "), std::string::npos);
        EXPECT_NE(text.find("% wet"), std::string::npos);
        EXPECT_EQ(text.find(" cm"), std::string::npos);

        const auto initialText = text;
        const auto indicatorsId = indicators.GetUUID();
        const auto weatherId = weather.GetUUID();
        auto& snapshot = weather.GetComponent<KestrelWeatherComponent>();
        snapshot.Today.Station.TemperatureC += 20.0f;
        snapshot.Today.SeasonalTemperatureAnomaly = snapshot.Today.SeasonalTemperatureAnomaly > 0.0f ? -1.0f : 1.0f;
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        const u64 version = m_Scene->GetGameState().Views.GetVersion(Weather::kView);
        ASSERT_EQ(version, 1u);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        EXPECT_NE(m_Scene->GetGameState().Views.GetVersion(Weather::kView), version) << "a restore never reuses a view version";
        RunFrames(1);
        const auto restoredIndicators = m_Scene->TryGetEntityWithUUID(indicatorsId);
        ASSERT_TRUE(restoredIndicators);
        const auto& restoredText = restoredIndicators->GetComponent<UITextComponent>().m_Text;
        EXPECT_NE(restoredText, initialText);
        EXPECT_NE(restoredText.find("tomorrow "), std::string::npos);

        auto restoredWeather = m_Scene->TryGetEntityWithUUID(weatherId);
        ASSERT_TRUE(restoredWeather);
        restoredWeather->RemoveComponent<KestrelWeatherComponent>();
        RunFrames(2);
        EXPECT_NE(restoredText.find("Weather unavailable"), std::string::npos);
    }

    TEST_F(KestrelHudScript, CancellingAnAdvanceShowsTheChosenSpeedWithoutAnAutomaticStop)
    {
        Entity status = MakeLabel("HUD Clock");
        ASSERT_TRUE(StartScript(AddScript("Kestrel.UI.KestrelHud")));
        auto probe = StartScript(AddScript("Kestrel.UI.NativeHudSeamProbe"));
        ASSERT_TRUE(probe);
        Clock::Ensure(*m_Scene).StepBudgetMicroseconds = 0;
        RunFrames(1);
        for (u32 speed : { 0u, 2u })
        {
            SCOPED_TRACE(speed);
            Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ Clock::Now(*m_Scene) + 3600, 0, 1 });
            RunFrames(1);
            ASSERT_TRUE(Clock::Find(*m_Scene)->Pacing.Advancing);
            Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 });
            RunFrames(1);
            EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.LastStop.Reason, ClockStopReason::Cancelled);
            EXPECT_FALSE(probe->GetFieldValue<bool>("HasStopReason"));
            EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, speed == 0 ? "Paused" : "Speed 2");
        }
    }

    TEST_F(KestrelHudScript, ShowsTargetAndEventStopsOnTheExactTickAcrossSpeedsAndAfterLoad)
    {
        Entity indicators = MakeLabel("HUD Indicators");
        Entity status = MakeLabel("HUD Clock");
        Entity marker = m_Scene->CreateEntity("Speed Marker");
        auto& markerRect = marker.AddComponent<UIRectTransformComponent>();
        markerRect.m_AnchoredPosition.x = 48.0f;
        const UUID indicatorsId = indicators.GetUUID();
        const UUID statusId = status.GetUUID();
        const UUID hudId = AddScript("Kestrel.UI.KestrelHud");
        const UUID probeId = AddScript("Kestrel.UI.NativeHudSeamProbe");
        ASSERT_TRUE(StartScript(hudId));
        Ref<ScriptInstance> probe = StartScript(probeId);
        ASSERT_TRUE(probe);
        Clock::Ensure(*m_Scene).StepBudgetMicroseconds = 0;
        RunFrames(1);
        constexpr u64 kMinute = 60;
        {
            KestrelClockComponent& clock = *Clock::Find(*m_Scene);
            clock.ElementaryTicks = true;
            const u32 budget = clock.MaxInstantsPerStep;
            clock.MaxInstantsPerStep = 1;
            Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ clock.State.Now + 3 * kMinute, 0, 0 });
            RunFrames(1);
            EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Advancing at maximum rate");
            EXPECT_GT(markerRect.m_AnchoredPosition.x, 1000.0f) << "maximum-rate advance does not underline Pause";
            clock.ElementaryTicks = false;
            clock.MaxInstantsPerStep = budget;
            ASSERT_TRUE(RunUntilStopped(*m_Scene, k60Hz));
        }
        for (u32 speed = 0; speed <= Clock::kMaxSpeed; ++speed)
        {
            SCOPED_TRACE(speed);
            KestrelClockComponent& clock = *Clock::Find(*m_Scene);
            const u64 target = clock.State.Now + kMinute;
            AdvanceTo(*m_Scene, target, speed, k60Hz);
            EXPECT_EQ(clock.State.Now, target);
            EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Stopped: target reached");
            const u64 due = target + kMinute;
            (void)Clock::Schedule(clock.State, due, ClockEventClass::Alert, 17);
            AdvanceTo(*m_Scene, 0, speed, k60Hz, ClockEventBit(ClockEventClass::Alert));
            EXPECT_EQ(clock.State.Now, due);
            EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Stopped: resort alert");
            if (speed != 0)
                EXPECT_EQ(probe->GetFieldValue<i32>("LastRunningSpeed"), static_cast<i32>(speed));
        }

        const auto savedIndicators = indicators.GetComponent<UITextComponent>().m_Text;
        const u64 savedNow = Clock::Now(*m_Scene);
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        AdvanceTo(*m_Scene, savedNow + 3600, 2, k60Hz);
        EXPECT_NE(indicators.GetComponent<UITextComponent>().m_Text, savedIndicators);
        probe.Reset();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        auto restoredIndicators = m_Scene->TryGetEntityWithUUID(indicatorsId);
        auto restoredStatus = m_Scene->TryGetEntityWithUUID(statusId);
        ASSERT_TRUE(restoredIndicators && restoredStatus);
        // The headless script fixture starts C# directly. The live host
        // re-creates the same script instances when it restarts the restored scene.
        ASSERT_TRUE(StartScript(hudId));
        probe = StartScript(probeId);
        ASSERT_TRUE(probe);
        RunFrames(1);
        EXPECT_EQ(Clock::Now(*m_Scene), savedNow);
        EXPECT_EQ(restoredIndicators->GetComponent<UITextComponent>().m_Text, savedIndicators);
        EXPECT_EQ(restoredStatus->GetComponent<UITextComponent>().m_Text, "Stopped: resort alert");
        EXPECT_EQ(probe->GetFieldValue<i32>("LastRunningSpeed"), 5);
        probe->SetFieldValue<bool>("Resume", true);
        RunFrames(2);
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.Speed, 5u);
        EXPECT_EQ(restoredStatus->GetComponent<UITextComponent>().m_Text, "Speed 5");

        // Watching (#2182), an advance that stops says why, and resuming goes back to it.
        Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 });
        RunFrames(2);
        EXPECT_EQ(restoredStatus->GetComponent<UITextComponent>().m_Text, "Watch");
        AdvanceTo(*m_Scene, Clock::Now(*m_Scene) + kMinute, 0, k60Hz);
        EXPECT_EQ(restoredStatus->GetComponent<UITextComponent>().m_Text, "Stopped: target reached");
        EXPECT_EQ(probe->GetFieldValue<i32>("LastRunningSpeed"), static_cast<i32>(Clock::kWatchSpeed));
        probe->SetFieldValue<bool>("Resume", true);
        RunFrames(2);
        EXPECT_EQ(Clock::Find(*m_Scene)->Pacing.Speed, Clock::kWatchSpeed);
        EXPECT_EQ(restoredStatus->GetComponent<UITextComponent>().m_Text, "Watch");
    }

    // A widget hidden when the game was saved is saved at its parked position. The
    // HUD instance a load creates must still be able to show it at its authored one.
    TEST_F(KestrelHudScript, AWidgetSavedWhileHiddenCanBeShownAfterALoad)
    {
        Entity widget = m_Scene->CreateEntity("Parked Widget");
        auto& rect = widget.AddComponent<UIRectTransformComponent>();
        rect.m_AnchoredPosition = { -444.0f + 100000.0f, 48.0f }; // WidgetVisibility's ParkedOffset
        Ref<ScriptInstance> probe = StartScript(AddScript("Kestrel.UI.NativeHudSeamProbe"));
        ASSERT_TRUE(probe);
        probe->SetFieldValue<bool>("ShowParkedWidget", true);
        RunFrames(1);
        EXPECT_FLOAT_EQ(widget.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x, -444.0f);
        EXPECT_FLOAT_EQ(widget.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.y, 48.0f);
    }

    // #1995, D-14: the advance dialog sends one Kestrel.AdvanceTo, nothing else,
    // and that command stops on the same simulated instant with the HUD and in a
    // headless scene at every speed. OloServer replays the same bytes
    // (KestrelFixture.EditorRecordsAdvanceBytesForOloServer).
    TEST_F(KestrelHudScript, TheAdvanceDialogStopsWhereTheHeadlessClockStopsAtEverySpeed)
    {
        Entity status = MakeLabel("HUD Clock");
        Entity feed = MakeLabel("Feed Text 0");
        ASSERT_TRUE(StartScript(AddScript("Kestrel.UI.KestrelHud")));
        Ref<ScriptInstance> probe = StartScript(AddScript("Kestrel.UI.NativeHudSeamProbe"));
        ASSERT_TRUE(probe);
        KestrelClockComponent& clock = Clock::Ensure(*m_Scene);
        clock.StepBudgetMicroseconds = 0;
        Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        RunFrames(1);
        ASSERT_EQ(clock.State.Now, 0u);
        const u32 commandsBefore = static_cast<u32>(m_Scene->GetGameState().Commands.GetPendingCount());

        probe->SetFieldValue<i32>("AdvanceDays", 6); // after tomorrow: a date in a week
        probe->SetFieldValue<i32>("AdvanceStopBits", static_cast<i32>(kHudAdvanceStopMask));
        probe->SetFieldValue<bool>("AdvanceGo", true);
        RunFrames(1);
        EXPECT_EQ(m_Scene->GetGameState().Commands.GetPendingCount(), commandsBefore + 1u) << "Go sends one command";
        EXPECT_FALSE(clock.Pacing.Advancing) << "the UI starts nothing itself; the clock applies the command on its tick";
        // One instant per step for the frame that applies it, so the advance is
        // seen running before it reaches its stop.
        const u32 budget = clock.MaxInstantsPerStep;
        clock.ElementaryTicks = true;
        clock.MaxInstantsPerStep = 1;
        RunFrames(1);
        clock.ElementaryTicks = false;
        clock.MaxInstantsPerStep = budget;
        ASSERT_TRUE(clock.Pacing.Advancing);
        EXPECT_EQ(clock.Pacing.AdvanceTarget, kHudAdvanceTarget) << "the morning seven days on";
        EXPECT_EQ(clock.Pacing.AdvanceStopMask, kHudAdvanceStopMask) << "exactly the ticked stop conditions";
        EXPECT_EQ(clock.Pacing.AdvanceSpeed, 0u);
        ASSERT_TRUE(RunUntilStopped(*m_Scene, k60Hz));
        const ClockStopReport hud = clock.Pacing.LastStop;
        EXPECT_EQ(hud.Reason, ClockStopReason::Event);
        EXPECT_EQ(hud.EventClass, ClockEventClass::LiftsClose);
        EXPECT_EQ(hud.At, kHudAdvanceStop);
        RunFrames(1);
        EXPECT_EQ(status.GetComponent<UITextComponent>().m_Text, "Stopped: lifts closed") << "the stop names its cause";

        for (u32 speed = 0; speed <= Clock::kMaxSpeed; ++speed)
        {
            SCOPED_TRACE(speed);
            Ref<Scene> headless = NewScene();
            Submit(*headless, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            headless->OnUpdateRuntime(Timestep{ k60Hz });
            AdvanceTo(*headless, kHudAdvanceTarget, speed, 0.1f, kHudAdvanceStopMask); // at speed 1 a day is hours of real time
            const ClockStopReport& stop = Clock::Find(*headless)->Pacing.LastStop;
            EXPECT_EQ(stop.Reason, hud.Reason);
            EXPECT_EQ(stop.EventClass, hud.EventClass);
            EXPECT_EQ(stop.At, hud.At);
            EXPECT_EQ(Clock::Now(*headless), clock.State.Now);
        }

        // A request the clock refuses comes back with the clock's own reason.
        probe->SetFieldValue<bool>("AdvanceToNow", true);
        RunFrames(2);
        EXPECT_TRUE(feed.GetComponent<UITextComponent>().m_Text.starts_with("Advance refused: the target, simulated second 59400, is not in the future"))
            << feed.GetComponent<UITextComponent>().m_Text;
        EXPECT_FALSE(clock.Pacing.Advancing);
    }

    // Esc closes the HUD's open panel first, and the pause menu takes only an Esc no panel
    // consumed (#1759): the real KestrelHud script consumes it through the C# binding
    // Input.ConsumeKeyPress, and the app shell asks Input::TakeUnconsumedTickPress.
    TEST_F(KestrelHudScript, AnEscapeThatClosesTheAdvanceDialogNeverReachesThePauseMenu)
    {
        struct ResetInputGuard
        {
            ~ResetInputGuard()
            {
                SyntheticInput::Reset();
                Input::Update();
                Input::EndScriptTick();
                Input::DiscardPendingKeyPresses();
            }
        } resetInput;
        Ref<ScriptInstance> hud = StartScript(AddScript("Kestrel.UI.KestrelHud"));
        ASSERT_TRUE(hud);
        Clock::Ensure(*m_Scene).StepBudgetMicroseconds = 0;
        Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
        RunFrames(1);

        // The dialog opens from a click on the HUD's Advance button; open it the way that
        // click does, on the live instance.
        MonoObject* instance = hud->GetManagedObject();
        ASSERT_NE(instance, nullptr);
        MonoClass* hudClass = mono_object_get_class(instance);
        MonoClassField* advanceField = mono_class_get_field_from_name(hudClass, "m_Advance");
        MonoClassField* viewField = mono_class_get_field_from_name(hudClass, "m_View");
        ASSERT_NE(advanceField, nullptr);
        ASSERT_NE(viewField, nullptr);
        MonoObject* advance = nullptr;
        MonoObject* view = nullptr;
        mono_field_get_value(instance, advanceField, &advance);
        mono_field_get_value(instance, viewField, &view);
        ASSERT_NE(advance, nullptr);
        ASSERT_NE(view, nullptr);
        MonoClass* dialogClass = mono_object_get_class(advance);
        MonoMethod* open = mono_class_get_method_from_name(dialogClass, "Open", 1);
        MonoMethod* isOpen = mono_class_get_method_from_name(dialogClass, "get_IsOpen", 0);
        ASSERT_NE(open, nullptr);
        ASSERT_NE(isOpen, nullptr);
        const auto dialogOpen = [&]
        {
            MonoObject* exception = nullptr;
            MonoObject* boxed = mono_runtime_invoke(isOpen, advance, nullptr, &exception);
            EXPECT_EQ(exception, nullptr);
            return boxed && *static_cast<bool*>(mono_object_unbox(boxed));
        };

        // One Esc tap through one simulation step; whether the pause menu may take it after.
        SyntheticInput::Reset();
        Input::Update();
        Input::EndScriptTick();
        Input::DiscardPendingKeyPresses();
        const auto tapReachesThePauseMenu = [&]
        {
            Input::OnKeyAction(Key::Escape, true);
            Input::OnKeyAction(Key::Escape, false);
            Input::Update();
            RunFrames(1);
            return Input::TakeUnconsumedTickPress(Key::Escape);
        };

        EXPECT_TRUE(tapReachesThePauseMenu()) << "with no panel open, Esc is the pause menu's";

        void* args[] = { view };
        MonoObject* exception = nullptr;
        (void)mono_runtime_invoke(open, advance, args, &exception);
        ASSERT_EQ(exception, nullptr);
        ASSERT_TRUE(dialogOpen());

        EXPECT_FALSE(tapReachesThePauseMenu()) << "the HUD consumed the Esc that closed its dialog";
        EXPECT_FALSE(dialogOpen()) << "that Esc closed the dialog";
        EXPECT_TRUE(tapReachesThePauseMenu()) << "a consumption ends with its step: the next Esc is the pause menu's";
    }

    // #2071: switching themes updates live UIPanelComponent, UIButtonComponent,
    // UITextComponent (colour + bundled font + heading size + tracking), and a panel's
    // layout metrics across HUD panels with no restart; also pins the Resort button's
    // open and closed states and a disabled selected row's legibility.
    TEST_F(KestrelHudScript, ThemeSwapRestylesLiveHudWidgetsAndFontsWithoutRestart)
    {
        Entity bar = m_Scene->CreateEntity("HUD Bar");
        bar.AddComponent<UIPanelComponent>();
        Entity indicators = MakeLabel("HUD Indicators");
        Entity speedMarker = m_Scene->CreateEntity("Speed Marker");
        speedMarker.AddComponent<UIPanelComponent>();
        Entity liftTitle = MakeLabel("Lift Title");
        Entity speedBtn0 = m_Scene->CreateEntity("Speed Button 0");
        speedBtn0.AddComponent<UIButtonComponent>();
        Entity resortPanel = m_Scene->CreateEntity("Resort Panel");
        resortPanel.AddComponent<UIPanelComponent>();
        resortPanel.AddComponent<UIRectTransformComponent>();
        Entity resortTitle = MakeLabel("Resort Title");
        resortTitle.GetComponent<UITextComponent>().m_FontSize = 12.0f;
        resortTitle.AddComponent<UIRectTransformComponent>();
        Entity resortName = MakeLabel("Resort Name 0");
        resortName.AddComponent<UIRectTransformComponent>();
        Entity resortText = MakeLabel("Resort Text 0");
        resortText.AddComponent<UIRectTransformComponent>();
        Entity resortButton = m_Scene->CreateEntity("Resort Button");
        resortButton.AddComponent<UIButtonComponent>();
        MakeLabel("Resort Button Label");

        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        MonoMethod* applyPreset = themeChecks.GetMethod("ApplyPreset", 1);
        ASSERT_NE(applyPreset, nullptr);
        MonoMethod* setResortPanelOpen = themeChecks.GetMethod("SetResortPanelOpen", 1);
        ASSERT_NE(setResortPanelOpen, nullptr);
        const auto openResort = [&](bool open)
        {
            void* arg = &open;
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, setResortPanelOpen, &arg, &threw);
            ASSERT_FALSE(threw);
        };
        MonoMethod* styleDisabledSelectedRow = themeChecks.GetMethod("StyleDisabledSelectedRow", 2);
        ASSERT_NE(styleDisabledSelectedRow, nullptr);
        MonoMethod* styleBadgeGlyph = themeChecks.GetMethod("StyleBadgeGlyph", 2);
        ASSERT_NE(styleBadgeGlyph, nullptr);
        auto setTheme = [&](i32 id)
        {
            void* arg = &id;
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, applyPreset, &arg, &threw);
            ASSERT_FALSE(threw);
        };
        struct RestoreDefaultTheme
        {
            std::function<void()> Fn;
            ~RestoreDefaultTheme()
            {
                if (Fn)
                    Fn();
            }
        } restore{ [&]
                   { setTheme(1); } };

        Entity hudEntity = m_Scene->CreateEntity("Kestrel HUD");
        hudEntity.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        ASSERT_TRUE(StartScript(hudEntity.GetUUID()));
        // Force a known theme regardless of any local developer preference file on disk.
        setTheme(0);
        RunFrames(1);

        // Direction 3 — Glacier Instrument
        const glm::vec4 glacierBg = bar.GetComponent<UIPanelComponent>().m_BackgroundColor;
        const glm::vec4 glacierText = indicators.GetComponent<UITextComponent>().m_Color;
        const glm::vec4 glacierAccent = speedMarker.GetComponent<UIPanelComponent>().m_BackgroundColor;
        EXPECT_LT(glacierBg.r, 0.15f);
        EXPECT_GT(glacierText.r, 0.85f);
        EXPECT_GT(glacierAccent.b, 0.80f);
        ASSERT_TRUE(liftTitle.GetComponent<UITextComponent>().m_FontAsset);
        EXPECT_NE(liftTitle.GetComponent<UITextComponent>().m_FontAsset->GetPath().find("OpenSans-SemiBold"), std::string::npos);
        ASSERT_TRUE(indicators.GetComponent<UITextComponent>().m_FontAsset);
        EXPECT_NE(indicators.GetComponent<UITextComponent>().m_FontAsset->GetPath().find("Roboto-Medium"), std::string::npos);
        // KestrelChrome.Title: the heading token (17 mockup px) plus 2, at 1280/1920 canvas units per px,
        // times the 1.2 that makes an engine em render as large as the mockup's CSS pixels.
        EXPECT_NEAR(resortTitle.GetComponent<UITextComponent>().m_FontSize, (17.0f + 2.0f) * 1280.0f / 1920.0f * 1.2f, 1e-3f);

        // BadgeGlyph selects per-tone ink so Caution (2) and Good (1) badges stay >= 3:1 over Glacier's bright fills.
        Entity badgeGlyphProbe = MakeLabel("Badge Glyph Probe");
        auto styleBadge = [&](i32 tone)
        {
            MonoString* nameArg = ScriptEngine::CreateString("Badge Glyph Probe");
            i32 toneArg = tone;
            void* args[2] = { nameArg, &toneArg };
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, styleBadgeGlyph, args, &threw);
            ASSERT_FALSE(threw);
        };
        ASSERT_NO_FATAL_FAILURE(styleBadge(2)); // Caution
        EXPECT_LT(badgeGlyphProbe.GetComponent<UITextComponent>().m_Color.r, 0.20f)
            << "Glacier Caution badge glyph must use dark ink";
        ASSERT_NO_FATAL_FAILURE(styleBadge(1)); // Good
        EXPECT_LT(badgeGlyphProbe.GetComponent<UITextComponent>().m_Color.r, 0.20f)
            << "Glacier Good badge glyph must use dark ink";
        ASSERT_NO_FATAL_FAILURE(styleBadge(0)); // Neutral
        EXPECT_GT(badgeGlyphProbe.GetComponent<UITextComponent>().m_Color.r, 0.85f)
            << "Glacier Neutral badge glyph must use light ink";

        // The Resort button shows that its panel is open, and is as it was once it is closed.
        const glm::vec4 closedFill = resortButton.GetComponent<UIButtonComponent>().m_NormalColor;
        ASSERT_NO_FATAL_FAILURE(openResort(true));
        RunFrames(1);
        EXPECT_GT(glm::length(resortButton.GetComponent<UIButtonComponent>().m_NormalColor - closedFill), 0.05f);
        EXPECT_EQ(resortName.GetComponent<UITextComponent>().m_Text, "Satisfaction");
        const f32 glacierNameX = resortName.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x;
        const f32 glacierPanelH = resortPanel.GetComponent<UIRectTransformComponent>().m_SizeDelta.y;
        EXPECT_NEAR(glacierNameX, 14.0f, 1e-3f);
        ASSERT_NO_FATAL_FAILURE(openResort(false));
        EXPECT_LT(glm::length(resortButton.GetComponent<UIButtonComponent>().m_NormalColor - closedFill), 1e-3f);
        ASSERT_NO_FATAL_FAILURE(openResort(true));

        // Direction 1 — Alpine Enamel (cream signs + dark ink + Alpine cobalt + Barlow Semi Condensed, #2095)
        setTheme(1);
        RunFrames(1);
        const glm::vec4 enamelBg = bar.GetComponent<UIPanelComponent>().m_BackgroundColor;
        const glm::vec4 enamelText = indicators.GetComponent<UITextComponent>().m_Color;
        const glm::vec4 enamelAccent = speedMarker.GetComponent<UIPanelComponent>().m_BackgroundColor;
        EXPECT_GT(enamelBg.r, 0.90f);
        EXPECT_LT(enamelText.r, 0.20f);
        EXPECT_GT(enamelAccent.b, 0.45f);
        EXPECT_LT(enamelAccent.r, 0.20f);
        EXPECT_NE(liftTitle.GetComponent<UITextComponent>().m_FontAsset->GetPath().find("BarlowSemiCondensed-Bold"), std::string::npos);
        // Its parts are cut, not rounded: a notched board, and nothing of it left on the way back.
        EXPECT_EQ(resortPanel.GetComponent<UIPanelComponent>().m_Outline, UIOutline::Notched);
        EXPECT_EQ(resortButton.GetComponent<UIButtonComponent>().m_Outline, UIOutline::ArrowRight);
        EXPECT_GT(resortButton.GetComponent<UIButtonComponent>().m_Sheen, 0.0f);
        // The chosen sign darkens while pressed, so its cream ink stays legible.
        EXPECT_LT(resortButton.GetComponent<UIButtonComponent>().m_PressedColor.g, resortButton.GetComponent<UIButtonComponent>().m_NormalColor.g)
            << "active toggle pressed fill must stay legible under ActiveText in Alpine Enamel";
        // The form's own margins: 20 mockup px, and its own height.
        EXPECT_NEAR(resortName.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x, 20.0f / 1.5f, 1e-3f);
        EXPECT_GT(std::abs(resortPanel.GetComponent<UIRectTransformComponent>().m_SizeDelta.y - glacierPanelH), 1.0f);

        // A selected non-interactable row in Alpine Enamel must keep dark readable ink on pale DisabledFill.
        {
            Entity disabledBtn = m_Scene->CreateEntity("Disabled Build Row");
            disabledBtn.AddComponent<UIButtonComponent>();
            Entity disabledLbl = MakeLabel("Disabled Build Row Label");
            MonoString* btnName = ScriptEngine::CreateString("Disabled Build Row");
            MonoString* lblName = ScriptEngine::CreateString("Disabled Build Row Label");
            void* args[2] = { btnName, lblName };
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, styleDisabledSelectedRow, args, &threw);
            ASSERT_FALSE(threw);
            EXPECT_LT(disabledLbl.GetComponent<UITextComponent>().m_Color.r, 0.25f)
                << "disabled selected row must not receive near-white ActiveText on Alpine's pale DisabledFill";
        }

        // Direction 2 — Timber & Brass (larch boards + cream lettering + brass + Vollkorn, #2095)
        setTheme(2);
        RunFrames(1);
        const UIPanelComponent timberBeam = bar.GetComponent<UIPanelComponent>();
        const glm::vec4 timberText = indicators.GetComponent<UITextComponent>().m_Color;
        const glm::vec4 timberAccent = speedMarker.GetComponent<UIPanelComponent>().m_BackgroundColor;
        // A bar without its parts (this scene has no date) is a plain board with a scalloped edge. The wood's
        // texture brings its colour; without one the fill is its average.
        EXPECT_EQ(timberBeam.m_Outline, UIOutline::Scalloped);
        if (timberBeam.m_BackgroundTexture)
        {
            EXPECT_GT(timberBeam.m_TextureTile, 0.0f);
            EXPECT_GT(timberBeam.m_BackgroundColor.r, 0.99f) << "a tinted fill would darken the wood's own colour";
        }
        else
        {
            EXPECT_GT(timberBeam.m_BackgroundColor.r, timberBeam.m_BackgroundColor.b);
            EXPECT_LT(timberBeam.m_BackgroundColor.r, 0.25f);
        }
        EXPECT_GT(timberText.r, 0.90f);
        EXPECT_GT(timberAccent.r, 0.70f);
        EXPECT_GT(timberAccent.g, 0.55f);
        EXPECT_NE(liftTitle.GetComponent<UITextComponent>().m_FontAsset->GetPath().find("Vollkorn-Bold"), std::string::npos);
        EXPECT_EQ(resortPanel.GetComponent<UIPanelComponent>().m_Outline, UIOutline::Scalloped) << "the sign's cut does not outlive its theme";
        ASSERT_NO_FATAL_FAILURE(styleBadge(2)); // Caution in Timber & Brass
        EXPECT_LT(badgeGlyphProbe.GetComponent<UITextComponent>().m_Color.r, 0.20f)
            << "Timber & Brass Caution badge glyph must use dark ink";
    }

    // #2071: idle KestrelBuildDock frames must not re-run ApplyStyle/ApplyFont, and
    // UITextComponent.SetFont's loaded-font fast path must preserve the loaded font on
    // repeated relative paths without falsely matching bare unresolvable filenames.
    TEST_F(KestrelHudScript, IdleBuildDockSkipsFontRestyleAndSetFontFastPathValidatesBoundaries)
    {
        Entity dock = m_Scene->CreateEntity("Build Dock");
        dock.AddComponent<UIPanelComponent>();
        dock.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelBuildDock";
        Entity dockTab = m_Scene->CreateEntity("Build Tab 0");
        dockTab.AddComponent<UIButtonComponent>();
        Entity dockTabLabel = MakeLabel("Build Tab Label 0");

        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        MonoMethod* applyPreset = themeChecks.GetMethod("ApplyPreset", 1);
        ASSERT_NE(applyPreset, nullptr);
        MonoMethod* assertSetFontResult = themeChecks.GetMethod("AssertSetFontResult", 3);
        ASSERT_NE(assertSetFontResult, nullptr);

        auto setTheme = [&](i32 id)
        {
            void* arg = &id;
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, applyPreset, &arg, &threw);
            ASSERT_FALSE(threw);
        };
        struct RestoreDefaultTheme
        {
            std::function<void()> Fn;
            ~RestoreDefaultTheme()
            {
                if (Fn)
                    Fn();
            }
        } restore{ [&]
                   { setTheme(1); } };

        setTheme(0);
        ASSERT_TRUE(StartScript(dock.GetUUID()));
        RunFrames(1);

        auto& labelText = dockTabLabel.GetComponent<UITextComponent>();
        ASSERT_TRUE(labelText.m_FontAsset);
        const Font* initialFont = labelText.m_FontAsset.Raw();
        EXPECT_NE(labelText.m_FontAsset->GetPath().find("OpenSans-Regular"), std::string::npos);

        // Clear the native font handle and step several idle frames: if ApplyStyle ran
        // every frame it would immediately reload OpenSans-Regular.
        labelText.m_FontAsset.Reset();
        RunFrames(5);
        EXPECT_FALSE(labelText.m_FontAsset) << "idle dock frames must not re-invoke ApplyStyle / ApplyFont";

        // Switching themes restyles the dock's labels.
        setTheme(1);
        RunFrames(1);
        ASSERT_TRUE(labelText.m_FontAsset);
        EXPECT_NE(labelText.m_FontAsset->GetPath().find("BarlowSemiCondensed-Medium"), std::string::npos);
        const Ref<Font> signFont = labelText.m_FontAsset;
        EXPECT_NE(signFont.Raw(), initialFont);

        // Fast path: re-applying the same relative path (including Windows backslash/case
        // variation) succeeds and retains the exact Font instance; a bare unresolvable
        // filename must NOT falsely match the loaded path.
        auto checkSetFont = [&](const char* path, bool expectOk)
        {
            MonoString* entityName = ScriptEngine::CreateString("Build Tab Label 0");
            MonoString* fontPath = ScriptEngine::CreateString(path);
            bool expected = expectOk;
            void* args[3] = { entityName, fontPath, &expected };
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, assertSetFontResult, args, &threw);
            EXPECT_FALSE(threw) << "path=" << path << " expectOk=" << expectOk;
        };

        checkSetFont("assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Medium.ttf", true);
        EXPECT_EQ(labelText.m_FontAsset.Raw(), signFont.Raw());
#ifdef OLO_PLATFORM_WINDOWS
        checkSetFont("ASSETS\\FONTS\\BARLOW-SEMI-CONDENSED\\barlowsemicondensed-medium.ttf", true);
        EXPECT_EQ(labelText.m_FontAsset.Raw(), signFont.Raw());
#endif
        checkSetFont("BarlowSemiCondensed-Medium.ttf", false);
        checkSetFont("assets/fonts/barlow-semi-condensed/NoSuchFont.ttf", false);
        EXPECT_EQ(labelText.m_FontAsset.Raw(), signFont.Raw()) << "failed SetFont must leave existing font intact";

        // Suffix collision: a different file with the same trailing path segments must NOT
        // short-circuit the fast path when requesting the real bundled font.
        {
            const std::filesystem::path altDir = FreshTempDir("set-font-suffix") / "assets" / "fonts" / "barlow-semi-condensed";
            std::error_code ec;
            std::filesystem::create_directories(altDir, ec);
            ASSERT_FALSE(ec);
            const std::filesystem::path altFont = altDir / "BarlowSemiCondensed-Medium.ttf";
            const std::filesystem::path otherSrc = RepositoryRoot() / "OloEditor" / "assets" / "fonts" / "vollkorn" / "Vollkorn-Bold.ttf";
            ASSERT_TRUE(std::filesystem::copy_file(otherSrc, altFont, std::filesystem::copy_options::overwrite_existing, ec)) << ec.message();

            const std::string altFontStr = altFont.string();
            checkSetFont(altFontStr.c_str(), true);
            ASSERT_TRUE(labelText.m_FontAsset);
            EXPECT_NE(labelText.m_FontAsset.Raw(), signFont.Raw());
            EXPECT_NE(labelText.m_FontAsset->GetPath(), signFont->GetPath());

            checkSetFont("assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Medium.ttf", true);
            EXPECT_EQ(labelText.m_FontAsset.Raw(), signFont.Raw())
                << "requesting assets/fonts/barlow-semi-condensed/BarlowSemiCondensed-Medium.ttf must resolve to the bundled file, not match an external suffix";
            EXPECT_EQ(labelText.m_FontAsset->GetPath(), signFont->GetPath());
        }

        // Default-font failure: SetFont("") when Font::GetDefault() cannot load must preserve the current font.
        {
            const std::filesystem::path originalCwd = std::filesystem::current_path();
            const std::filesystem::path isolatedCwd = FreshTempDir("missing-default-font") / "a" / "b";
            std::error_code ec;
            std::filesystem::create_directories(isolatedCwd, ec);
            ASSERT_FALSE(ec);
            struct RestoreCwdAndDefaultFont
            {
                std::filesystem::path PrevCwd;
                ~RestoreCwdAndDefaultFont()
                {
                    std::error_code ignored;
                    std::filesystem::current_path(PrevCwd, ignored);
                    Font::ShutdownDefault();
                }
            } guard{ originalCwd };

            std::filesystem::current_path(isolatedCwd, ec);
            ASSERT_FALSE(ec);
            Font::ShutdownDefault();

            checkSetFont("", false);
            EXPECT_EQ(labelText.m_FontAsset.Raw(), signFont.Raw())
                << "failed default-font lookup must not clobber an existing loaded font with an unloaded sentinel";
        }

        // Stale entity handle: GetFont/SetFont on a destroyed entity must return empty/false without asserting.
        {
            MonoMethod* captureText = themeChecks.GetMethod("CaptureTextComponent", 1);
            ASSERT_NE(captureText, nullptr);
            MonoMethod* assertStaleSafe = themeChecks.GetMethod("AssertCapturedTextStaleSafe", 1);
            ASSERT_NE(assertStaleSafe, nullptr);

            Entity ephemeral = MakeLabel("Ephemeral Font Label");
            MonoString* ephName = ScriptEngine::CreateString("Ephemeral Font Label");
            void* capArgs[1] = { ephName };
            bool threw = false;
            (void)themeChecks.InvokeMethod(nullptr, captureText, capArgs, &threw);
            ASSERT_FALSE(threw);

            m_Scene->DestroyEntity(ephemeral);

            MonoString* fontArg = ScriptEngine::CreateString("assets/fonts/roboto/Roboto-Regular.ttf");
            void* staleArgs[1] = { fontArg };
            (void)themeChecks.InvokeMethod(nullptr, assertStaleSafe, staleArgs, &threw);
            EXPECT_FALSE(threw) << "GetFont/SetFont on a destroyed entity must not assert";
        }
    }

    // Two branches gave new things in one scene the same numbers; the text merged without a conflict, and a whole card was not drawn.
    TEST(KestrelSceneFiles, NoNumberIsGivenTwice)
    {
        u32 scenes = 0;
        for (const auto& entry : std::filesystem::directory_iterator(ProjectDirectory() / "Assets" / "Scenes"))
        {
            if (entry.path().extension() != ".olo")
                continue;
            ++scenes;
            std::ifstream file(entry.path());
            std::set<std::string> numbers;
            for (std::string line; std::getline(file, line);)
            {
                if (line.starts_with("  - Entity: "))
                    EXPECT_TRUE(numbers.insert(line).second) << entry.path().filename().string() << line;
            }
            EXPECT_FALSE(numbers.empty()) << entry.path().filename().string();
        }
        EXPECT_GT(scenes, 0u);
    }

    TEST(KestrelStartSceneUiOrder, PanelsDrawUnderTheirLabelsAcrossSaveAndSidecarReload)
    {
        const std::filesystem::path src = ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo";
        const std::filesystem::path tempDir = FreshTempDir("ui-order");
        const std::filesystem::path copyPath = tempDir / "KestrelStart.olo";
        const std::filesystem::path savedPath = tempDir / "KestrelStartSaved.olo";
        std::filesystem::copy_file(src, copyPath, std::filesystem::copy_options::overwrite_existing);

        // What draws under what is the UI draw order (#2077: canvas sort order, then hierarchy),
        // which must survive the sidecar and an editor save whatever handles and UUIDs come out.
        auto checkOrder = [](Scene& scene, const char* phase)
        {
            UILayoutSystem::ResolveLayout(scene, 1920, 1080);
            TArray<entt::entity> order;
            UILayoutSystem::CollectDrawOrder(scene, order);
            auto position = [&](const char* name) -> i32
            {
                std::optional<Entity> entity = scene.FindEntityByName(name);
                if (!entity)
                    return -1;
                for (i32 i = 0; i < order.Num(); ++i)
                    if (order[i] == static_cast<entt::entity>(*entity))
                        return i;
                return -1;
            };
            // Each pair: the first draws under the second.
            const std::pair<const char*, const char*> under[] = {
                { "Build Readout", "Build Status" },
                { "Build Card", "Build Card Title" },
                { "Build Card", "Build Card Value 0" },
                { "Build Card", "Build Card Problem" },
                { "Undo Button", "Undo Button Icon" },
                { "Legend Swatch 0", "Legend Pattern 0" },
                { "Lift Panel", "Lift Status Card" },
                { "Lift Status Card", "Lift Summary" },
                { "Lift Status Card", "Lift Progress" },
                { "Lift Panel", "Lift Queue" },
                { "Lift Queue", "Lift Queue Bar 0" },
                { "Lift Queue", "Lift Queue Why" },
                { "Speed Track", "Speed Button 3" },
                { "Build Row Tile 0", "Build Row Icon 0" },
                { "Build Tab Strip", "Build Tab 0" },
                { "Lift Panel", "Resort Panel" },
                { "Route Notice", "Resort Panel" },
                // The parts of a theme with a form (#2095): plates under their words, the chosen tool's
                // mark under its arm, the fade over the scrolling middle.
                { "HUD Plate 0", "HUD Date" },
                { "HUD Plate 1", "HUD Funds" },
                { "HUD Clock Face", "HUD Clock Hours" },
                { "HUD Clock Tick 0", "HUD Clock Minutes" },
                { "Rail Pole", "Dock Build" },
                { "Rail Mark 0", "Dock Build" },
                { "Rail Mark 2", "Dock Guests" },
                { "Lift Panel Plate", "Lift Title" },
                { "Lift Panel Badge", "Lift Panel Badge Icon" },
                { "Lift Queue Why", "Lift Panel Fade" },
                { "Lift Panel Fade", "Lift Panel More" },
                { "Build Row Mark 1", "Build Row 0" },
                { "Finance Cell 17 3", "Finance Panel Fade" },
                { "Problem Sign 0", "Problem Number 0" },
                { "Problems Button", "Problems Badge" },
            };
            for (const auto& [below, above] : under)
            {
                const i32 b = position(below), a = position(above);
                ASSERT_GE(b, 0) << phase << ": " << below << " is not drawn";
                ASSERT_GE(a, 0) << phase << ": " << above << " is not drawn";
                EXPECT_LT(b, a) << phase << ": " << below << " must draw under " << above;
            }
        };

        // 1. YAML load (writes .scenebin sidecar).
        auto first = Scene::Create();
        ASSERT_TRUE(SceneSerializer(first).Deserialize(copyPath));
        ASSERT_NO_FATAL_FAILURE(checkOrder(*first, "yaml-load"));

        // 2. Binary sidecar reload.
        auto sidecar = Scene::Create();
        ASSERT_TRUE(SceneSerializer(sidecar).Deserialize(copyPath));
        ASSERT_NO_FATAL_FAILURE(checkOrder(*sidecar, "scenebin-reload"));

        // 3. Editor save (UUID-sorted YAML) -> reload -> sidecar reload.
        ASSERT_TRUE(SceneSerializer(first).Serialize(savedPath));
        auto savedYaml = Scene::Create();
        ASSERT_TRUE(SceneSerializer(savedYaml).Deserialize(savedPath));
        ASSERT_NO_FATAL_FAILURE(checkOrder(*savedYaml, "saved-yaml-load"));
        auto savedSidecar = Scene::Create();
        ASSERT_TRUE(SceneSerializer(savedSidecar).Deserialize(savedPath));
        ASSERT_NO_FATAL_FAILURE(checkOrder(*savedSidecar, "saved-scenebin-reload"));
    }
#endif
} // namespace Kestrel::Tests
