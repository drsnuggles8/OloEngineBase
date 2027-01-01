// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Operated lifts (issue #1743): rated capacity per type under a saturated queue,
// throughput by skill mix (G-07), the construction lifecycle and staffing gates,
// the operating day, running costs in the ledger, the published view, refusals,
// save/load and the digest. The replay of lift commands at every speed is a
// scenario of the invariance suite in KestrelReplayTest.cpp; scale is
// KestrelLiftsScaleTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Lifts/KestrelLiftWind.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"
#if OLO_ENABLE_CSHARP_SCRIPTING
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"
#endif

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace L = Lifts;

    namespace
    {
        constexpr u64 kTerrainId = 18743001;
        constexpr u64 kSiteId = 18743002;
        constexpr u64 kHour = 3'600;
        // The worlds start at 00:00 on Monday 6 January 1958: inside the ski
        // season, and late enough for every 1950-65 lift type.
        constexpr i32 kStartYear = 1958;
        constexpr i64 kHourlyWage = 500; // Economy.olocontent, 5 whole units

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return static_cast<u64>(hour) * kHour + static_cast<u64>(minute) * 60;
        }

        template<typename T>
        GameCommandReceipt Submit(Scene& scene, std::string_view command, const T& payload)
        {
            return scene.GetGameState().Commands.Submit(scene, command, payload);
        }

        template<typename T>
        void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        // A refusal at submission: nothing changes, and the reason says why in words.
        template<typename T>
        void ExpectRefused(Scene& scene, std::string_view command, const T& payload, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        i64 ContentInteger(std::string_view id, std::string_view field)
        {
            const auto content = GameModuleHost::GetActiveContent();
            const auto* definition = content && content->Database ? content->Database->Find(id) : nullptr;
            EXPECT_NE(definition, nullptr) << id;
            return definition ? definition->GetInteger(field).value_or(-1) : -1;
        }

        void RunUntil(Scene& scene, u64 when)
        {
            // Speed 0: as fast as the step budget allows (none in these worlds).
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // A site in a world that starts on
        // 6 January `year`, with every lift technology of the year researched
        // and, unless `staffed` is false, the test-only staffing fixture policy.
        // The calendar a world starts with: 6 January, the default tick and hours.
        struct CalendarSetup
        {
            u32 Month = 1;
            u32 Day = 6;
            u32 TickSeconds = 60;
            u32 OpenMinute = 8 * 60 + 30;
            u32 CloseMinute = 16 * 60 + 30;
        };

        void StartWorld(Scene& scene, i32 year = kStartYear, bool staffed = true, const CalendarSetup& calendar = {})
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(kTerrainId), "Buildable Ground");
            // Flat and 8 km square: room for each lift's whole line (#1990).
            auto& ground = terrain.AddComponent<TerrainComponent>();
            ground.m_WorldSizeX = 8192.0f;
            ground.m_WorldSizeZ = 8192.0f;
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Construction Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 1'000'000;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = year;
            clock.StartMonth = calendar.Month;
            clock.StartDay = calendar.Day;
            clock.TickSeconds = calendar.TickSeconds;
            clock.LiftsOpenMinute = calendar.OpenMinute;
            clock.LiftsCloseMinute = calendar.CloseMinute;
            scene.PrepareNewGameWorld({});
            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.State.Now = 0;
            started.DriveTimeOfDay = false;
            started.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            if (year >= 1958)
            {
                for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
                    Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(tech), ContentInteger(tech, "ResearchCost") });
            }
            if (staffed)
                Apply(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
        }

        // The lift's construction record (#1990): a straight line of the lift's type
        // and length in station slot `slot` (lines 25 m apart on the flat parcel),
        // priced by the module's quote, tested and, unless `open` is false, opened.
        // Registration then names the same type, length and (flat) rise.
        u64 BuildStation(Scene& scene, u32 slot, bool open = true, std::string_view type = "kestrel.lift.rope_tow", u32 length = 800)
        {
            const f32 x = 20.0f + 25.0f * static_cast<f32>(slot);
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 20.0f + static_cast<f32>(length) } };
            auto lift = C::ShapeAt(C::Kind::Lift, ContentRef::FromId(type), 0, line, kLiftCorridor);
            lift.QuotedCost = C::QuotePlacement(scene, lift).Cost;
            Apply(scene, C::kPlace, lift);
            const u64 object = C::Find(scene)->Records.Last().Id;
            Apply(scene, C::kTest, C::ObjectCommand{ object });
            if (open)
            {
                // The test run takes the site's TestDurationSeconds (#1850), reached
                // at the first tick at or after it.
                const u64 tick = Clock::Find(scene)->TickSeconds;
                const u64 ready = Clock::Now(scene) + C::Find(scene)->TestDurationSeconds;
                RunUntil(scene, (ready + tick - 1) / tick * tick);
                Apply(scene, C::kOpen, C::ObjectCommand{ object });
            }
            return object;
        }

        // The lift's line in the piste network: two stations and the directed segment.
        void AddLine(Scene& scene, u64 segment)
        {
            using namespace PisteNetwork;
            const Id bottom = segment * 2;
            const i32 x = static_cast<i32>(segment) * 2'000;
            Apply(scene, kEditNode, Node{ bottom, { x, 0 }, NodeKind::LiftStation });
            Apply(scene, kEditNode, Node{ bottom + 1, { x, 100'000 }, NodeKind::LiftStation });
            // Travel time and the riders the line holds are the network's own figures.
            Apply(scene, kEditLift, Link{ segment, bottom, bottom + 1, 300, 200 });
        }

        L::RegisterLiftCommand Registration(u64 segment, std::string_view type, u64 object, u32 length = 800)
        {
            return { segment, ContentRef::FromId(type), object, length, 0 };
        }

        // A lift of `type` on segment `segment`, built in station slot `slot`.
        u64 AddLift(Scene& scene, u64 segment, std::string_view type, u32 slot, bool open = true)
        {
            const u64 object = BuildStation(scene, slot, open, type);
            AddLine(scene, segment);
            Apply(scene, L::kRegisterCommand, Registration(segment, type, object));
            return object;
        }

        const L::Lift& LiftOf(const Scene& scene, u64 segment)
        {
            const auto* lifts = L::Find(scene);
            const L::Lift* lift = lifts ? L::FindLift(*lifts, segment) : nullptr;
            EXPECT_NE(lift, nullptr) << segment;
            static const L::Lift s_None;
            return lift ? *lift : s_None;
        }

        Ledger::Money Balance(const Scene& scene, Ledger::Account account)
        {
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, C::kBook) : nullptr;
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, account) : -1;
        }

        // One published column of one lift's row, or ~0 when the lift has no row.
        template<typename T>
        T Published(Scene& scene, u64 segment, std::string_view column)
        {
            const auto& views = scene.GetGameState().Views;
            const auto ids = views.GetColumn<u64>(L::kView, "LiftId");
            for (sizet row = 0; row < ids.size(); ++row)
            {
                if (ids[row] == segment)
                    return views.GetColumn<T>(L::kView, column)[row];
            }
            ADD_FAILURE() << "lift " << segment << " has no row in " << L::kView;
            return static_cast<T>(~0ull);
        }

        constexpr std::array<std::string_view, 4> kTypes = { "kestrel.lift.rope_tow", "kestrel.lift.t_bar", "kestrel.lift.single_chair",
                                                             "kestrel.lift.double_chair" };
    } // namespace

    using KestrelLifts = KestrelSceneTest;

    // Acceptance: each 1950-65 type delivers its rated hourly capacity within 5 %
    // under a saturated queue. Experts only, so the skill disruption takes no seat.
    TEST_F(KestrelLifts, RatedCapacityEachTypeDeliversItsRatedHourlyCapacityUnderASaturatedQueue)
    {
        StartWorld(*m_Scene);
        for (u32 i = 0; i < kTypes.size(); ++i)
        {
            AddLift(*m_Scene, 10 + i, kTypes[i], i);
            const auto rated = static_cast<u32>(ContentInteger(kTypes[i], "RatedCapacity"));
            Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 10 + i, rated * 3, 0, 0 });
        }

        // An hour of warm-up fills the queues; the next hour is measured.
        RunUntil(*m_Scene, At(9, 30));
        std::array<u64, kTypes.size()> before{};
        for (u32 i = 0; i < kTypes.size(); ++i)
            before[i] = LiftOf(*m_Scene, 10 + i).BoardedToday;
        RunUntil(*m_Scene, At(10, 30));

        for (u32 i = 0; i < kTypes.size(); ++i)
        {
            const L::Lift& lift = LiftOf(*m_Scene, 10 + i);
            const auto rated = static_cast<f64>(ContentInteger(kTypes[i], "RatedCapacity"));
            const u64 hour = lift.BoardedToday - before[i];
            EXPECT_GT(lift.QueueLength(), rated) << kTypes[i] << ": the queue stays saturated";
            EXPECT_NEAR(static_cast<f64>(hour), rated, rated * 0.05) << kTypes[i];
            EXPECT_EQ(lift.SeatsMissedToday, 0u) << kTypes[i] << ": experts take every seat";
            EXPECT_EQ(Published<u32>(*m_Scene, 10 + i, "RatedPerHour"), static_cast<u32>(rated));
            EXPECT_EQ(Published<u32>(*m_Scene, 10 + i, "ActualPerHour"), hour) << "the view's last 60 minutes are the measured hour";
            EXPECT_EQ(Published<u32>(*m_Scene, 10 + i, "State"), static_cast<u32>(L::LiftState::Running));
            RecordProperty(std::string(kTypes[i]), std::format("{} riders in an hour, rated {}", hour, rated));
        }

        // The panel's words for that queue (#1861), and for the same one once nobody joins it:
        // the wait is still over an hour, and no longer a sign of too many riders.
        auto flow = GuestFlow::ReadLift(*m_Scene, 10);
        ASSERT_TRUE(flow);
        EXPECT_EQ(flow->Joined, flow->RatedPerHour * 3 / 12) << "five minutes of the demand";
        EXPECT_EQ(flow->Boarded, flow->RatedPerHour / 12) << "and of the lift";
        EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Full);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 10, 0, 0, 0 });
        RunUntil(*m_Scene, At(10, 35));
        flow = GuestFlow::ReadLift(*m_Scene, 10);
        ASSERT_TRUE(flow);
        EXPECT_EQ(flow->Joined, 0u);
        EXPECT_EQ(flow->Boarded, flow->RatedPerHour / 12);
        EXPECT_GT(flow->WaitSeconds, kHour);
        EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Clearing) << GuestFlow::DescribeQueue(*flow);
        EXPECT_EQ(GuestFlow::DescribeRemedy(*flow), "");
    }

    // Boardings are kept per minute, and a 30 s tick ends inside one: a queue's arrivals and its
    // boardings are counted over the same time all the same (#1861).
    TEST_F(KestrelLifts, AQueuesArrivalsAndBoardingsAreCountedOverTheSameTimeInsideAMinute)
    {
        CalendarSetup calendar;
        calendar.TickSeconds = 30;
        StartWorld(*m_Scene, kStartYear, true, calendar);
        AddLift(*m_Scene, 10, "kestrel.lift.rope_tow", 0);
        const auto rated = static_cast<u32>(ContentInteger("kestrel.lift.rope_tow", "RatedCapacity"));
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 10, rated * 3, 0, 0 });
        RunUntil(*m_Scene, At(10));
        // 78 arrive for each 100 the tow takes: getting shorter, whichever second it is read at.
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 10, rated * 78 / 100, 0, 0 });
        for (const u64 second : { 0u, 30u })
        {
            RunUntil(*m_Scene, At(10, 30) + second);
            const auto flow = GuestFlow::ReadLift(*m_Scene, 10);
            ASSERT_TRUE(flow);
            EXPECT_EQ(flow->TrendSeconds, 300 + second);
            EXPECT_EQ(flow->Boarded, rated * (300 + second) / kHour) << "at " << second << " s";
            EXPECT_NEAR(flow->Joined, 0.78 * flow->Boarded, 1.0) << "at " << second << " s";
            EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Clearing) << GuestFlow::DescribeQueue(*flow);
        }
    }

    // The machine's own figure agrees with the catalogue: spacing and rope speed
    // deliver the rated capacity, so the content cannot drift from what it claims.
    TEST(KestrelLiftsContent, RatedCapacityEveryTypesMachineDeliversItsCatalogueFigure)
    {
        const auto content = GameModuleHost::GetActiveContent();
        ASSERT_TRUE(content && content->Database);
        const auto types = content->Database->GetDefinitions(Content::kLiftType);
        ASSERT_EQ(types.Num(), static_cast<i32>(kTypes.size()));
        for (const ContentDefinition* type : types)
        {
            const auto machine = L::MachineOf(*type);
            ASSERT_TRUE(machine) << type->Id.ToView();
            const auto rated = static_cast<f64>(machine->RatedPerHour);
            EXPECT_NEAR(static_cast<f64>(L::MachineCapacityPerHour(*machine)), rated, rated * 0.05) << type->Id.ToView();
            EXPECT_EQ(machine->LoadingPercent[static_cast<u32>(L::Skill::Expert)], 100u) << "an expert never misses a seat";
        }
    }

    // Acceptance: throughput by skill mix (G-07). Beginners miss seats at the
    // type's loading share; a mixed queue's throughput is the rated capacity over
    // the seats its riders need; switching the disruption off restores it.
    TEST_F(KestrelLifts, ThroughputFollowsTheSkillMixOfTheQueue)
    {
        StartWorld(*m_Scene);
        struct Mix
        {
            u16 Beginners;
            u16 Intermediates;
        };
        constexpr std::array<Mix, 4> kMixes = { Mix{ 0, 0 }, Mix{ 100, 0 }, Mix{ 0, 100 }, Mix{ 50, 0 } };
        const f64 rated = static_cast<f64>(ContentInteger("kestrel.lift.t_bar", "RatedCapacity"));
        const f64 beginner = static_cast<f64>(ContentInteger("kestrel.lift.t_bar", "BeginnerLoading")) / 100.0;
        const f64 intermediate = static_cast<f64>(ContentInteger("kestrel.lift.t_bar", "IntermediateLoading")) / 100.0;
        for (u32 i = 0; i < kMixes.size(); ++i)
        {
            AddLift(*m_Scene, 20 + i, "kestrel.lift.t_bar", i);
            Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 20 + i, static_cast<u32>(rated) * 3, kMixes[i].Beginners, kMixes[i].Intermediates });
        }

        const auto measure = [&](u64 from, u64 to)
        {
            RunUntil(*m_Scene, from);
            std::array<u64, kMixes.size()> before{};
            for (u32 i = 0; i < kMixes.size(); ++i)
                before[i] = LiftOf(*m_Scene, 20 + i).BoardedToday;
            RunUntil(*m_Scene, to);
            std::array<f64, kMixes.size()> perHour{};
            for (u32 i = 0; i < kMixes.size(); ++i)
                perHour[i] = static_cast<f64>(LiftOf(*m_Scene, 20 + i).BoardedToday - before[i]) * kHour / static_cast<f64>(to - from);
            return perHour;
        };

        const auto disrupted = measure(At(9, 30), At(10, 30));
        // Seats per rider are 1 / share; the hour's riders are its seats over that.
        const std::array<f64, 4> expected = { rated, rated * beginner, rated * intermediate, rated / (0.5 / beginner + 0.5) };
        for (u32 i = 0; i < kMixes.size(); ++i)
        {
            EXPECT_NEAR(disrupted[i], expected[i], rated * 0.02) << "mix " << i;
            RecordProperty(std::format("mix_{}_{}_beginners_{}_intermediates", i, kMixes[i].Beginners, kMixes[i].Intermediates),
                           std::format("{:.0f} riders an hour, expected {:.0f}", disrupted[i], expected[i]));
        }
        EXPECT_LT(disrupted[1], disrupted[3]);
        EXPECT_LT(disrupted[3], disrupted[0]);
        EXPECT_GT(LiftOf(*m_Scene, 21).SeatsMissedToday, 0u);
        EXPECT_EQ(Published<u64>(*m_Scene, 21, "SeatsMissedToday"), LiftOf(*m_Scene, 21).SeatsMissedToday);
        EXPECT_GT(Published<u32>(*m_Scene, 21, "QueueBeginners"), 0u);
        EXPECT_GT(Published<u32>(*m_Scene, 21, "WaitSeconds"), Published<u32>(*m_Scene, 20, "WaitSeconds") / 2)
            << "a queue of beginners waits longer per rider";
        // The share of seats they miss is what the panel explains the queue with (#1861).
        auto flow = GuestFlow::ReadLift(*m_Scene, 21);
        ASSERT_TRUE(flow);
        EXPECT_NEAR(rated * (1.0 - flow->MissedPercent / 100.0), disrupted[1], rated * 0.02);
        EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Loading);

        // G-07's toggle: the player switches the disruption off.
        Apply(*m_Scene, L::kSetLoadingDisruptionCommand, L::LoadingDisruptionCommand{ 0, 0 });
        const auto smooth = measure(At(11), At(12));
        for (u32 i = 0; i < kMixes.size(); ++i)
            EXPECT_NEAR(smooth[i], rated, rated * 0.02) << "mix " << i << " without the disruption";
        flow = GuestFlow::ReadLift(*m_Scene, 21);
        ASSERT_TRUE(flow);
        EXPECT_GT(LiftOf(*m_Scene, 21).SeatsMissedToday * 20, LiftOf(*m_Scene, 21).SeatsOfferedToday) << "the morning's misses still count today";
        EXPECT_EQ(flow->MissedPercent, 0u);
        EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Full) << "loading no longer holds the lift back: " << GuestFlow::DescribeQueue(*flow);
    }

    // The seats a queue will miss are its type's loading share to the percent, down to the
    // 5 % from which the panel names loading as the cause (#1861).
    TEST_F(KestrelLifts, AQueuesMissedSeatsAreItsTypesLoadingShare)
    {
        StartWorld(*m_Scene);
        u32 fives = 0;
        for (u32 i = 0; i < kTypes.size() * 2; ++i)
        {
            const std::string_view type = kTypes[i / 2];
            const bool beginners = i % 2 == 0;
            AddLift(*m_Scene, 80 + i, type, i);
            Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 80 + i, 3'000, static_cast<u16>(beginners ? 100 : 0), static_cast<u16>(beginners ? 0 : 100) });
        }
        RunUntil(*m_Scene, At(8, 40));
        for (u32 i = 0; i < kTypes.size() * 2; ++i)
        {
            const auto missed = static_cast<u32>(100 - ContentInteger(kTypes[i / 2], i % 2 == 0 ? "BeginnerLoading" : "IntermediateLoading"));
            ASSERT_GT(LiftOf(*m_Scene, 80 + i).QueueLength(), 0u);
            EXPECT_EQ(L::QueueMissedPercent(*m_Scene, LiftOf(*m_Scene, 80 + i)), missed) << kTypes[i / 2];
            fives += missed == 5 ? 1u : 0u;
        }
        EXPECT_GT(fives, 0u) << "a type sits right on the threshold";
    }

    // Acceptance (#1850): a yellow lift takes no public riders. It runs its test
    // empty, nobody may join, and it costs nothing beyond the test expense; once
    // the test ends it opens by itself and carries riders.
    TEST_F(KestrelLifts, AYellowLiftTakesNoPublicRiders)
    {
        StartWorld(*m_Scene, kStartYear, false);
        // The test reaches into the opening hours: it ends a minute after ten.
        m_Scene->TryGetEntityWithUUID(UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().TestDurationSeconds = static_cast<u32>(At(10, 1) - Clock::Now(*m_Scene));
        const u64 object = AddLift(*m_Scene, 30, "kestrel.lift.t_bar", 0, false);
        ASSERT_EQ(C::QueryAvailability(*m_Scene, object)->Status, C::Lifecycle::Yellow);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 30, 2'000, 30, 30 });
        const Ledger::Money energy = Balance(*m_Scene, Ledger::Account::Energy);
        const Ledger::Money maintenance = Balance(*m_Scene, Ledger::Account::Maintenance);

        RunUntil(*m_Scene, At(10));
        const L::Lift& yellow = LiftOf(*m_Scene, 30);
        EXPECT_EQ(yellow.QueueLength(), 0u);
        EXPECT_EQ(Published<u32>(*m_Scene, 30, "Staff"), 0u);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), 0);
        EXPECT_EQ(yellow.BoardedToday, 0u);
        EXPECT_EQ(Published<u32>(*m_Scene, 30, "State"), static_cast<u32>(L::LiftState::TestRun));
        EXPECT_EQ(Published<u32>(*m_Scene, 30, "Cause"), static_cast<u32>(L::StopCause::TestRun));
        std::string reason;
        EXPECT_FALSE(L::Join(*m_Scene, 30, 7, L::Skill::Expert, &reason));
        EXPECT_EQ(reason, L::Describe(L::StopCause::TestRun));
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Energy), energy);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Maintenance), maintenance);

        RunUntil(*m_Scene, At(10, 30));
        EXPECT_EQ(C::QueryAvailability(*m_Scene, object)->Status, C::Lifecycle::Green) << "it opens by itself after its test";
        EXPECT_GT(LiftOf(*m_Scene, 30).BoardedToday, 0u);
        EXPECT_EQ(Published<u32>(*m_Scene, 30, "State"), static_cast<u32>(L::LiftState::Running));
        EXPECT_TRUE(L::Join(*m_Scene, 30, 7, L::Skill::Expert, &reason)) << reason;
    }

    // Acceptance (#1844): running costs post to the ledger, balanced, as Energy
    // and Maintenance at the type's hourly rates, by the minute, exactly.
    TEST_F(KestrelLifts, RunningCostsPostBalancedToTheLedgerByTheMinute)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 40, "kestrel.lift.t_bar", 0);
        RunUntil(*m_Scene, At(8, 30));
        const Ledger::Money energy = Balance(*m_Scene, Ledger::Account::Energy);
        const Ledger::Money maintenance = Balance(*m_Scene, Ledger::Account::Maintenance);
        const Ledger::Money cash = Balance(*m_Scene, Ledger::Account::Cash);
        EXPECT_EQ(LiftOf(*m_Scene, 40).CostToday, 0) << "nothing runs before the lifts open";

        // Ninety minutes: a running lift costs its hourly rates whether or not it carries anyone.
        RunUntil(*m_Scene, At(10));
        const i64 energyPerHour = ContentInteger("kestrel.lift.t_bar", "EnergyCostPerHour");
        const i64 maintenancePerHour = ContentInteger("kestrel.lift.t_bar", "MaintenanceCostPerHour");
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Energy) - energy, energyPerHour * 3 / 2);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Maintenance) - maintenance, maintenancePerHour * 3 / 2);
        EXPECT_EQ(cash - Balance(*m_Scene, Ledger::Account::Cash), (energyPerHour + maintenancePerHour) * 3 / 2);
        EXPECT_EQ(LiftOf(*m_Scene, 40).CostToday, (energyPerHour + maintenancePerHour) * 3 / 2);
        EXPECT_EQ(Published<i64>(*m_Scene, 40, "CostToday"), (energyPerHour + maintenancePerHour) * 3 / 2);
        EXPECT_EQ(Published<i64>(*m_Scene, 40, "CostPerHour"), energyPerHour + maintenancePerHour);
        EXPECT_EQ(Published<u32>(*m_Scene, 40, "PowerWatts"), 75'000u) << "the T-bar's drive";
        // 800 m at 3 m/s, rounded up, and the T-bar's 4 s to get clear of the top.
        EXPECT_EQ(Published<u32>(*m_Scene, 40, "RideSeconds"), 267u + 4u);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
        const auto month = Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, { kStartYear, 1 });
        EXPECT_EQ(month.Flow(Ledger::Account::Energy), Balance(*m_Scene, Ledger::Account::Energy)) << "January's own expense";
        // The engineering stands a tower every 80 m (the T-bar's longest span) on
        // the flat parcel: nine between the stations (#1741).
        const auto line = C::LiftLineOf(*m_Scene, LiftOf(*m_Scene, 40).ConstructionObject);
        ASSERT_TRUE(line.has_value());
        EXPECT_EQ(line->TowerCount(), 9u);
        EXPECT_EQ(month.Capex, ContentInteger("kestrel.lift.t_bar", "BaseCost") + 800 * ContentInteger("kestrel.lift.t_bar", "CostPerMetre") +
                                   9 * ContentInteger("kestrel.lift.t_bar", "CostPerTower") +
                                   (206 + 4746) * ContentInteger("kestrel.work.clear", "UnitCost"))
            << "the lift record's capex, BaseCost, 800 m of line, its towers and forest at its stations (206 m2) and line (4746 m2); running cost is never capex";

        // A whole day: the lift stops at 16:30 and costs nothing after.
        RunUntil(*m_Scene, At(23));
        EXPECT_EQ(LiftOf(*m_Scene, 40).CostToday, (energyPerHour + maintenancePerHour) * 8);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelLifts, NewSandboxHiresOperatorsAndPaysOnlyForService)
    {
        StartWorld(*m_Scene, kStartYear, false);
        AddLift(*m_Scene, 50, "kestrel.lift.rope_tow", 0);
        const auto& views = m_Scene->GetGameState().Views;
        ASSERT_EQ(L::Find(*m_Scene)->Staffing, L::StaffingPolicy::Required);
        RunUntil(*m_Scene, At(8, 30));
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), 0);
        EXPECT_EQ(Published<u32>(*m_Scene, 50, "Staff"), 1u);
        EXPECT_EQ(views.GetColumn<u32>(L::kPolicyView, "Hired")[0], 1u);
        EXPECT_EQ(views.GetColumn<u32>(L::kPolicyView, "OnDuty")[0], 1u);
        EXPECT_EQ(Published<u32>(*m_Scene, 50, "State"), static_cast<u32>(L::LiftState::Running));
        const auto report = [&]
        { return Ledger::MonthSummary(*Ledger::Find(*m_Scene), C::kBook, { kStartYear, 1 }); };
        const auto before = report();
        const auto cash = Balance(*m_Scene, Ledger::Account::Cash);
        RunUntil(*m_Scene, At(8, 31));
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), kHourlyWage / 60);
        EXPECT_EQ(L::Find(*m_Scene)->WageRemainder, kHourlyWage * 60 % kHour);
        RunUntil(*m_Scene, At(9, 30));
        const auto after = report();
        EXPECT_EQ(after.Flow(Ledger::Account::Wages), kHourlyWage);
        const i64 spent = LiftOf(*m_Scene, 50).CostToday + kHourlyWage;
        EXPECT_EQ(after.OperatingExpenses - before.OperatingExpenses, spent);
        EXPECT_EQ(before.NetProfit - after.NetProfit, spent);
        EXPECT_EQ(before.NetCashFlow - after.NetCashFlow, spent);
        EXPECT_EQ(cash - Balance(*m_Scene, Ledger::Account::Cash), spent);
        RunUntil(*m_Scene, At(23));
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), 8 * kHourlyWage);
        EXPECT_EQ(views.GetColumn<u32>(L::kPolicyView, "OnDuty")[0], 0u);
        EXPECT_EQ(Ledger::CheckInvariants(*Ledger::Find(*m_Scene)), "");
    }

    TEST_F(KestrelLifts, LimitedPoolFollowsEligibleIdsAndFixtureDoesNotHire)
    {
        StartWorld(*m_Scene, kStartYear, false);
        AddLift(*m_Scene, 52, "kestrel.lift.rope_tow", 0);
        const auto first = AddLift(*m_Scene, 51, "kestrel.lift.rope_tow", 1);
        RunUntil(*m_Scene, At(9));
        const auto automatic = StateDigest::Compute(*m_Scene);
        const auto limit = [&](u32 value)
        { Apply(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ value }); };
        ExpectRefused(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ L::kMaxLifts + 1 }, "limit");
        limit(1);
        EXPECT_NE(StateDigest::Compute(*m_Scene), automatic);
        EXPECT_EQ(Published<u32>(*m_Scene, 51, "Staff"), 1u);
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "Staff"), 0u);
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "Cause"), static_cast<u32>(L::StopCause::NoOperators));
        std::string reason;
        EXPECT_FALSE(L::Join(*m_Scene, 52, 1, L::Skill::Expert, &reason));
        EXPECT_EQ(reason, L::Describe(L::StopCause::NoOperators));
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ first, 1, 0 });
        EXPECT_EQ(Published<u32>(*m_Scene, 51, "Cause"), static_cast<u32>(L::StopCause::TemporaryClosure));
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "Staff"), 1u);
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ first, 0, 0 });
        EXPECT_EQ(Published<u32>(*m_Scene, 51, "Staff"), 1u);
        Apply(*m_Scene, L::kRemoveCommand, L::RemoveLiftCommand{ 51 });
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "Staff"), 1u);
        limit(0);
        const auto wages = Balance(*m_Scene, Ledger::Account::Wages);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 52, 500, 0, 0 });
        RunUntil(*m_Scene, At(10));
        EXPECT_EQ(LiftOf(*m_Scene, 52).BoardedToday, 0u);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), wages);
        Apply(*m_Scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
        RunUntil(*m_Scene, At(11));
        EXPECT_GT(LiftOf(*m_Scene, 52).BoardedToday, 0u);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), wages);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetColumn<u32>(L::kPolicyView, "Staffing")[0], static_cast<u32>(L::StaffingPolicy::FixtureSatisfied));
        Apply(*m_Scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 0, 0 });
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "Cause"), static_cast<u32>(L::StopCause::NoOperators));
        RunUntil(*m_Scene, At(11, 1));
        EXPECT_EQ(LiftOf(*m_Scene, 52).OnLine(), 0u);
        EXPECT_EQ(LiftOf(*m_Scene, 52).QueueLength(), 0u);
        limit(L::kMaxLifts);
        EXPECT_EQ(Published<u32>(*m_Scene, 52, "State"), static_cast<u32>(L::LiftState::Running));
    }

    TEST_F(KestrelLifts, UnpaidShiftStopsMonthCloseAndRetriesOnceAcrossSave)
    {
        StartWorld(*m_Scene, kStartYear, false, { .Month = 1, .Day = 31 });
        AddLift(*m_Scene, 53, "kestrel.lift.rope_tow", 0);
        RunUntil(*m_Scene, At(8, 30));
        auto& ledger = *Ledger::Find(*m_Scene);
        const auto repaired = ledger;
        constexpr Ledger::LedgerMonth january{ kStartYear, 1 };
        ASSERT_EQ(Ledger::CloseThrough(ledger, january), Ledger::PostingError::None);
        RunUntil(*m_Scene, At(8, 31));
        EXPECT_EQ(L::Find(*m_Scene)->UnpostedWages, kHourlyWage / 60);
        Apply(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ 0 });
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        for (auto scene : { m_Scene, restored })
        {
            EXPECT_EQ(L::StatusOf(*scene, LiftOf(*scene, 53)).Cause, L::StopCause::NoOperators);
            RunUntil(*scene, At(24));
            EXPECT_EQ(Clock::Find(*scene)->Pacing.LastStop.Reason, ClockStopReason::MonthCloseFailed);
            EXPECT_EQ(Balance(*scene, Ledger::Account::Wages), 0);
            *Ledger::Find(*scene) = repaired;
            RunUntil(*scene, At(25));
            const auto& books = *Ledger::Find(*scene);
            EXPECT_EQ(L::Find(*scene)->UnpostedWages, 0);
            const auto closed = Ledger::MonthSummary(books, C::kBook, january);
            const auto next = Ledger::MonthSummary(books, C::kBook, { kStartYear, 2 });
            EXPECT_EQ(closed.Flow(Ledger::Account::Wages), kHourlyWage / 60);
            EXPECT_EQ(closed.Flow(Ledger::Account::Energy), ContentInteger("kestrel.lift.rope_tow", "EnergyCostPerHour") / 60);
            EXPECT_EQ(closed.Flow(Ledger::Account::Maintenance), ContentInteger("kestrel.lift.rope_tow", "MaintenanceCostPerHour") / 60);
            EXPECT_EQ(next.Flow(Ledger::Account::Wages), 0);
            EXPECT_EQ(next.Flow(Ledger::Account::Energy), 0);
            EXPECT_EQ(next.Flow(Ledger::Account::Maintenance), 0);
            EXPECT_EQ(Ledger::CheckInvariants(books), "");
        }
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    TEST_F(KestrelLifts, PartialShiftAndActiveRidersSurviveUntilTheFinancialYearTurns)
    {
        StartWorld(*m_Scene, kStartYear, false, { .Month = 4, .Day = 14 });
        AddLift(*m_Scene, 54, "kestrel.lift.rope_tow", 0);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 54, 600, 0, 0 });
        Apply(*m_Scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ 1 });
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_GT(LiftOf(*m_Scene, 54).OnLine(), 0u);
        ASSERT_GT(L::Find(*m_Scene)->WageRemainder, 0u);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        for (auto scene : { m_Scene, restored })
        {
            RunUntil(*scene, At(10, 30));
            EXPECT_EQ(Balance(*scene, Ledger::Account::Wages), 2 * kHourlyWage);
            RunUntil(*scene, At(24));
            const i64 wages = Balance(*scene, Ledger::Account::Wages);
            EXPECT_GE(wages, 8 * kHourlyWage);
            EXPECT_EQ(L::StatusOf(*scene, LiftOf(*scene, 54)).Cause, L::StopCause::OutOfSeason);
            RunUntil(*scene, 17 * kSecondsPerDay + kHour);
            const auto& ledger = *Ledger::Find(*scene);
            EXPECT_EQ(Balance(*scene, Ledger::Account::Wages), wages);
            EXPECT_EQ(Ledger::YearSummary(ledger, C::kBook, kStartYear - 1).Flow(Ledger::Account::Wages), wages);
            EXPECT_EQ(Ledger::YearSummary(ledger, C::kBook, kStartYear).Flow(Ledger::Account::Wages), 0);
        }
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    // The operating day: at closing time the queue closes to newcomers, the lift
    // serves the riders already in it and stops once its line is empty. Every
    // rider who boarded arrives; nobody is turned away.
    TEST_F(KestrelLifts, AtClosingTimeTheLiftServesItsQueueAndThenStops)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 60, "kestrel.lift.t_bar", 0);
        AddLift(*m_Scene, 61, "kestrel.lift.rope_tow", 1);
        const auto rated = static_cast<u32>(ContentInteger("kestrel.lift.t_bar", "RatedCapacity"));
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 60, rated * 6 / 5, 20, 40 });

        RunUntil(*m_Scene, At(8, 29));
        EXPECT_EQ(LiftOf(*m_Scene, 60).QueueLength(), 0u) << "nobody queues before the lifts open";
        EXPECT_EQ(Published<u32>(*m_Scene, 60, "Cause"), static_cast<u32>(L::StopCause::AfterHours));
        // A rope tow takes one rider every six seconds: 110 now, 100 when the lifts close, whose
        // last boards ten minutes later to the second.
        RunUntil(*m_Scene, At(16, 29));
        for (u64 rider = 0; rider < 110; ++rider)
            ASSERT_TRUE(L::Join(*m_Scene, 61, 1'000'000 + rider, L::Skill::Expert));
        RunUntil(*m_Scene, At(16, 30));
        ASSERT_EQ(LiftOf(*m_Scene, 61).QueueLength(), 100u);
        EXPECT_EQ(Published<u32>(*m_Scene, 61, "State"), static_cast<u32>(L::LiftState::Closing));
        EXPECT_EQ(Published<u32>(*m_Scene, 61, "WaitSeconds"), 600u);
        EXPECT_FALSE(GuestFlow::WaitsTooLong(*GuestFlow::ReadLift(*m_Scene, 61)));
        const u64 joined = L::Find(*m_Scene)->NextTestRider;
        ASSERT_GT(LiftOf(*m_Scene, 60).QueueLength(), 0u);
        RunUntil(*m_Scene, At(16, 45));
        EXPECT_EQ(L::Find(*m_Scene)->NextTestRider, joined) << "the queue is closed to newcomers";
        EXPECT_EQ(Published<u32>(*m_Scene, 60, "State"), static_cast<u32>(L::LiftState::Closing));
        // Those left still wait, and the view, the overlay and the sign say how long (#1861).
        const auto flow = GuestFlow::ReadLift(*m_Scene, 60);
        ASSERT_TRUE(flow);
        EXPECT_TRUE(GuestFlow::WaitsTooLong(*flow)) << flow->Waiting << " waiting, " << flow->WaitSeconds << " s";
        EXPECT_EQ(Published<u32>(*m_Scene, 60, "WaitSeconds"), flow->WaitSeconds);
        EXPECT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::NotServing);
        EXPECT_EQ(LiftOf(*m_Scene, 61).QueueLength(), 0u) << "the tow's last rider is up";
        EXPECT_EQ(Published<u32>(*m_Scene, 61, "WaitSeconds"), 0u);

        RunUntil(*m_Scene, At(23));
        const L::Lift& lift = LiftOf(*m_Scene, 60);
        EXPECT_EQ(lift.QueueLength(), 0u);
        EXPECT_EQ(lift.OnLine(), 0u);
        EXPECT_EQ(lift.TurnedAwayToday, 0u);
        EXPECT_EQ(lift.BoardedToday, lift.DeliveredToday);
        EXPECT_EQ(lift.BoardedToday, joined - 1);
        EXPECT_GT(lift.CostToday, (ContentInteger("kestrel.lift.t_bar", "EnergyCostPerHour") + ContentInteger("kestrel.lift.t_bar", "MaintenanceCostPerHour")) * 8)
            << "serving the last queue costs running time past closing";
        EXPECT_EQ(Published<u32>(*m_Scene, 60, "State"), static_cast<u32>(L::LiftState::Stopped));

        // Midnight starts a new day's figures.
        RunUntil(*m_Scene, At(24, 1));
        EXPECT_EQ(LiftOf(*m_Scene, 60).BoardedToday, 0u);
        EXPECT_EQ(LiftOf(*m_Scene, 60).CostToday, 0);
    }

    // Closing a lift (red) mid-day turns its queue away and unloads its line.
    TEST_F(KestrelLifts, ClosingALiftTurnsItsQueueAwayAndUnloadsItsLine)
    {
        StartWorld(*m_Scene);
        const u64 object = AddLift(*m_Scene, 70, "kestrel.lift.double_chair", 0);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 70, 2'000, 0, 0 });
        RunUntil(*m_Scene, At(10));
        const u32 queued = LiftOf(*m_Scene, 70).QueueLength();
        const u32 riding = LiftOf(*m_Scene, 70).OnLine();
        const u64 delivered = LiftOf(*m_Scene, 70).DeliveredToday;
        ASSERT_GT(queued, 0u);
        ASSERT_GT(riding, 0u);

        Apply(*m_Scene, C::kClose, C::ObjectCommand{ object });
        EXPECT_EQ(Published<u32>(*m_Scene, 70, "Cause"), static_cast<u32>(L::StopCause::UnderConstruction));
        RunUntil(*m_Scene, At(10, 1));
        const L::Lift& lift = LiftOf(*m_Scene, 70);
        EXPECT_EQ(lift.QueueLength(), 0u);
        EXPECT_EQ(lift.OnLine(), 0u);
        EXPECT_EQ(lift.TurnedAwayToday, queued);
        EXPECT_EQ(lift.DeliveredToday, delivered + riding);
        EXPECT_EQ(Published<u32>(*m_Scene, 70, "QueueLength"), 0u);
    }

    // #1990: a lift operates as the lift its construction record built and paid
    // for. A cheap short line cannot run a long expensive lift.
    TEST_F(KestrelLifts, ALiftRegistersOnlyAsTheLiftItsRecordPaidFor)
    {
        StartWorld(*m_Scene);
        const u64 object = BuildStation(*m_Scene, 0, true, "kestrel.lift.rope_tow", 300);
        AddLine(*m_Scene, 85);
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(85, "kestrel.lift.double_chair", object, 300), "type differs");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(85, "kestrel.lift.rope_tow", object, 20'000), "300 m long");
        Apply(*m_Scene, L::kRegisterCommand, Registration(85, "kestrel.lift.rope_tow", object, 300));
        EXPECT_EQ(LiftOf(*m_Scene, 85).LengthMetres, 300u);

        // One record builds one lift, and its line is not replaced under the lift.
        AddLine(*m_Scene, 86);
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(86, "kestrel.lift.rope_tow", object, 300), "Another lift already runs");
        const std::array<glm::vec2, 2> longer{ glm::vec2{ 20.0f, 20.0f }, glm::vec2{ 20.0f, 520.0f } };
        auto replacement = C::ShapeAt(C::Kind::Lift, ContentRef::FromId("kestrel.lift.rope_tow"), 0, longer, kLiftCorridor);
        replacement.Object = object;
        replacement.QuotedCost = C::QuotePlacement(*m_Scene, replacement).Cost;
        ExpectRefused(*m_Scene, C::kModify, replacement, "A lift runs here");

        // Nor does a grading move the ground under its line, even one that names
        // the lift's record as its support.
        // The parcel's samples are 32 m apart: the ramp covers the ones beside the line.
        const std::array<glm::vec2, 4> ramp{ glm::vec2{ 1.0f, 250.0f }, glm::vec2{ 70.0f, 250.0f }, glm::vec2{ 70.0f, 340.0f },
                                             glm::vec2{ 1.0f, 340.0f } };
        auto grading = C::ShapeAt(C::Kind::Grade, ContentRef::FromId("kestrel.work.grade"), 0, ramp, 0.0f, 30.0f);
        grading.Uses.Support = object;
        ExpectRefused(*m_Scene, C::kPlace, grading, "A lift runs on this ground");
    }

    // Registration and the other commands refuse with a reason and change nothing.
    TEST_F(KestrelLifts, CommandsRefuseWhatTheWorldCannotDo)
    {
        StartWorld(*m_Scene, 1950);
        const u64 object = BuildStation(*m_Scene, 0);
        AddLine(*m_Scene, 80);
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.funicular", object), "not in this world's content");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.building.hut", object), "not in this world's content");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.t_bar", object), "Needs research");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(81, "kestrel.lift.rope_tow", object), "piste network");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", object + 99), "construction object");
        // A lift follows a lift-kind record (#1990); a hut is not one.
        Apply(*m_Scene, C::kPlace, C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), ContentInteger("kestrel.building.hut", "Cost"), 200.0f, 200.0f));
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", C::Find(*m_Scene)->Records.Last().Id), "not a lift");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", object, 0), "1 to 20000 m");
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", object, 1'500), "800 m long, rising 0 m");
        auto rising = Registration(80, "kestrel.lift.rope_tow", object);
        rising.RiseMetres = 200;
        ExpectRefused(*m_Scene, L::kRegisterCommand, rising, "must match its construction record's line");
        auto steep = Registration(80, "kestrel.lift.rope_tow", object, 300);
        steep.RiseMetres = 301;
        ExpectRefused(*m_Scene, L::kRegisterCommand, steep, "rises no more than its length");

        // A line bound to one building cannot run on another's lifecycle.
        const u64 other = BuildStation(*m_Scene, 1);
        Apply(*m_Scene, PisteNetwork::kEditNode, PisteNetwork::Node{ 900, { 0, 0 }, PisteNetwork::NodeKind::LiftStation });
        Apply(*m_Scene, PisteNetwork::kEditNode, PisteNetwork::Node{ 901, { 0, 90'000 }, PisteNetwork::NodeKind::LiftStation });
        Apply(*m_Scene, PisteNetwork::kEditLift, PisteNetwork::Link{ 82, 900, 901, 300, 200, other });
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(82, "kestrel.lift.rope_tow", object), "bound to another construction object");
        Apply(*m_Scene, L::kRegisterCommand, Registration(82, "kestrel.lift.rope_tow", other));

        Apply(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", object));
        ExpectRefused(*m_Scene, L::kRegisterCommand, Registration(80, "kestrel.lift.rope_tow", object), "already registered");
        ExpectRefused(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 81, 100, 0, 0 }, "no registered lift");
        ExpectRefused(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 80, 100, 60, 41 }, "at most 100 %");
        ExpectRefused(*m_Scene, L::kSetLoadingDisruptionCommand, L::LoadingDisruptionCommand{ 2, 0 }, "0 or 1");
        ExpectRefused(*m_Scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 5 }, "Reserved is 0");

        // A lift with riders cannot be removed; an empty one can.
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 80, 3'000, 0, 0 });
        RunUntil(*m_Scene, At(9));
        ExpectRefused(*m_Scene, L::kRemoveCommand, L::RemoveLiftCommand{ 80 }, "let it empty first");
        Apply(*m_Scene, C::kClose, C::ObjectCommand{ object });
        RunUntil(*m_Scene, At(9, 1));
        Apply(*m_Scene, L::kRemoveCommand, L::RemoveLiftCommand{ 80 });
        ASSERT_EQ(L::Find(*m_Scene)->Operated.Num(), 1);
        EXPECT_EQ(L::Find(*m_Scene)->Operated[0].Id, 82u);
        ExpectRefused(*m_Scene, L::kRemoveCommand, L::RemoveLiftCommand{ 80 }, "no registered lift");
    }

    // Removing the lift's line or its station building stops it with that cause.
    TEST_F(KestrelLifts, ALiftWhoseLineOrBuildingIsGoneStopsAndSaysWhy)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 90, "kestrel.lift.rope_tow", 0);
        RunUntil(*m_Scene, At(8, 45));
        ASSERT_EQ(Published<u32>(*m_Scene, 90, "State"), static_cast<u32>(L::LiftState::Running));
        EXPECT_EQ(Published<u32>(*m_Scene, 90, "Built"), 1u);

        // Rebinding the line to another building after registration stops the
        // lift: its own lifecycle no longer speaks for the line.
        const u64 other = BuildStation(*m_Scene, 1);
        Apply(*m_Scene, PisteNetwork::kEditLift, PisteNetwork::Link{ 90, 180, 181, 300, 200, other });
        EXPECT_EQ(Published<u32>(*m_Scene, 90, "Cause"), static_cast<u32>(L::StopCause::LineRebound));
        Apply(*m_Scene, PisteNetwork::kEditLift, PisteNetwork::Link{ 90, 180, 181, 300, 200, LiftOf(*m_Scene, 90).ConstructionObject });
        EXPECT_EQ(Published<u32>(*m_Scene, 90, "State"), static_cast<u32>(L::LiftState::Running));
        // Paused: the view follows the edit at once, not at the clock's next move.
        Apply(*m_Scene, PisteNetwork::kRemove, PisteNetwork::Removal{ 90, PisteNetwork::ElementKind::Segment });
        EXPECT_EQ(Published<u32>(*m_Scene, 90, "Cause"), static_cast<u32>(L::StopCause::NotInNetwork));
        const i64 cost = LiftOf(*m_Scene, 90).CostToday;
        RunUntil(*m_Scene, At(9));
        EXPECT_EQ(Published<u32>(*m_Scene, 90, "Cause"), static_cast<u32>(L::StopCause::NotInNetwork));
        EXPECT_EQ(LiftOf(*m_Scene, 90).CostToday, cost) << "a stopped lift costs nothing";
    }

    // Saves round-trip the lifts with their queues and riders on the line: the
    // restored world has the same digest and continues to the same state.
    TEST_F(KestrelLifts, SaveRestoresQueuesAndRidersAndContinuesWithTheSameDigest)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 100, "kestrel.lift.t_bar", 0);
        AddLift(*m_Scene, 101, "kestrel.lift.single_chair", 1);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 100, 1'500, 30, 30 });
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 101, 700, 10, 50 });
        RunUntil(*m_Scene, At(10, 17));
        ASSERT_GT(LiftOf(*m_Scene, 100).QueueLength(), 0u);
        ASSERT_GT(LiftOf(*m_Scene, 101).OnLine(), 0u);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        EXPECT_EQ(LiftOf(*restored, 100).QueueLength(), LiftOf(*m_Scene, 100).QueueLength());
        EXPECT_EQ(LiftOf(*restored, 101).OnLine(), LiftOf(*m_Scene, 101).OnLine());
        EXPECT_EQ(L::Find(*restored)->Staffing, L::StaffingPolicy::FixtureSatisfied);

        for (auto scene : { m_Scene, restored })
            RunUntil(*scene, At(13));
        EXPECT_NE(StateDigest::Compute(*restored), before);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    // The season's end stops a lift serving its last queue: like any other shut
    // gate, it turns the queue away at midnight rather than running into the
    // off-season.
    TEST_F(KestrelLifts, TheSeasonsEndTurnsTheLastQueueAway)
    {
        // The season closes at 00:00 on 15 April.
        StartWorld(*m_Scene, kStartYear, true, { .Month = 4, .Day = 14 });
        AddLift(*m_Scene, 140, "kestrel.lift.t_bar", 0);
        const auto rated = static_cast<u32>(ContentInteger("kestrel.lift.t_bar", "RatedCapacity"));
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 140, rated * 3, 0, 0 });
        RunUntil(*m_Scene, At(23));
        const u32 queued = LiftOf(*m_Scene, 140).QueueLength();
        ASSERT_GT(queued, 0u) << "still serving its last queue at 23:00";
        RunUntil(*m_Scene, At(24, 1));
        EXPECT_EQ(LiftOf(*m_Scene, 140).QueueLength(), 0u);
        EXPECT_EQ(Published<u32>(*m_Scene, 140, "State"), static_cast<u32>(L::LiftState::Stopped));
        EXPECT_EQ(Published<u32>(*m_Scene, 140, "Cause"), static_cast<u32>(L::StopCause::OutOfSeason));
        EXPECT_EQ(LiftOf(*m_Scene, 140).CostToday, 0) << "nothing runs in the off-season";
    }

    namespace
    {
        // The seconds at which the wind of a day changes what a lift does.
        struct WindyDay
        {
            u64 Slows = 0;
            u64 Stops = 0;
            u64 Starts = 0; // slower still
            u64 Calm = 0;
        };

        // Gives the world a day whose gusts blow across the lifts of AddLine and grow to `least` m/s or a
        // little more: calm in the morning, too strong for the lift `segment` around noon, calm again before the close.
        WindyDay BlowAcross(Scene& scene, u64 segment, f32 least)
        {
            Entity ground = scene.TryGetEntityWithUUID(UUID(kTerrainId)).value_or(Entity{});
            ground.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = Weather::kValleyFloorMetres;
            auto& weather = ground.AddComponent<KestrelWeatherComponent>();
            Weather::OpenDay(scene, weather, Clock::ConfigOf(*Clock::Find(scene)), 0);
            EXPECT_TRUE(weather.Normals);
            const auto machine = L::MachineOf(*GameModuleHost::GetActiveContent()->Database->Find(LiftOf(scene, segment).Type.ToView()));
            EXPECT_TRUE(machine);
            weather.Today.Station.WindDirection = weather.Today.Summit.WindDirection = 2; // to the east; the lines run north and south
            for (u32 tries = 0; machine && tries < 2'000; ++tries)
            {
                weather.Today.Station.GustMetresPerSecond = weather.Today.Summit.GustMetresPerSecond = least + 0.001f * static_cast<f32>(tries);
                WindyDay day;
                bool once = true;
                u32 before = 0;
                for (u64 at = At(8); at <= At(16, 30); at += LiftWind::kStepSeconds)
                {
                    const u32 gust = LiftWind::GustAt(scene, LiftOf(scene, segment), at);
                    const u32 level = gust >= machine->StopWind ? 2 : gust >= machine->SlowWind ? 1
                                                                                                : 0;
                    const auto note = [&](u64& when)
                    {
                        once = once && when == 0;
                        when = at;
                    };
                    if (before == 0 && level == 1)
                        note(day.Slows);
                    else if (before == 1 && level == 2)
                        note(day.Stops);
                    else if (before == 2 && level == 1)
                        note(day.Starts);
                    else if (before == 1 && level == 0)
                        note(day.Calm);
                    else if (level != before)
                        once = false;
                    before = level;
                }
                if (once && day.Slows >= At(9, 30) && day.Stops > day.Slows && day.Starts > day.Stops && day.Calm > day.Starts)
                    return day;
            }
            ADD_FAILURE() << "no such day";
            return {};
        }
    } // namespace

    // Strong wind (#1864): the lift runs slower first, and everybody on it keeps their place. Then it takes
    // nobody up any more, brings its last riders to the top and stands still, and later starts by itself.
    TEST_F(KestrelLifts, StrongWindSlowsALiftThenStopsItAndItStartsAgainByItself)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 160, "kestrel.lift.single_chair", 0);
        AddLift(*m_Scene, 161, "kestrel.lift.rope_tow", 1);
        for (const u64 lift : { 160u, 161u })
            Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ lift, 700, 0, 0 });
        const WindyDay day = BlowAcross(*m_Scene, 160, 24.0f);
        ASSERT_GT(day.Slows, 0u);

        RunUntil(*m_Scene, day.Slows);
        const L::Lift& chair = LiftOf(*m_Scene, 160);
        ASSERT_EQ(chair.SpeedPercent, 100u) << "the hour before was calm";
        const u32 fullRide = *L::RideSecondsOf(*m_Scene, chair);
        const auto last = chair.Line.Last();
        // What is drawn before the tick comes is what the tick makes of it, so nobody jumps on the rope.
        const auto drawn = L::InWindFrom(*m_Scene, chair, L::StatusOf(*m_Scene, chair), day.Slows);
        ASSERT_TRUE(drawn);
        EXPECT_EQ(drawn->SpeedPercent, 50u);
        EXPECT_EQ(drawn->Line.Last().Since, day.Slows + 2 * (last.Since - day.Slows));
        RunUntil(*m_Scene, day.Slows + 60);
        EXPECT_FALSE(L::InWindFrom(*m_Scene, chair, L::StatusOf(*m_Scene, chair), day.Slows + 60));
        EXPECT_EQ(chair.SpeedPercent, 50u);
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "State"), static_cast<u32>(L::LiftState::Running));
        EXPECT_GE(Published<u32>(*m_Scene, 160, "WindKmh"), 50u);
        EXPECT_NEAR(*L::RideSecondsOf(*m_Scene, chair), 2.0 * fullRide, 1.0);
        const auto same = std::ranges::find(chair.Line, last.Id, &L::Rider::Id);
        ASSERT_NE(same, chair.Line.end());
        EXPECT_EQ(same->Since, day.Slows + 2 * (last.Since - day.Slows)) << "the rest of the way takes twice as long";
        EXPECT_EQ(same->Boarded, last.Boarded);
        EXPECT_TRUE(L::Describe(L::StatusOf(*m_Scene, chair), 0).starts_with("Slower in gusts of "));

        RunUntil(*m_Scene, day.Stops);
        const u32 waiting = chair.QueueLength();
        const u64 boarded = chair.BoardedToday;
        ASSERT_GT(waiting, 0u);
        ASSERT_GT(chair.OnLine(), 0u);
        std::string reason;
        EXPECT_FALSE(L::Join(*m_Scene, 160, 9'000'000, L::Skill::Expert, &reason));
        EXPECT_EQ(reason, L::Describe(L::StopCause::Wind));
        const auto stopping = L::InWindFrom(*m_Scene, chair, L::StatusOf(*m_Scene, chair), day.Stops);
        ASSERT_TRUE(stopping);
        EXPECT_EQ(stopping->QueueLength(), 0u) << "nobody is drawn boarding any more";
        EXPECT_EQ(stopping->OnLine(), chair.OnLine());
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "WaitSeconds"), 0u);
        RunUntil(*m_Scene, day.Stops + 60);
        EXPECT_EQ(chair.QueueLength(), 0u);
        EXPECT_EQ(chair.TurnedAwayToday, waiting);
        EXPECT_GT(chair.OnLine(), 0u) << "they ride to the top";
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "State"), static_cast<u32>(L::LiftState::Closing));
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "Cause"), static_cast<u32>(L::StopCause::Wind));

        RunUntil(*m_Scene, day.Stops + (2 * fullRide + 180) / 60 * 60); // on the clock's minutes
        ASSERT_LT(Clock::Now(*m_Scene), day.Starts) << "a stop lasts an hour at least";
        EXPECT_EQ(chair.OnLine(), 0u);
        EXPECT_EQ(chair.DeliveredToday, boarded) << "nobody boarded since, and nobody was put off";
        EXPECT_EQ(chair.BoardedToday, boarded);
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "State"), static_cast<u32>(L::LiftState::Stopped));
        EXPECT_GE(Published<u32>(*m_Scene, 160, "WindKmh"), 65u);
        const i64 cost = chair.CostToday;
        // The rope tow beside it holds out in the same wind.
        EXPECT_EQ(Published<u32>(*m_Scene, 161, "State"), static_cast<u32>(L::LiftState::Running));
        EXPECT_EQ(LiftOf(*m_Scene, 161).TurnedAwayToday, 0u);

        // A game saved now goes on the same.
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));

        RunUntil(*m_Scene, day.Starts);
        EXPECT_EQ(chair.BoardedToday, boarded);
        EXPECT_EQ(chair.CostToday, cost) << "a lift that stands still costs nothing";
        RunUntil(*m_Scene, day.Starts + 600);
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "State"), static_cast<u32>(L::LiftState::Running));
        EXPECT_EQ(chair.SpeedPercent, 50u);
        EXPECT_GT(chair.BoardedToday, boarded);
        RunUntil(*m_Scene, day.Calm + 60);
        EXPECT_EQ(chair.SpeedPercent, 100u);
        EXPECT_EQ(Published<u32>(*m_Scene, 160, "WindKmh"), 0u);

        RunUntil(*restored, day.Calm + 60);
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
    }

    // The wind changes every ten minutes, whatever the tick: a half-hour one runs the lift for the same seconds.
    TEST_F(KestrelLifts, ALongTickStopsForTheWindAtTheSameSeconds)
    {
        std::array<u64, 2> seconds{};
        for (u32 i = 0; i < 2; ++i)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartWorld(*scene, kStartYear, true, { .TickSeconds = i == 0 ? 60u : 1'800u });
            AddLift(*scene, 162, "kestrel.lift.single_chair", 0);
            const WindyDay day = BlowAcross(*scene, 162, 24.0f);
            RunUntil(*scene, At(17));
            seconds[i] = LiftOf(*scene, 162).CostedSeconds;
            EXPECT_EQ(seconds[i], 8 * kHour - (day.Starts - day.Stops));
        }
        EXPECT_EQ(seconds[0], seconds[1]);
    }

    // Operating hours need not lie on the tick grid: with 15-minute ticks and
    // hours of 08:31 to 16:31, an open lift costs exactly those eight hours.
    TEST_F(KestrelLifts, HoursOffTheTickGridAreKeptToTheSecond)
    {
        StartWorld(*m_Scene, kStartYear, true, { .TickSeconds = 900, .OpenMinute = 8 * 60 + 31, .CloseMinute = 16 * 60 + 31 });
        AddLift(*m_Scene, 150, "kestrel.lift.t_bar", 0);
        const i64 energy = ContentInteger("kestrel.lift.t_bar", "EnergyCostPerHour");
        const i64 maintenance = ContentInteger("kestrel.lift.t_bar", "MaintenanceCostPerHour");
        const i64 perHour = energy + maintenance;
        RunUntil(*m_Scene, At(9));
        // 29 minutes, each account in whole minor units (the rest carries over).
        EXPECT_EQ(LiftOf(*m_Scene, 150).CostToday, energy * 29 * 60 / 3600 + maintenance * 29 * 60 / 3600) << "08:31 to 09:00, not from the next tick";
        RunUntil(*m_Scene, At(17));
        EXPECT_EQ(LiftOf(*m_Scene, 150).CostToday, perHour * 8) << "and not past 16:31";
    }

    // A tick longer than an hour counts each boarding in the minute its carrier
    // passed, so the last hour's throughput is still there at the tick's end.
    TEST_F(KestrelLifts, ALongTickCountsBoardingsInTheirOwnMinutes)
    {
        StartWorld(*m_Scene, kStartYear, true, { .TickSeconds = 5'400 });
        AddLift(*m_Scene, 145, "kestrel.lift.t_bar", 0);
        const auto rated = static_cast<u32>(ContentInteger("kestrel.lift.t_bar", "RatedCapacity"));
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 145, rated * 3, 0, 0 });
        RunUntil(*m_Scene, At(12));
        EXPECT_NEAR(static_cast<f64>(Published<u32>(*m_Scene, 145, "ActualPerHour")), static_cast<f64>(rated), rated * 0.05);
    }

    // A refused running cost is retried every tick even after the last lift is
    // removed, until the ledger takes it.
    TEST_F(KestrelLifts, AnUnpostedCostIsRetriedWithNoLiftLeft)
    {
        StartWorld(*m_Scene);
        auto& lifts = const_cast<KestrelLiftsComponent&>(*L::Find(*m_Scene));
        ASSERT_TRUE(lifts.Operated.IsEmpty());
        lifts.UnpostedEnergy = 123;
        const Ledger::Money energy = Balance(*m_Scene, Ledger::Account::Energy);
        RunUntil(*m_Scene, Clock::Now(*m_Scene) + 60);
        EXPECT_EQ(lifts.UnpostedEnergy, 0);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Energy), energy + 123);
    }

    // The same off the grid on the season's first day: a lift that waited out
    // the off-season wakes for the tick that holds the opening.
    TEST_F(KestrelLifts, TheSeasonsFirstOpeningOffTheTickGridIsKept)
    {
        // The season opens at 00:00 on 15 December.
        StartWorld(*m_Scene, kStartYear, true, { .Month = 12, .Day = 14, .TickSeconds = 900, .OpenMinute = 8 * 60 + 31, .CloseMinute = 16 * 60 + 31 });
        AddLift(*m_Scene, 155, "kestrel.lift.t_bar", 0);
        RunUntil(*m_Scene, At(24 + 9));
        const i64 energy = ContentInteger("kestrel.lift.t_bar", "EnergyCostPerHour");
        const i64 maintenance = ContentInteger("kestrel.lift.t_bar", "MaintenanceCostPerHour");
        EXPECT_EQ(LiftOf(*m_Scene, 155).CostToday, energy * 29 * 60 / 3600 + maintenance * 29 * 60 / 3600) << "from 08:31 on the first day";
    }

    // With ticks shorter than a minute the last hour's buckets can number 61;
    // the save holds them and loads.
    TEST_F(KestrelLifts, ASubMinuteTickSavesItsLastHour)
    {
        StartWorld(*m_Scene, kStartYear, true, { .TickSeconds = 30 });
        AddLift(*m_Scene, 160, "kestrel.lift.rope_tow", 0);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 160, 2'000, 0, 0 });
        RunUntil(*m_Scene, At(9, 30) + 30);
        EXPECT_EQ(LiftOf(*m_Scene, 160).RecentMinutes.Num(), 61);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
    }

    // A removed lifts record takes its rows with it.
    TEST_F(KestrelLifts, RemovingTheLiftsRecordClearsItsViews)
    {
        // With no lift yet, only the policy row: it goes too.
        auto empty = Scene::Create();
        empty->SetRenderingEnabled(false);
        StartWorld(*empty);
        ASSERT_EQ(empty->GetGameState().Views.GetColumn<u32>(L::kPolicyView, "Staffing").size(), 1u);
        Simulation::WorldEntity(*empty).RemoveComponent<KestrelLiftsComponent>();
        empty->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_TRUE(empty->GetGameState().Views.GetColumn<u32>(L::kPolicyView, "Staffing").empty());

        StartWorld(*m_Scene);
        AddLift(*m_Scene, 170, "kestrel.lift.rope_tow", 0);
        ASSERT_EQ(m_Scene->GetGameState().Views.GetColumn<u64>(L::kView, "LiftId").size(), 1u);
        Simulation::WorldEntity(*m_Scene).RemoveComponent<KestrelLiftsComponent>();
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_TRUE(m_Scene->GetGameState().Views.GetColumn<u64>(L::kView, "LiftId").empty());
        EXPECT_TRUE(m_Scene->GetGameState().Views.GetColumn<u32>(L::kPolicyView, "Staffing").empty());
    }

    // A fixture start year that makes the authored day no date is refused before
    // the world is built.
    TEST(KestrelWorldStart, AStartYearThatMakesTheAuthoredDayNoDateIsRefused)
    {
        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        auto& clock = Clock::Ensure(*scene);
        clock.StartYear = 2000;
        clock.StartMonth = 2;
        clock.StartDay = 29;
        GameNewWorldParams params;
        params.Data = { { "clock_start_year", 2001 } };
        EXPECT_THROW(scene->PrepareNewGameWorld(params), std::invalid_argument);
        EXPECT_EQ(Clock::Find(*scene)->StartYear, 2000) << "nothing changed";
        params.Data = { { "clock_start_year", 2004 } };
        EXPECT_NO_THROW(scene->PrepareNewGameWorld(params));
        EXPECT_EQ(Clock::Find(*scene)->StartYear, 2004);
    }

    // A save made before lifts existed (#1743) has no lift block: it loads as a
    // world with no lifts, digests as one, and registers lifts from then on.
    TEST_F(KestrelLifts, ASaveFromBeforeLiftsLoadsWithNoLiftsAndTakesLiftsAfter)
    {
        StartWorld(*m_Scene);
        const u64 object = BuildStation(*m_Scene, 0);
        AddLine(*m_Scene, 130);
        Simulation::WorldEntity(*m_Scene).RemoveComponent<KestrelLiftsComponent>();
        ASSERT_EQ(L::Find(*m_Scene), nullptr) << "the world as a pre-#1743 build saved it";
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);

        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(L::Find(*restored), nullptr);
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        Apply(*restored, L::kRegisterCommand, Registration(130, "kestrel.lift.rope_tow", object));
        EXPECT_EQ(L::Find(*restored)->Operated.Num(), 1);
    }

    // A save from another lift format, or lifts this module could not have
    // written, is refused with the whole load and an error naming the reason.
    TEST_F(KestrelLifts, AnOldOrInconsistentLiftSaveIsRefusedLoudly)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelLiftsComponent");
        ASSERT_NE(info, nullptr);
        KestrelLiftsComponent lifts;
        lifts.Staffing = L::StaffingPolicy::FixtureSatisfied;
        L::Lift lift;
        lift.Id = 7;
        lift.Type = FString("kestrel.lift.t_bar");
        lift.ConstructionObject = 1850ull << 48;
        lift.LengthMetres = 900;
        lift.RiseMetres = 300;
        lift.Queue.Add({ 11, 100, L::Skill::Beginner });
        lift.Queue.Add({ 12, 160, L::Skill::Expert });
        lift.Line.Add({ 10, 400, L::Skill::Intermediate });
        lift.RecentMinutes.Add({ 2, 3 });
        lifts.Operated.Add(lift);
        const auto write = [&](KestrelLiftsComponent& component)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &component);
            return bytes;
        };
        const std::vector<u8> bytes = write(lifts);
        {
            KestrelLiftsComponent loaded;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &loaded);
            ASSERT_FALSE(reader.IsError());
            ASSERT_EQ(loaded.Operated.Num(), 1);
            EXPECT_EQ(loaded.Staffing, L::StaffingPolicy::FixtureSatisfied);
            EXPECT_EQ(loaded.Operated[0].QueueLength(), 2u);
            EXPECT_EQ(loaded.Operated[0].Queue[0].Level, L::Skill::Beginner);
            EXPECT_EQ(loaded.Operated[0].Line[0].Since, 400u);
            EXPECT_EQ(loaded.Operated[0].Queued, (std::array<u32, L::kSkillCount>{ 1, 0, 1 }));
        }
        {
            // A load into a component that already holds lifts (the engine's
            // AddDefault returns an existing one) starts from fresh records: no
            // derived count or cache of the old lift survives it.
            KestrelLiftsComponent existing = lifts;
            existing.Operated[0].Queued = { 50, 7, 3 };
            existing.Operated[0].CachedContent = 99;
            existing.BuiltAtCache.Add({ 1, 2 });
            existing.BuiltAtRevision = 4;
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &existing);
            ASSERT_FALSE(reader.IsError());
            EXPECT_EQ(existing.Operated[0].Queued, (std::array<u32, L::kSkillCount>{ 1, 0, 1 }));
            EXPECT_FALSE(existing.Operated[0].CachedContent.has_value());
            EXPECT_TRUE(existing.BuiltAtCache.IsEmpty());
            EXPECT_EQ(existing.BuiltAtRevision, ~0ull);
        }

        u32 savedVersion = 0;
        std::memcpy(&savedVersion, bytes.data(), sizeof(u32));
        ASSERT_EQ(savedVersion, 4u) << "the format version leads the block";
        for (const u32 other : { 3u, 5u })
        {
            auto foreign = bytes;
            std::memcpy(foreign.data(), &other, sizeof(other));
            KestrelLiftsComponent loaded;
            FMemoryReader reader(foreign);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << "format " << other << " is refused";
            EXPECT_TRUE(loaded.Operated.IsEmpty()) << "and leaves nothing behind";
        }

        const auto refusePolicy = [&](auto field, auto invalid, std::string_view what)
        {
            auto broken = lifts;
            broken.*field = invalid;
            const auto payload = write(broken);
            FMemoryReader reader(payload);
            KestrelLiftsComponent loaded;
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << what;
            EXPECT_TRUE(loaded.Operated.IsEmpty()) << what;
        };
        refusePolicy(&KestrelLiftsComponent::OperatorLimit, L::kMaxLifts + 1, "operator limit above capacity");
        refusePolicy(&KestrelLiftsComponent::WageRemainder, kHour, "whole minor unit in wage carry");
        refusePolicy(&KestrelLiftsComponent::UnpostedWages, -1, "negative wages");
        refusePolicy(&KestrelLiftsComponent::UnpostedWages, std::numeric_limits<i64>::max(), "excess wages");
        refusePolicy(&KestrelLiftsComponent::UnpostedEnergy, std::numeric_limits<i64>::max(), "excess energy");
        refusePolicy(&KestrelLiftsComponent::UnpostedMaintenance, std::numeric_limits<i64>::max(), "excess maintenance");

        // Each of these is written by nothing this module does.
        const auto refused = [&](auto&& corrupt, std::string_view what)
        {
            KestrelLiftsComponent broken = lifts;
            corrupt(broken.Operated[0]);
            const auto brokenBytes = write(broken);
            KestrelLiftsComponent loaded;
            FMemoryReader reader(brokenBytes);
            info->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(reader.IsError()) << what;
            EXPECT_TRUE(loaded.Operated.IsEmpty()) << what;
        };
        refused([](L::Lift& broken)
                { broken.CostToday = std::numeric_limits<i64>::max(); }, "a daily cost that overflows on the next charge");
        refused([](L::Lift& broken)
                { broken.Line.Add({ 13, 300, L::Skill::Expert }); }, "a line out of arrival order");
        refused([](L::Lift& broken)
                { broken.LoadCredit = 100; }, "a whole seat of unused load credit");
        refused([](L::Lift& broken)
                {
                    broken.Queue.Reset();
                    broken.LoadCredit = 60;
                    broken.FrontOfferedMs = 90'000; }, "a missed seat and nobody in the queue");
        refused([](L::Lift& broken)
                { broken.FrontOfferedSeat = 1; }, "a seat on a carrier that offered none");
        refused([](L::Lift& broken)
                { broken.CarrierPhaseMs = 10'000'000; }, "a carrier phase longer than any carrier interval");
        for (const u32 speed : { 0u, 9u, 101u })
            refused([speed](L::Lift& broken)
                    { broken.SpeedPercent = speed; }, "a speed no wind gives a lift");
        refused([](L::Lift& broken)
                { broken.Line[0].Boarded = broken.Line[0].Since + 1; }, "a rider at the top before it got on");
        refused([](L::Lift& broken)
                {
                    broken.BeginnerPercent = 0xFFFF'FFFFu;
                    broken.IntermediatePercent = 1; }, "skill shares whose 32-bit sum wraps below 100");
        refused([](L::Lift& broken)
                { broken.RiseMetres = 901; }, "a rise above the length");
        refused([](L::Lift& broken)
                { broken.Type = FString("kestrel.building.hut"); }, "a lift that is not a lift type");
        refused([](L::Lift& broken)
                { broken.Queue[0].Level = static_cast<L::Skill>(7); }, "a rider skill outside the enum");
    }

    // A full queue turns riders away and counts them, so a world never holds a
    // queue its own save cannot load.
    TEST_F(KestrelLifts, AFullQueueTurnsRidersAwayAndStillSavesAndLoads)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 115, "kestrel.lift.rope_tow", 0);
        RunUntil(*m_Scene, At(8, 45));
        // Filled directly (a million Join calls would dwarf the suite), then the
        // last two riders through the seam.
        auto& lift = const_cast<L::Lift&>(LiftOf(*m_Scene, 115));
        lift.Queue.SetNum(static_cast<i32>(L::kMaxQueue - 1));
        for (u32 rider = 0; rider + 1 < L::kMaxQueue; ++rider)
            lift.Queue[static_cast<i32>(rider)] = { rider + 1, At(8, 45), static_cast<L::Skill>(rider % 3) };
        lift.Queued = { (L::kMaxQueue - 1 + 2) / 3, (L::kMaxQueue - 1 + 1) / 3, (L::kMaxQueue - 1) / 3 };
        ASSERT_TRUE(L::Join(*m_Scene, 115, L::kMaxQueue, L::Skill::Expert));
        std::string reason;
        EXPECT_FALSE(L::Join(*m_Scene, 115, 0, L::Skill::Expert, &reason));
        EXPECT_NE(reason.find("queue is full"), std::string::npos) << reason;
        EXPECT_EQ(LiftOf(*m_Scene, 115).TurnedAwayToday, 1u);
        EXPECT_EQ(LiftOf(*m_Scene, 115).QueueLength(), L::kMaxQueue);

        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        restored->OnUpdateRuntime(Timestep{ 0.0f });
        EXPECT_EQ(Published<u32>(*restored, 115, "QueueBeginners"), (L::kMaxQueue - 1 + 2) / 3) << "the per-skill counts are rebuilt on load";
    }

    // The lifts are in the digest: a rider in a queue changes it, and the part
    // that differs names the lifts section (the negative control of the golden
    // digest in KestrelStateDigestTest).
    TEST_F(KestrelLifts, ARiderInAQueueChangesTheDigestInTheLiftsSection)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 110, "kestrel.lift.rope_tow", 0);
        RunUntil(*m_Scene, At(9));
        const auto before = StateDigest::ComputeParts(*m_Scene);
        ASSERT_TRUE(L::Join(*m_Scene, 110, 42, L::Skill::Beginner));
        const auto after = StateDigest::ComputeParts(*m_Scene);
        ASSERT_EQ(before.size(), after.size());
        std::vector<std::string> changed;
        for (sizet i = 0; i < before.size(); ++i)
        {
            if (before[i].Value != after[i].Value)
                changed.push_back(before[i].Name);
        }
        EXPECT_EQ(changed, std::vector<std::string>{ "Kestrel.Lifts" });
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    // The player's readout: the HUD's services line reads the published lift view,
    // says how many lifts run and names the longest queue with its wait.
    class KestrelLiftsHud : public KestrelScriptTest
    {
    };

    TEST_F(KestrelLiftsHud, ManagedPolicyChangesCoverageAndReadsPostedWages)
    {
        StartWorld(*m_Scene, kStartYear, false);
        AddLift(*m_Scene, 120, "kestrel.lift.t_bar", 0);
        RunUntil(*m_Scene, At(9, 30));
        Entity watcher = m_Scene->CreateEntity("Operator coverage");
        watcher.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.OperatorCoverageChecks";
        ScriptEngine::OnCreateEntity(watcher);
        auto script = ScriptEngine::GetEntityScriptInstance(watcher.GetUUID());
        ASSERT_TRUE(script);
        RunFrames(8, 0.0f);
        EXPECT_EQ(script->GetFieldValue<i32>("Step"), 4);
        EXPECT_EQ(script->GetFieldValue<i64>("Paid"), kHourlyWage);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), kHourlyWage);
        EXPECT_EQ(L::Find(*m_Scene)->OperatorLimit, L::kMaxLifts);
    }

    TEST_F(KestrelLiftsHud, TheResortsPanelShowsHowTheLiftsRunAndTheLongestQueue)
    {
        StartWorld(*m_Scene);
        AddLift(*m_Scene, 120, "kestrel.lift.t_bar", 0);
        m_Scene->TryGetEntityWithUUID(UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().TestDurationSeconds = static_cast<u32>(kSecondsPerDay); // the second one still tests
        AddLift(*m_Scene, 121, "kestrel.lift.rope_tow", 1, false);
        const auto rated = static_cast<u32>(ContentInteger("kestrel.lift.t_bar", "RatedCapacity"));
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 120, rated * 2, 50, 0 });
        RunUntil(*m_Scene, At(9, 30));

        m_Scene->CreateEntity("Strategy Camera").AddComponent<CameraComponent>();
        Entity feed = m_Scene->CreateEntity("Feed Text 0");
        feed.AddComponent<UITextComponent>();
        Entity lifts = m_Scene->CreateEntity("Resort Text 3");
        lifts.AddComponent<UITextComponent>();
        Entity hud = m_Scene->CreateEntity("Kestrel HUD");
        hud.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        ScriptEngine::OnCreateEntity(hud);
        ASSERT_TRUE(ScriptEngine::GetEntityScriptInstance(hud.GetUUID()));
        RunFrames(2, 0.0f);

        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* open = checks.GetMethod("SetResortPanelOpen", 1);
        ASSERT_NE(open, nullptr);
        bool shown = true;
        void* args[] = { &shown };
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, open, args, &threw);
        ASSERT_FALSE(threw);
        RunFrames(1, 0.0f);
        EXPECT_EQ(feed.GetComponent<UITextComponent>().m_Text, "") << "how the lifts run is a state: it is not in the feed (#2207)";

        const std::string& line = lifts.GetComponent<UITextComponent>().m_Text;
        const u32 queue = LiftOf(*m_Scene, 120).QueueLength();
        ASSERT_GT(queue, 0u);
        EXPECT_TRUE(line.starts_with("Lifts 1 of 2 running")) << line;
        // The HUD groups thousands ("1,128").
        std::string grouped = std::to_string(queue);
        for (sizet at = grouped.size(); at > 3; at -= 3)
            grouped.insert(at - 3, ",");
        EXPECT_NE(line.find("longest queue " + grouped + " at"), std::string::npos) << line;
        // Named as the construction panel and the map name it.
        EXPECT_NE(line.find(std::format("at Lift #{} (", LiftOf(*m_Scene, 120).ConstructionObject)), std::string::npos) << line;
        EXPECT_NE(line.find("min)"), std::string::npos) << line;
    }

    // #2293: the published forecast, in the panel's words, and again when it changes while the panel is open.
    TEST_F(KestrelLiftsHud, TheResortsPanelShowsHowManyGuestsToExpect)
    {
        StartWorld(*m_Scene);
        Economy::Ensure(*m_Scene);
        RunFrames(1, 0.0f);

        m_Scene->CreateEntity("Strategy Camera").AddComponent<CameraComponent>();
        Entity guests = m_Scene->CreateEntity("Resort Text 4");
        guests.AddComponent<UITextComponent>();
        Entity hud = m_Scene->CreateEntity("Kestrel HUD");
        hud.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        ScriptEngine::OnCreateEntity(hud);
        ASSERT_TRUE(ScriptEngine::GetEntityScriptInstance(hud.GetUUID()));
        RunFrames(2, 0.0f);
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* open = checks.GetMethod("SetResortPanelOpen", 1);
        ASSERT_NE(open, nullptr);
        bool shown = true;
        void* args[] = { &shown };
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, open, args, &threw);
        ASSERT_FALSE(threw);
        RunFrames(1, 0.0f);
        const auto& text = guests.GetComponent<UITextComponent>().m_Text;
        EXPECT_EQ(text, "Tomorrow: nobody can come\nSaturday 11 Jan: nobody can come") << "no lift is open";

        auto& economy = *Economy::Find(*m_Scene);
        economy.Ahead.Tomorrow = { 100, 300 };
        economy.Ahead.Saturday = { 14'000, 20'000 };
        ++economy.Revision;
        RunFrames(2, 0.0f);
        EXPECT_EQ(text, "Tomorrow: about 100 to 300 guests\nSaturday 11 Jan: about 14,000 to 20,000 guests");
    }

    // #2293: also while the clock stands still and the lifts are not published again.
    TEST_F(KestrelLiftsHud, TheLiftsPanelNamesTheLiftThatHoldsEverythingUp)
    {
        StartWorld(*m_Scene);
        Economy::Ensure(*m_Scene).MarketPercent = 0; // only the riders below
        const u64 record = AddLift(*m_Scene, 120, "kestrel.lift.t_bar", 0);
        Apply(*m_Scene, L::kSetDemandCommand, L::SetDemandCommand{ 120, 60, 0, 0 });
        RunUntil(*m_Scene, At(9, 30));

        // The build mode tells a lift from any other building.
        Entity camera = m_Scene->CreateEntity("Strategy Camera");
        camera.AddComponent<CameraComponent>().Primary = true;
        camera.AddComponent<ScriptComponent>().ClassName = "Kestrel.StrategyBuildMode";
        ScriptEngine::OnCreateEntity(camera);
        m_Scene->CreateEntity("Lift Queue").AddComponent<UIPanelComponent>();
        Entity why = m_Scene->CreateEntity("Lift Queue Why");
        why.AddComponent<UITextComponent>();
        Entity hud = m_Scene->CreateEntity("Kestrel HUD");
        hud.AddComponent<ScriptComponent>().ClassName = "Kestrel.UI.KestrelHud";
        ScriptEngine::OnCreateEntity(hud);
        ASSERT_TRUE(ScriptEngine::GetEntityScriptInstance(hud.GetUUID()));
        RunFrames(2, 0.0f);
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepare = checks.GetMethod("PrepareVisualStage", 3);
        ASSERT_NE(prepare, nullptr);
        u64 lift = record;
        i32 theme = 0, stage = 8; // the lift's panel alone
        void* args[] = { &lift, &theme, &stage };
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, prepare, args, &threw);
        ASSERT_FALSE(threw);
        RunFrames(2, 0.0f);
        const auto& text = why.GetComponent<UITextComponent>().m_Text;
        ASSERT_FALSE(text.empty()) << "control: the panel explains the queue";
        EXPECT_EQ(text.find("holds everything up"), std::string::npos) << text;

        auto& economy = *Economy::Find(*m_Scene);
        economy.Ahead.BottleneckLift = 120;
        economy.Ahead.BottleneckWaitSeconds = 18 * 60;
        ++economy.Revision;
        RunFrames(2, 0.0f);
        EXPECT_NE(text.find("It holds everything up today: guests waited 18 min on average.\nHelps: "), std::string::npos) << text;
    }
#endif
} // namespace Kestrel::Tests
