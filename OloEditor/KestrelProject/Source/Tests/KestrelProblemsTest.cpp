// OLO_TEST_LAYER: Functional
//
// What does not work in the resort, why, and what helps (#2177). First every state in which
// a lift, a piste, a building or a crew does not work, walked through one by one: each has a
// named cause, one short sentence and, unless it is as the player or the hour wants it, a
// remedy. Then resorts in some of those states, driven through the game's commands: the
// list and the thing itself say the same sentence, equal causes are one row, the worst come
// first, and reading them changes nothing. That holds at every speed in the GuestFlow
// variants of KestrelInvariance (KestrelReplayTest.cpp). What a script shows of these rows
// is HudSeamChecks (KestrelHudSeam).

#include "OloEnginePCH.h"

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Economy/KestrelEconomyComponent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestFlow.h"
#include "Kestrel/Presentation/Problems.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelSnowOperations.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelGeoReferenceComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace L = Lifts;
    namespace N = PisteNetwork;
    namespace P = Patrol;
    using Problems::Cause;
    using Problems::Level;
    using Problems::Problem;

    namespace
    {
        // Characters that fit a line of the status card (ProblemList.PanelColumns).
        constexpr sizet kPanelColumns = 56;

        // The state `label` does not work, and says so.
        void ExpectNamed(const std::optional<Problem>& problem, const std::string& label)
        {
            SCOPED_TRACE(label);
            ASSERT_TRUE(problem) << "it counts as working";
            const auto why = problem->Why.ToView();
            EXPECT_FALSE(why.empty()) << "a state without a cause";
            EXPECT_TRUE(why.ends_with('.')) << why;
            EXPECT_LE(why.size(), kPanelColumns) << why;
            EXPECT_FALSE(problem->What.IsEmpty());
            EXPECT_LT(problem->Cause, Cause::Count);
            EXPECT_LT(problem->Level, Level::Count);
            if (problem->Level == Level::Expected)
                return;
            EXPECT_FALSE(problem->Helps.IsEmpty() && problem->Outlook.IsEmpty()) << why << " What helps, or else what comes by itself?";
            for (const auto advice : { problem->Helps.ToView(), problem->Outlook.ToView() })
                EXPECT_TRUE(advice.empty() || advice.ends_with('.')) << advice;
        }

        // Every value of a state: the ones in `works` have no problem, every other one is named.
        // A new value lands in neither until somebody words it.
        template<typename State, typename Of>
        void WalkThrough(std::string_view name, const std::set<State>& works, Of of)
        {
            for (u32 value = 0; value < static_cast<u32>(State::Count); ++value)
            {
                const auto state = static_cast<State>(value);
                const std::string label = std::format("{} {}", name, value);
                if (works.contains(state))
                {
                    EXPECT_FALSE(of(state)) << label << " works";
                }
                else
                {
                    ExpectNamed(of(state), label);
                }
            }
            // What the walk makes of a state nobody has worded.
            const auto unnamed = of(State::Count);
            ASSERT_TRUE(unnamed) << name;
            EXPECT_TRUE(unnamed->Why.IsEmpty()) << name;
        }

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return static_cast<u64>(hour) * 3'600 + static_cast<u64>(minute) * 60;
        }

        void RunUntil(Scene& scene, u64 when)
        {
            ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        constexpr u64 kTerrainId = 22177001;
        constexpr u64 kSiteId = 22177002;
        constexpr N::Id kHome = 1;

        // The records of one T-bar mountain: its lift, still to be tested, and its piste.
        struct Mountain
        {
            u64 Lift = 0;
            u64 Run = 0;
            N::Id Line = 0;
        };

        // A flat 8 km parcel without snow or weather, from 00:00 on Monday 6 January 1958,
        // with operators from the test fixture.
        void StartWorld(Scene& scene, u64 parcel = kTerrainId, bool withSnow = false)
        {
            Entity terrain = scene.CreateEntityWithUUID(UUID(parcel), "Ground");
            // The valley's coach stop is on it too: guests walk from there (#2209).
            if (parcel == FirstDescent::kParcel)
                terrain.GetComponent<TransformComponent>().Translation = glm::vec3(-4'096.0f, 0.0f, -4'096.0f);
            auto& ground = terrain.AddComponent<TerrainComponent>();
            ground.m_WorldSizeX = ground.m_WorldSizeZ = 8192.0f;
            if (withSnow)
            {
                terrain.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = 800.0f;
                terrain.AddComponent<KestrelWeatherComponent>();
            }
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = parcel;
            site.OpeningCapital = 1'000'000;
            auto& clock = Clock::Ensure(scene);
            clock.StartYear = 1958;
            clock.StartMonth = 1;
            clock.StartDay = 6;
            scene.PrepareNewGameWorld({});
            auto& started = Clock::Ensure(scene);
            started.Pacing.Speed = 0;
            started.DriveTimeOfDay = false;
            started.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            constexpr std::string_view kTech = "kestrel.tech.t_bar";
            const auto cost = GameModuleHost::GetActiveContent()->Database->Find(kTech)->GetInteger("ResearchCost").value();
            ApplyNow(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(kTech), cost });
            ApplyNow(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
            ApplyNow(scene, N::kEditNode, N::Node{ kHome, { 0, 0 }, N::NodeKind::Access });
        }

        u64 Place(Scene& scene, C::Kind kind, std::string_view definition, f32 x)
        {
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 620.0f } };
            auto command = C::ShapeAt(kind, ContentRef::FromId(definition), 0, line, kind == C::Kind::Lift ? kLiftCorridor : 3.0f);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            ApplyNow(scene, C::kPlace, command);
            return C::Find(scene)->Records.Last().Id;
        }

        void AddRun(Scene& scene, N::Id id, N::Id from, N::Id to, u64 record)
        {
            N::CorridorEdit corridor;
            corridor.Edge = { id, from, to, 300, 200, record };
            corridor.SampleCount = 2;
            const auto& nodes = N::Find(scene)->GetNodes();
            corridor.Samples[0] = { nodes.at(from).Position, 100'000, 3'000 };
            corridor.Samples[1] = { nodes.at(to).Position, 80'000, 3'000 };
            ApplyNow(scene, N::kEditCorridor, corridor);
        }

        // The same as a piste the player drew: only those are asked for their way back (World::ReturnOf).
        void AddPiste(Scene& scene, N::Id id, N::Id from, N::Id to, u64 record)
        {
            AddRun(scene, id, from, to, record);
            auto& records = scene.TryGetEntityWithUUID(UUID(kSiteId))->GetComponent<KestrelConstructionComponent>().Records;
            std::ranges::find(records, record, &C::Record::Id)->Trail.Piste = record;
        }

        // Mountain i, 1 or 2: a lift with its line and a piste from its top to its bottom,
        // both built and not open, and the ways to and from the entrance.
        Mountain Build(Scene& scene, u32 i)
        {
            Mountain mountain;
            mountain.Line = 100 + i;
            mountain.Lift = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f * static_cast<f32>(i));
            mountain.Run = Place(scene, C::Kind::Trail, "kestrel.work.trail", 50.0f * static_cast<f32>(i) + 25.0f);
            const N::Id bottom = 10 * i, top = bottom + 1;
            const i32 x = static_cast<i32>(i) * 100'000;
            ApplyNow(scene, N::kEditNode, N::Node{ bottom, { x, 10'000 }, N::NodeKind::LiftStation });
            ApplyNow(scene, N::kEditNode, N::Node{ top, { x, 70'000 }, N::NodeKind::LiftStation });
            ApplyNow(scene, N::kEditLift, N::Link{ mountain.Line, bottom, top, 300, 200, mountain.Lift });
            ApplyNow(scene, L::kRegisterCommand, L::RegisterLiftCommand{ mountain.Line, ContentRef::FromId("kestrel.lift.t_bar"), mountain.Lift, 600, 0 });
            AddRun(scene, 200 + i, kHome, bottom, 0);
            AddRun(scene, 210 + i, bottom, kHome, 0);
            AddRun(scene, 220 + i, top, bottom, mountain.Run);
            return mountain;
        }

        void Open(Scene& scene, const Mountain& mountain)
        {
            ApplyNow(scene, C::kTest, C::ObjectCommand{ mountain.Lift });
            RunUntil(scene, (Clock::Now(scene) + C::Find(scene)->TestDurationSeconds + 59) / 60 * 60);
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ mountain.Lift });
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ mountain.Run });
        }

        const Problem* FindCause(const TArray<Problem>& problems, Cause cause)
        {
            const auto found = std::ranges::find(problems, cause, &Problem::Cause);
            return found != problems.end() ? &*found : nullptr;
        }

        // The thing says it, first, and the list says the same in the same words.
        void ExpectSaid(const Scene& scene, u64 record, Cause cause, Level level, std::string_view why)
        {
            SCOPED_TRACE(why);
            const auto about = Problems::About(scene, record);
            ASSERT_FALSE(about.IsEmpty());
            EXPECT_EQ(about[0].Cause, cause) << about[0].Why.ToView();
            EXPECT_EQ(about[0].Level, level);
            EXPECT_EQ(about[0].Why.ToView(), why);
            const auto list = Problems::Collect(scene);
            const auto row = std::ranges::find_if(list, [&](const Problem& listed)
                                                  { return listed.Cause == cause && listed.Things.Contains(record); });
            if (level == Level::Expected)
            {
                EXPECT_TRUE(row == list.end()) << "as the player or the hour wants it: not listed";
                return;
            }
            ASSERT_TRUE(row != list.end()) << "the list does not name it";
            EXPECT_EQ(row->Why, about[0].Why);
            EXPECT_EQ(row->Helps, about[0].Helps);
            EXPECT_EQ(row->Outlook, about[0].Outlook);
        }
    } // namespace

    using KestrelProblems = KestrelSceneTest;

    // ── Every state ─────────────────────────────────────────────────────────

    TEST(KestrelProblemStates, EveryWayALiftDoesNotWorkIsNamed)
    {
        WalkThrough<L::StopCause>("stop cause", { L::StopCause::None }, [](L::StopCause cause)
                                  { return Problems::Of(cause); });
        for (const bool lift : { true, false })
            WalkThrough<World::Link>(lift ? "a lift's return" : "a piste's return", { World::Link::Connected }, [lift](World::Link link)
                                     { return Problems::Of(link, lift, false, true); });
        WalkThrough<World::Link>("a way home", { World::Link::Connected }, [](World::Link link)
                                 { return Problems::OfWayHome(link, false, true); });
        ExpectNamed(Problems::OfWayThere(false, true), "a closed way there");
        ExpectNamed(Problems::OfDeepWay(true), "deep snow on foot on the way home");
        ExpectNamed(Problems::OfDeepWay(false), "deep snow on foot on the way there");
        EXPECT_EQ(Problems::OfWayHome(World::Link::Closed, true, true)->Level, Level::Expected);
        // A way back that only lacks snow is the piste's row in the list; the player has nothing to open.
        for (const bool lift : { true, false })
        {
            const auto snow = Problems::Of(World::Link::Closed, lift, true, true);
            ExpectNamed(snow, "a return without snow");
            EXPECT_EQ(snow->Level, Level::Expected);
            EXPECT_NE(snow->Why, Problems::Of(World::Link::Closed, lift, false, true)->Why);
        }
        // A closing lift stops for the night too, and says it serves its queue first.
        EXPECT_EQ(L::Describe({ L::LiftState::Closing, L::StopCause::AfterHours }, 0), "Closing: it serves this queue, then stops.");
        // The wind says how strong it is (#1864), and the player only waits.
        EXPECT_EQ(L::Describe({ L::LiftState::Stopped, L::StopCause::Wind, 72 }, 0), "Gusts of 72 km/h across the line.");
        EXPECT_EQ(Problems::Of(L::StopCause::Wind)->Outlook.ToView(), "It starts again by itself when the wind drops.");
    }

    TEST(KestrelProblemStates, EveryLifecycleAndClosureIsNamed)
    {
        for (const auto kind : { C::Kind::Building, C::Kind::Lift, C::Kind::Trail })
        {
            for (const bool opened : { false, true })
            {
                for (const bool tested : { false, true })
                {
                    ExpectNamed(Problems::Of(C::Lifecycle::Red, kind, opened, tested), std::format("closed {}", C::KindName(kind)));
                    ExpectNamed(Problems::Of(C::Lifecycle::Yellow, kind, opened, tested), std::format("testing {}", C::KindName(kind)));
                    EXPECT_FALSE(Problems::Of(C::Lifecycle::Green, kind, opened, tested));
                }
            }
            EXPECT_EQ(Problems::Of(C::Lifecycle::Red, kind, true, false)->Level, Level::Expected) << "the player closed it";
            EXPECT_EQ(Problems::Of(C::Lifecycle::Red, kind, false, false)->Level, Level::Note) << "built and forgotten";
            EXPECT_EQ(Problems::Of(C::Lifecycle::Yellow, kind, false, true)->Level, Level::Note) << "tested and forgotten";
        }
        EXPECT_EQ(Problems::Of(C::Lifecycle::Red, C::Kind::Building, false, false)->Helps.ToView(), "Open it.");
        EXPECT_EQ(Problems::Of(C::Lifecycle::Red, C::Kind::Lift, false, false)->Helps.ToView(), "Test it: it opens when the test is done.");
        EXPECT_EQ(Problems::Of(SkiSchool::Status::NotOpen, false)->Helps.ToView(), "Open it.");
        EXPECT_FALSE(Problems::OfClosures(0));
        for (u32 closures = 1; closures <= C::kClosureMask; ++closures)
            ExpectNamed(Problems::OfClosures(closures), std::format("closures {}", closures));
        EXPECT_TRUE(Problems::OfClosures(C::Safety)->Helps.IsEmpty()) << "it ends by itself";
        EXPECT_TRUE(Problems::Of(L::StopCause::TemporaryClosure)->Helps.IsEmpty());
        EXPECT_EQ(Problems::OfClosures(C::Daily)->Level, Level::Expected);
        EXPECT_EQ(Problems::OfClosures(C::Daily | C::Safety)->Level, Level::Warning);
    }

    TEST(KestrelProblemStates, EveryIdleCrewAndPlantIsNamed)
    {
        using enum Snow::Outcome;
        for (const bool piste : { true, false })
            WalkThrough<Snow::Outcome>(piste ? "night shift" : "snow plant", { Waiting, Packed, Natural, Producing, Stocked, Working }, [piste](Snow::Outcome outcome)
                                       { return Problems::Of(outcome, piste); });
        for (u32 value = 0; value < static_cast<u32>(Snow::Outcome::Count); ++value)
            EXPECT_FALSE(Snow::Describe(static_cast<Snow::Outcome>(value)).empty()) << "the panel shows every report: " << value;

        for (const bool crewless : { false, true })
        {
            for (const bool liftsOpen : { false, true })
            {
                WalkThrough<P::SweepState>("a held run", { P::SweepState::Closed, P::SweepState::Swept }, [&](P::SweepState state)
                                           { return Problems::Of(state, true, crewless, liftsOpen); });
                WalkThrough<P::SweepState>("an open run", { P::SweepState::Closed, P::SweepState::Swept, P::SweepState::Sweeping }, [&](P::SweepState state)
                                           { return Problems::Of(state, false, crewless, liftsOpen); });
            }
        }
        EXPECT_EQ(Problems::Of(P::SweepState::Pending, false, true, true)->Level, Level::Warning) << "nobody hired";
        EXPECT_EQ(Problems::Of(P::SweepState::Pending, true, false, false)->Level, Level::Expected) << "before the lifts open nobody misses it";
        EXPECT_EQ(Problems::Of(P::SweepState::Pending, true, false, true)->Level, Level::Note) << "the crew gets there by itself";
    }

    constexpr CalendarDate kDecember{ 1950, 12, 15, 349, 0 };

    TEST(KestrelProblemStates, ARunSaysWhatSnowItNeedsAndWhenItUsuallyOpens)
    {
        WalkThrough<Snow::RunCover>("run cover", { Snow::RunCover::Open }, [](Snow::RunCover cover)
                                    { return Problems::OfCover(cover, 125, 200, 20, true, kDecember); });
        const auto thin = Problems::OfCover(Snow::RunCover::Thin, 125, 200, 20, true, kDecember);
        EXPECT_EQ(thin->Why.ToView(), "It has 12 of 20 cm of packed snow where it is thinnest.");
        EXPECT_EQ(thin->Outlook.ToView(), "It usually opens around New Year.");
        EXPECT_EQ(thin->Helps.ToView(), "Snow guns beside it, once it is cold enough.");
        EXPECT_GT(Problems::OfCover(Snow::RunCover::Thin, 0, 200, 20, true, kDecember)->Weight, thin->Weight) << "the barest first";
        EXPECT_EQ(Snow::DescribeOpening(0, kDecember), "It rarely opens this season.");
        EXPECT_EQ(Snow::DescribeOpening(3, kDecember), "It usually opens in a few days.");
        EXPECT_EQ(Snow::DescribeOpening(10, kDecember), "It usually opens around Christmas.");
        // The owner's playtest of 2026-12-25: a message of 1 November and the list of 15 December spoke of the same day, "in
        // about 60 days" and "in about 20 days".
        EXPECT_EQ(Snow::DescribeOpening(60, { 1950, 11, 1, 305, 0 }), Snow::DescribeOpening(16, kDecember)) << "the same day, whenever it is said";
        for (const auto& [days, words] : { std::pair{ 6, "around Christmas" }, { 13, "around New Year" }, { 20, "around New Year" }, { 21, "in early January" }, { 27, "in mid-January" }, { 37, "in late January" }, { 48, "in early February" } })
            EXPECT_EQ(Snow::DescribeOpening(days, kDecember), std::format("It usually opens {}.", words)) << days << " days after 15 December";
    }

    // Planning, 2026-12-25: advice to use snow guns before their research cannot be followed.
    TEST(KestrelProblemStates, SnowGunsAreAdviceOnlyWhenTheyCanBeBuilt)
    {
        for (const bool guns : { false, true })
        {
            const std::array told{
                Problems::Of(World::Link::Closed, true, true, guns),
                Problems::Of(World::Link::Closed, false, true, guns),
                Problems::OfWayThere(true, guns),
                Problems::OfWayHome(World::Link::Closed, true, guns),
                Problems::OfCover(Snow::RunCover::Thin, 125, 200, 0, guns, kDecember),
                Problems::OfCover(Snow::RunCover::Thin, 125, 200, 3, guns, kDecember),
                Problems::OfCover(Snow::RunCover::Thin, 125, 200, 10, guns, kDecember),
                Problems::OfCover(Snow::RunCover::Thin, 125, 200, 20, guns, kDecember),
                Problems::Of(SkiSchool::Status::NoSnow, guns),
            };
            for (const auto& problem : told)
            {
                ExpectNamed(problem, guns ? "with guns" : "without guns");
                // Without them there is nothing to do but wait: that is no help, only what comes.
                const std::string_view helps = problem->Helps.ToView();
                EXPECT_EQ(helps.contains("guns") || helps.contains("Make snow"), guns) << helps;
                EXPECT_EQ(helps.empty(), !guns) << helps;
                // When a piste opens by itself is worth knowing with guns, too.
                EXPECT_TRUE(guns || !problem->Outlook.IsEmpty()) << helps;
                EXPECT_FALSE(problem->Outlook.ToView().contains("guns") || problem->Outlook.ToView().contains("Make snow")) << problem->Outlook.ToView();
            }
            EXPECT_EQ(Reputation::Describe(Reputation::Cause::BareRuns, guns).Helps.contains("Make snow"), guns);
        }
        EXPECT_EQ(Snow::DescribeOpening(20, kDecember), "It usually opens around New Year.");
        EXPECT_EQ(Snow::DescribeOpening(0, kDecember), "It rarely opens this season.");
    }

    // The owner, 2026-12-24: hungry guests and cold guests are two problems, each told once a day.
    TEST(KestrelProblemStates, HungryAndColdGuestsAreProblemsOfTheirOwnWhenTheyAreMany)
    {
        using enum Reputation::Cause;
        EXPECT_FALSE(Problems::OfGoingHome(Cold, 19, 350, false)) << "nineteen are not many";
        EXPECT_FALSE(Problems::OfGoingHome(Hunger, 25, 543, true)) << "with a restaurant a few still miss it";
        EXPECT_FALSE(Problems::OfGoingHome(Fatigue, 300, 350, false)) << "only these two";
        const auto hungry = Problems::OfGoingHome(Hunger, 1'330, 1'500, false), cold = Problems::OfGoingHome(Cold, 20, 350, false);
        ExpectNamed(hungry, "hungry");
        ExpectNamed(cold, "cold");
        EXPECT_EQ(hungry->What.ToView(), "1,330 guests go home hungry");
        EXPECT_EQ(cold->What.ToView(), "20 guests go home cold") << "some of them are still on the mountain";
        EXPECT_EQ(hungry->DailyEvent.ToView(), "Guests go home hungry. Build a hut or restaurant where they pass.");
        EXPECT_EQ(cold->DailyEvent.ToView(), "Guests go home cold. A hut or restaurant on the way warms them up.");
        EXPECT_TRUE(Problems::OfGoingHome(Hunger, 40, 350, true)->Why.ToView().ends_with("in time.")) << "there is a kitchen, too far or too late";
        ExpectNamed(Problems::OfGoingHome(Cold, 40, 350, true), "cold beside a kitchen");
    }

    TEST(KestrelProblemStates, AFullHutIsAProblemWhenManyFoundNoSeat)
    {
        EXPECT_FALSE(Problems::OfSeats(9, 9));
        const auto full = Problems::OfSeats(23, 12);
        ExpectNamed(full, "full");
        EXPECT_EQ(full->What.ToView(), "is full at noon");
        EXPECT_EQ(Problems::OfSeats(23, 11)->What.ToView(), "was full today") << "most came at another time";
        EXPECT_EQ(full->Why.ToView(), "23 guests found no free seat today.");
        EXPECT_TRUE(full->Helps.ToView().contains("another hut") && full->Helps.ToView().contains("restaurant"));
    }

    TEST(KestrelProblemStates, EveryIdleBuildingIsNamed)
    {
        WalkThrough<SkiSchool::Status>("ski school", { SkiSchool::Status::Teaching }, [](SkiSchool::Status status)
                                       { return Problems::Of(status, true); });
        WalkThrough<Guests::FoodStopState>("food stop", { Guests::FoodStopState::Open }, [](Guests::FoodStopState state)
                                           { return Problems::Of(state, 79.6f); });
        EXPECT_EQ(Guests::Describe(Guests::FoodStopState::Closed, 11.6f), "The stop 12 m away is closed.");
        EXPECT_FALSE(Guests::Describe(Guests::FoodStopState::Open, 34.6f).empty()) << "the panel says where the guests come from";
    }

    TEST(KestrelProblemStates, EveryMoneyTroubleAndEveryTroubleOfGuestsIsNamed)
    {
        using enum Economy::DistressStage;
        EXPECT_FALSE(Problems::OfMoney(0, Healthy));
        for (const auto stage : { Healthy, Illiquid, Restructuring })
            ExpectNamed(Problems::OfMoney(-1'234'500, stage), "cash below zero");
        for (const auto stage : { Illiquid, Restructuring })
            ExpectNamed(Problems::OfMoney(500, stage), "in distress with cash in hand");
        EXPECT_EQ(Problems::OfMoney(-1'234'500, Healthy)->Why.ToView(), "Cash is -12,345.");
        EXPECT_EQ(Problems::OfMoney(-99'900, Healthy)->Why.ToView(), "Cash is -999.");
        for (u32 i = 0; i < Reputation::kCauses; ++i)
        {
            const auto words = Reputation::Describe(static_cast<Reputation::Cause>(i), true);
            EXPECT_FALSE(words.What.empty() || words.Helps.empty()) << "cause " << i;
        }
        EXPECT_TRUE(Reputation::Describe(Reputation::Cause::Count, true).What.empty());
    }

    // ── In the resort ───────────────────────────────────────────────────────

    TEST_F(KestrelProblems, ALiftAndItsPisteSayWhyThroughTheirWholeLife)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        EXPECT_TRUE(Problems::Collect(scene).IsEmpty()) << "nothing built, nothing wrong";
        const Mountain mountain = Build(scene, 1);
        const auto closed = C::Describe(C::Lifecycle::Red), testing = C::Describe(C::Lifecycle::Yellow);
        ExpectSaid(scene, mountain.Lift, Cause::NotOpen, Level::Note, closed);
        ExpectSaid(scene, mountain.Run, Cause::NotOpen, Level::Note, closed);
        EXPECT_EQ(Problems::About(scene, mountain.Lift)[0].What.ToView(), std::format("Lift #{} is not open", mountain.Lift));
        EXPECT_EQ(Problems::About(scene, mountain.Lift)[0].Lift, mountain.Line);

        ApplyNow(scene, C::kTest, C::ObjectCommand{ mountain.Lift });
        ExpectSaid(scene, mountain.Lift, Cause::TestRun, Level::Expected, testing);
        RunUntil(scene, At(0, 5)); // it has opened by itself
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ mountain.Run });
        ExpectSaid(scene, mountain.Lift, Cause::OutOfHours, Level::Expected, L::Describe(L::StopCause::AfterHours));

        RunUntil(scene, At(9));
        EXPECT_TRUE(Problems::About(scene, mountain.Lift).IsEmpty()) << "it runs";
        EXPECT_TRUE(Problems::About(scene, mountain.Run).IsEmpty()) << "it is skied";
        EXPECT_TRUE(Problems::Collect(scene).IsEmpty());
        EXPECT_TRUE(Problems::About(scene, 987'654).IsEmpty()) << "no such record";

        for (const u64 thing : { mountain.Lift, mountain.Run })
        {
            ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ thing, C::Weather | C::Safety });
            ExpectSaid(scene, thing, Cause::ClosedForNow, Level::Warning, "Closed for now: weather, safety.");
            ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ thing, C::Daily });
            ExpectSaid(scene, thing, Cause::ClosedForNow, Level::Expected, "Closed for now: daily closure.");
            ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ thing, 0 });
        }
        ApplyNow(scene, C::kClose, C::ObjectCommand{ mountain.Run });
        ExpectSaid(scene, mountain.Run, Cause::NotOpen, Level::Expected, closed);
    }

    TEST_F(KestrelProblems, LiftsWithoutOperatorsAreOneRowAheadOfEverythingLess)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain first = Build(scene, 1), second = Build(scene, 2);
        Open(scene, first);
        Open(scene, second);
        const u64 forgotten = Place(scene, C::Kind::Trail, "kestrel.work.trail", 400.0f);
        RunUntil(scene, At(9));
        ApplyNow(scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ 0 });
        ApplyNow(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 0, 0 });
        ExpectSaid(scene, first.Lift, Cause::NoOperator, Level::Serious, L::Describe(L::StopCause::NoOperators));
        ExpectSaid(scene, second.Lift, Cause::NoOperator, Level::Serious, L::Describe(L::StopCause::NoOperators));

        const auto list = Problems::Collect(scene);
        ASSERT_EQ(list.Num(), 2);
        EXPECT_EQ(list[0].What.ToView(), std::format("Lift #{} and Lift #{} do not run", first.Lift, second.Lift));
        EXPECT_EQ(list[0].Things.Num(), 2);
        EXPECT_EQ(list[0].Lift, first.Line) << "Show goes to the first";
        EXPECT_EQ(list[1].Level, Level::Note);
        EXPECT_TRUE(list[1].Things.Contains(forgotten));
        // The station sign and the Guests overlay say it in the same words.
        const auto flow = GuestFlow::ReadLift(scene, first.Line);
        ASSERT_TRUE(flow);
        EXPECT_EQ(L::Describe(flow->Cause), list[0].Why.ToView());
    }

    // #2404: what happened and why, in as few words, for one lift and for several.
    TEST_F(KestrelProblems, LiftsTheWindStopsShareARow)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain first = Build(scene, 1), second = Build(scene, 2);
        Open(scene, first);
        Open(scene, second);
        Entity ground = scene.TryGetEntityWithUUID(UUID(kTerrainId)).value_or(Entity{});
        ASSERT_TRUE(ground);
        ground.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = Weather::kValleyFloorMetres;
        auto& weather = ground.AddComponent<KestrelWeatherComponent>();
        Weather::OpenDay(scene, weather, Clock::ConfigOf(*Clock::Find(scene)), 0);
        // A storm that is too strong for every lift at every hour.
        weather.Today.Station.GustMetresPerSecond = weather.Today.Summit.GustMetresPerSecond = 120.0f;
        RunUntil(scene, At(9));

        const auto said = [&]
        {
            std::string text;
            for (const Problem& problem : Problems::Collect(scene))
            {
                if (problem.Cause != Cause::WindStop)
                    continue;
                EXPECT_EQ(problem.Level, Level::Warning);
                EXPECT_LE(problem.Why.ToView().size(), kPanelColumns);
                EXPECT_LE(problem.Outlook.ToView().size(), kPanelColumns);
                text += (text.empty() ? "" : "; ") + std::string(problem.What.ToView());
            }
            return text;
        };
        EXPECT_EQ(said(), std::format("Lift #{} and Lift #{} stopped: too much wind", first.Lift, second.Lift));
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ second.Lift, C::Weather });
        EXPECT_EQ(said(), std::format("Lift #{} stopped: too much wind", first.Lift));
    }

    TEST_F(KestrelProblems, ALongQueueIsSaidAsItsPanelSaysIt)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain mountain = Build(scene, 1);
        Open(scene, mountain);
        ApplyNow(scene, L::kSetDemandCommand, L::SetDemandCommand{ mountain.Line, 3'000, 0, 0 });
        RunUntil(scene, At(10, 30));
        const auto flow = GuestFlow::ReadLift(scene, mountain.Line);
        ASSERT_TRUE(flow);
        ASSERT_EQ(GuestFlow::ReasonOf(*flow), GuestFlow::QueueReason::Full);
        ExpectSaid(scene, mountain.Lift, Cause::LongQueue, Level::Warning, GuestFlow::DescribeQueue(*flow));
        const auto about = Problems::About(scene, mountain.Lift);
        EXPECT_EQ(about[0].Helps.ToView(), GuestFlow::DescribeRemedy(*flow));
        EXPECT_EQ(about[0].What.ToView(), std::format("Lift #{}: {}", mountain.Lift, GuestFlow::QueueLine(flow->Waiting, flow->WaitSeconds, true)));
    }

    // #2293: one row for the lift, from the hour its average wait passes what guests put up with to midnight,
    // whether there is a queue at the moment or not.
    TEST_F(KestrelProblems, TheLiftThatHoldsEverythingUpIsOneRowAllDay)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        Economy::Ensure(scene).MarketPercent = 0; // only the riders below
        const Mountain busy = Build(scene, 1), quiet = Build(scene, 2);
        Open(scene, busy);
        Open(scene, quiet);
        const auto rows = [&]
        {
            TArray<Problem> queues;
            for (const Problem& problem : Problems::Collect(scene))
                if (problem.Cause == Cause::LongQueue)
                    queues.Add(problem);
            return queues;
        };
        const auto expectOne = [&](Level level, const std::string& what, bool evening = false)
        {
            const auto listed = rows();
            ASSERT_EQ(listed.Num(), 1);
            EXPECT_EQ(listed[0].Level, level);
            EXPECT_EQ(listed[0].What.ToView(), what);
            EXPECT_EQ(listed[0].Lift, busy.Line);
            const u32 seconds = Economy::Find(scene)->Ahead.BottleneckWaitSeconds;
            ASSERT_GT(seconds, Guests::Tuning::kToleratedWaitSeconds);
            const u32 minutes = (seconds + 30) / 60;
            // The lift's own panel says the same (Overlay_GetQueue).
            const auto flow = GuestFlow::ReadLift(scene, busy.Line);
            ASSERT_TRUE(flow);
            const std::string panel = GuestFlow::DescribeQueue(*flow);
            if (evening)
            {
                EXPECT_EQ(listed[0].Why.ToView(), std::format("Guests waited {} min on average.", minutes));
                EXPECT_EQ(panel, std::format("It held everything up today: guests waited {} min on average.", minutes));
            }
            else
            {
                EXPECT_TRUE(panel.ends_with(std::format(" It holds everything up today: guests waited {} min on average.", minutes))) << panel;
                EXPECT_EQ(listed[0].Why.ToView(), panel);
            }
            EXPECT_EQ(listed[0].Helps.ToView(), GuestFlow::DescribeRemedy(*flow));
            EXPECT_FALSE(listed[0].Helps.IsEmpty());
        };
        const std::string holds = std::format("Lift #{}: holds everything up today", busy.Lift);

        ApplyNow(scene, L::kSetDemandCommand, L::SetDemandCommand{ busy.Line, 3'000, 0, 0 });
        ApplyNow(scene, L::kSetDemandCommand, L::SetDemandCommand{ quiet.Line, 60, 0, 0 });
        RunUntil(scene, At(11, 30));
        auto flow = GuestFlow::ReadLift(scene, busy.Line);
        ASSERT_TRUE(flow && GuestFlow::QueueStaysLong(*flow));
        expectOne(Level::Warning, std::format("Lift #{}: {}", busy.Lift, GuestFlow::QueueLine(flow->Waiting, flow->WaitSeconds, true)));

        // Nobody comes any more: the queue gets shorter by itself, the day's average stays.
        ApplyNow(scene, L::kSetDemandCommand, L::SetDemandCommand{ busy.Line, 0, 0, 0 });
        RunUntil(scene, At(12));
        flow = GuestFlow::ReadLift(scene, busy.Line);
        ASSERT_TRUE(flow && !GuestFlow::QueueStaysLong(*flow));
        expectOne(Level::Note, holds);

        // A lift that stands still says why, and nothing about its queue.
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ busy.Lift, C::Weather });
        EXPECT_TRUE(rows().IsEmpty());
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ busy.Lift, 0 });

        // The evening, when the player plans the next lift, and then a new day.
        RunUntil(scene, At(21));
        ASSERT_EQ(L::StatusOf(scene, *L::FindLift(*L::Find(scene), busy.Line)).Cause, L::StopCause::AfterHours);
        expectOne(Level::Note, std::format("Lift #{}: held everything up today", busy.Lift), true);
        RunUntil(scene, At(25));
        EXPECT_TRUE(rows().IsEmpty());
        EXPECT_EQ(GuestFlow::ReadLift(scene, busy.Line)->BottleneckSeconds, 0u);
    }

    TEST_F(KestrelProblems, APisteSaysWhatThePatrolOwesIt)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain mountain = Build(scene, 1);
        Open(scene, mountain);
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
        RunUntil(scene, At(9));
        ASSERT_TRUE(P::IsUnswept(*P::Find(scene), 221));
        ExpectSaid(scene, mountain.Run, Cause::Unswept, Level::Warning, P::Describe(P::SweepState::Pending, false));
        // The player's word that it need not wait: said at the piste, no problem.
        ApplyNow(scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 221, static_cast<u32>(P::SweepOrder::Waived), 0 });
        ExpectSaid(scene, mountain.Run, Cause::Unswept, Level::Expected, P::Describe(P::SweepState::Pending, false));
        ApplyNow(scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 221, static_cast<u32>(P::SweepOrder::Normal), 0 });
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
        const auto about = Problems::About(scene, mountain.Run);
        ASSERT_FALSE(about.IsEmpty());
        EXPECT_EQ(about[0].Cause, Cause::SweepPending) << about[0].Why.ToView();
        EXPECT_EQ(about[0].Level, Level::Note) << "guests are kept off it while the lifts run, and the crew is on its way";
        // Before the patrol has looked at a piste that has just opened, or has a record of a new one: the same.
        auto& patrol = *P::Find(scene);
        for (auto& sweep : patrol.Runs)
            sweep.State = P::SweepState::Closed;
        ExpectSaid(scene, mountain.Run, Cause::SweepPending, Level::Note, P::Describe(P::SweepState::Pending, true));
        patrol.Runs.Reset();
        ExpectSaid(scene, mountain.Run, Cause::SweepPending, Level::Note, P::Describe(P::SweepState::Pending, true));
        patrol.AutomaticCrew = false;
        ExpectSaid(scene, mountain.Run, Cause::Unswept, Level::Warning, P::Describe(P::SweepState::Pending, false));
    }

    // A hurt skier nobody has reached is the worst thing in the list, at its piste.
    TEST_F(KestrelProblems, AHurtSkierComesFirstUntilHelpIsThere)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain mountain = Build(scene, 1);
        Open(scene, mountain);
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, 0, static_cast<u32>(P::SweepPolicy::Off), 0 });
        RunUntil(scene, At(9));
        auto& patrol = *P::Find(scene);
        patrol.Tasks.Add({ .Id = 1, .Subject = 1, .Segment = 221, .ReportedAt = Clock::Now(scene), .Kind = P::TaskKind::Crash });
        const auto list = Problems::Collect(scene);
        ASSERT_FALSE(list.IsEmpty());
        EXPECT_EQ(list[0].Cause, Cause::SkierHurt);
        EXPECT_EQ(list[0].Level, Level::Serious);
        EXPECT_TRUE(list[0].Things.Contains(mountain.Run));
        EXPECT_EQ(list[0].Why.ToView(), std::format("The valley rescue is there in {} min.", P::Tuning::kOutsideHelpSeconds / 60));
        EXPECT_TRUE(list[0].Helps.ToView().starts_with("Hire a ski patrol")) << "nobody is hired";
        // Closing the piste does not make them well.
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ mountain.Run, C::Weather });
        EXPECT_NE(FindCause(Problems::Collect(scene), Cause::SkierHurt), nullptr);
        patrol.Tasks[0].State = P::TaskState::Working;
        patrol.Tasks[0].Patroller = 1;
        patrol.Tasks[0].ReachedAt = Clock::Now(scene);
        EXPECT_EQ(FindCause(Problems::Collect(scene), Cause::SkierHurt), nullptr) << "somebody is with them";
    }

    // The slice valley in a January on bare ground: a tow and its piste.
    TEST(KestrelProblemsInTheValley, TheFirstTowSaysWhatIsMissingStepByStep)
    {
        Ref<Scene> world;
        ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(world));
        Scene& scene = *world;
        const auto& records = C::Find(scene)->Records;
        const u64 tow = records[0].Id, run = records.Last().Id;
        ExpectSaid(scene, tow, Cause::NotOpen, Level::Note, C::Describe(C::Lifecycle::Red));

        ApplyNow(scene, C::kTest, C::ObjectCommand{ tow });
        RunUntil(scene, At(0, 5));
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ tow });
        const auto closed = Problems::About(scene, tow);
        const auto* way = FindCause(closed, Cause::ReturnClosed);
        ASSERT_NE(way, nullptr) << "an open tow, and its piste is closed";
        EXPECT_EQ(way->Level, Level::Warning);

        ApplyNow(scene, C::kOpen, C::ObjectCommand{ run });
        const auto opened = Problems::About(scene, tow);
        way = FindCause(opened, Cause::ReturnClosed);
        ASSERT_NE(way, nullptr) << "guests still cannot come down: the piste has no snow";
        EXPECT_EQ(way->Why, Problems::Of(World::Link::Closed, true, true, false)->Why) << "and there is nothing left to open";
        EXPECT_EQ(way->Level, Level::Expected);
        const auto piste = Problems::About(scene, run);
        const auto* bare = FindCause(piste, Cause::NoSnow);
        ASSERT_NE(bare, nullptr) << "this January starts on bare ground";
        EXPECT_TRUE(bare->Why.ToView().starts_with("It has 0 of ")) << bare->Why.ToView();
        EXPECT_EQ(FindCause(piste, Cause::ReturnClosed), nullptr) << "no other piste is closed";
        EXPECT_EQ(bare->What.ToView(), "Larch Meadow lacks snow");
        const auto list = Problems::Collect(scene);
        ASSERT_NE(FindCause(list, Cause::NoSnow), nullptr);

        // Undone, the piste is gone from the list and the tow has no way back at all.
        ApplyNow(scene, C::kClose, C::ObjectCommand{ run });
        ApplyNow(scene, C::kDemolish, C::ObjectCommand{ run });
        EXPECT_TRUE(Problems::About(scene, run).IsEmpty());
        ExpectSaid(scene, tow, Cause::NoReturn, Level::Serious, Problems::Of(World::Link::Missing, true, false, false)->Why.ToView());
    }

    // Higher up, where guests come only by another lift: it needs a way home, not one to its own bottom.
    TEST_F(KestrelProblems, ALiftReachedByAnotherNeedsAWayHome)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 tow = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), upper = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 100.0f);
        const u64 across = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f), home = Place(scene, C::Kind::Trail, "kestrel.work.trail", 125.0f);
        const auto base = FirstDescent::kBase;
        const auto up = [&](i32 metres)
        { return N::Point{ base.X, base.Z - metres * 100 }; };
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, up(1'250), N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 20, up(1'170), N::NodeKind::LiftStation, upper });
        ApplyNow(scene, N::kEditNode, N::Node{ 21, up(1'330), N::NodeKind::LiftStation, upper });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, tow });
        ApplyNow(scene, N::kEditLift, N::Link{ 102, 20, 21, 300, 200, upper });
        EXPECT_NE(FindCause(Problems::About(scene, upper), Cause::NoAccess), nullptr) << "nobody gets to it: more than 15 minutes on foot";
        AddPiste(scene, 201, 11, 20, across);
        const auto stranded = Problems::About(scene, upper);
        EXPECT_EQ(FindCause(stranded, Cause::NoAccess), nullptr) << "the tow and a piste lead there";
        EXPECT_NE(FindCause(stranded, Cause::NoReturn), nullptr) << "and nothing leads home";
        EXPECT_NE(FindCause(Problems::About(scene, tow), Cause::NoReturn), nullptr) << "nor from the tow";

        // Round and round up there: the lift and its piste are one row.
        const u64 loop = Place(scene, C::Kind::Trail, "kestrel.work.trail", 150.0f);
        AddPiste(scene, 203, 21, 20, loop);
        for (const u64 lift : { tow, upper })
            ApplyNow(scene, C::kTest, C::ObjectCommand{ lift });
        RunUntil(scene, At(9));
        for (const u64 thing : { tow, upper, across, loop })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ thing });
        const auto nowhere = Problems::OfWayHome(World::Link::Missing, false, false);
        ExpectSaid(scene, upper, Cause::NoReturn, Level::Serious, nowhere->Why.ToView());
        ExpectSaid(scene, loop, Cause::NoReturn, Level::Serious, nowhere->Why.ToView());
        const auto circling = Problems::Collect(scene);
        EXPECT_EQ(std::ranges::count_if(circling, [&](const Problem& row)
                                        { return row.Why == nowhere->Why; }),
                  1);

        // Built and closed: whoever is up there does not get home, whatever they ride or ski.
        AddPiste(scene, 202, 21, 10, home);
        const auto closed = Problems::OfWayHome(World::Link::Closed, false, false);
        for (const u64 thing : { tow, upper, across, loop })
        {
            SCOPED_TRACE(thing);
            const auto about = Problems::About(scene, thing);
            const auto* way = FindCause(about, Cause::ReturnClosed);
            ASSERT_NE(way, nullptr);
            EXPECT_EQ(way->Why, closed->Why);
            EXPECT_EQ(way->Level, Level::Warning);
            EXPECT_EQ(FindCause(about, Cause::NoReturn), nullptr);
        }
        EXPECT_NE(FindCause(Problems::Collect(scene), Cause::ReturnClosed), nullptr);

        // Open, the round over both lifts is whole: none of them needs a way of its own.
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ home });
        for (const u64 thing : { tow, upper, across, loop, home })
        {
            SCOPED_TRACE(thing);
            const auto about = Problems::About(scene, thing);
            for (const Cause cause : { Cause::NoAccess, Cause::NoReturn, Cause::ReturnClosed })
                EXPECT_EQ(FindCause(about, cause), nullptr);
        }

        // A short way down that is closed changes nothing while the round is open.
        const u64 direct = Place(scene, C::Kind::Trail, "kestrel.work.trail", 175.0f);
        AddPiste(scene, 204, 11, 10, direct);
        EXPECT_EQ(FindCause(Problems::About(scene, tow), Cause::ReturnClosed), nullptr);
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ direct });

        // Nobody gets up there any more: the lift and the pistes behind the closed one say so, the tow works.
        ApplyNow(scene, C::kClose, C::ObjectCommand{ across });
        const auto shut = Problems::OfWayThere(false, false);
        for (const u64 thing : { upper, loop, home })
        {
            SCOPED_TRACE(thing);
            const auto about = Problems::About(scene, thing);
            const auto* way = FindCause(about, Cause::NoAccess);
            ASSERT_NE(way, nullptr);
            EXPECT_EQ(way->Why, shut->Why);
        }
        EXPECT_NE(FindCause(Problems::Collect(scene), Cause::NoAccess), nullptr);
        EXPECT_EQ(FindCause(Problems::About(scene, tow), Cause::ReturnClosed), nullptr);
    }

    // Two lifts near the coach stop: guests go home from any station they walk to (#2209), and cannot ski to a closed one.
    TEST_F(KestrelProblems, HomeIsAnyStationGuestsWalkTo)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 first = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), second = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 100.0f);
        const u64 run = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, first });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, { base.X, base.Z - 60'000 }, N::NodeKind::LiftStation, first });
        ApplyNow(scene, N::kEditNode, N::Node{ 30, { base.X + 3'000, base.Z }, N::NodeKind::LiftStation, second });
        ApplyNow(scene, N::kEditNode, N::Node{ 31, { base.X + 10'000, base.Z - 60'000 }, N::NodeKind::LiftStation, second });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, first });
        ApplyNow(scene, N::kEditLift, N::Link{ 102, 30, 31, 300, 200, second });
        AddPiste(scene, 201, 11, 30, run);
        for (const u64 lift : { first, second })
            ApplyNow(scene, C::kTest, C::ObjectCommand{ lift });
        RunUntil(scene, At(9));
        for (const u64 thing : { first, second, run })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ thing });
        for (const u64 thing : { first, run })
            EXPECT_EQ(FindCause(Problems::About(scene, thing), Cause::NoReturn), nullptr) << thing << ": the other lift's station is as near to the coach";
        EXPECT_NE(FindCause(Problems::About(scene, second), Cause::NoReturn), nullptr) << "nothing leads down from its top";

        // On by that lift and down again to the first station: a round.
        const u64 back = Place(scene, C::Kind::Trail, "kestrel.work.trail", 125.0f);
        AddPiste(scene, 202, 31, 10, back);
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ back });
        for (const u64 thing : { first, second, run, back })
        {
            SCOPED_TRACE(thing);
            const auto about = Problems::About(scene, thing);
            for (const Cause cause : { Cause::NoAccess, Cause::NoReturn, Cause::ReturnClosed })
                EXPECT_EQ(FindCause(about, cause), nullptr);
        }

        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ second, C::Weather });
        for (const u64 thing : { first, run })
            EXPECT_NE(FindCause(Problems::About(scene, thing), Cause::ReturnClosed), nullptr) << thing;
        EXPECT_TRUE(FindCause(Problems::About(scene, second), Cause::ClosedForNow)) << "the lift says it for the piste beside it";
        EXPECT_EQ(FindCause(Problems::About(scene, back), Cause::NoReturn), nullptr) << "the piste itself leads home";
        // Closed for the night as the player set it: nothing is missing.
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ second, C::Daily });
        for (const u64 thing : { first, run, back })
            EXPECT_FALSE(FindCause(Problems::About(scene, thing), Cause::ReturnClosed) || FindCause(Problems::About(scene, thing), Cause::NoAccess)) << thing;
    }

    // A round that is built and open serves nobody while a lift on it stands still or the patrol holds a piste on it.
    TEST_F(KestrelProblems, APisteSaysWhenTheRoundItIsOnDoesNotWorkNow)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 first = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), second = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 100.0f), third = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 250.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, first });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, { base.X, base.Z - 60'000 }, N::NodeKind::LiftStation, first });
        ApplyNow(scene, N::kEditNode, N::Node{ 30, { base.X + 3'000, base.Z }, N::NodeKind::LiftStation, second });
        ApplyNow(scene, N::kEditNode, N::Node{ 31, { base.X + 10'000, base.Z - 60'000 }, N::NodeKind::LiftStation, second }); // too far to walk to from 11
        ApplyNow(scene, N::kEditNode, N::Node{ 50, { base.X - 3'000, base.Z }, N::NodeKind::LiftStation, third });
        ApplyNow(scene, N::kEditNode, N::Node{ 51, { base.X - 10'000, base.Z - 60'000 }, N::NodeKind::LiftStation, third });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, first });
        ApplyNow(scene, N::kEditLift, N::Link{ 102, 30, 31, 300, 200, second });
        ApplyNow(scene, N::kEditLift, N::Link{ 103, 50, 51, 300, 200, third });
        for (const u64 lift : { first, second, third })
            ApplyNow(scene, C::kTest, C::ObjectCommand{ lift });
        RunUntil(scene, At(9));
        const auto piste = [&](f32 x, N::Id id, N::Id from, N::Id to)
        {
            const u64 record = Place(scene, C::Kind::Trail, "kestrel.work.trail", x);
            AddPiste(scene, id, from, to, record);
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ record });
            return record;
        };
        for (const u64 lift : { first, second, third })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ lift });
        const u64 run = piste(125.0f, 201, 11, 30), back = piste(150.0f, 202, 31, 10);
        const auto operate = [&](N::Id line, u64 record)
        { ApplyNow(scene, L::kRegisterCommand, L::RegisterLiftCommand{ line, ContentRef::FromId("kestrel.lift.t_bar"), record, 600, 0 }); };
        // `why` is empty for a piste that guests can take now.
        const auto expect = [&](u64 thing, Cause cause, std::string_view why)
        {
            SCOPED_TRACE(why);
            const auto about = Problems::About(scene, thing);
            for (const Cause missing : { Cause::NoAccess, Cause::NoReturn, Cause::ReturnClosed, Cause::LiftStopped, Cause::SweepPending, Cause::WayHeld })
            {
                const auto* said = FindCause(about, missing);
                ASSERT_EQ(said != nullptr, !why.empty() && missing == cause) << static_cast<u32>(missing);
                if (said)
                {
                    EXPECT_EQ(said->Why.ToView(), why);
                }
            }
        };

        // The first lift runs, the second one has nobody and nothing to run it.
        operate(101, first);
        ASSERT_EQ(L::StatusOf(scene, *L::FindLift(*L::Find(scene), 101)).Cause, L::StopCause::None);
        expect(run, Cause::LiftStopped, ""); // down to the next lift's station, from where guests walk home (#2209)
        expect(back, Cause::LiftStopped, "Its lift does not run.");
        EXPECT_EQ(FindCause(Problems::Collect(scene), Cause::LiftStopped), nullptr) << "the lift itself is in the list";

        // The second lift's own piste, and a round by the first lift alone that takes in the same piste.
        const u64 direct = piste(175.0f, 203, 31, 30);
        expect(direct, Cause::LiftStopped, "Its lift does not run.");
        const u64 across = piste(200.0f, 204, 11, 31), home = piste(225.0f, 205, 30, 10);
        for (const u64 thing : { run, back, direct, across, home })
            expect(thing, Cause::LiftStopped, "");

        // Swept itself, and only to be reached over one that is not.
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
        RunUntil(scene, At(9, 1));
        auto& patrol = *P::Find(scene);
        ASSERT_TRUE(patrol.Started);
        const auto sweep = [&](N::Id waits)
        {
            for (auto& swept : patrol.Runs)
                swept.State = swept.Segment == waits ? P::SweepState::Pending : P::SweepState::Swept;
        };
        sweep(204);
        ASSERT_TRUE(P::HoldsRun(patrol, 204));
        expect(across, Cause::SweepPending, P::Describe(P::SweepState::Pending, true));
        for (const u64 thing : { direct, back })
            expect(thing, Cause::WayHeld, "A piste on the way waits for the patrol's sweep.");
        for (const u64 thing : { run, home })
            expect(thing, Cause::WayHeld, "");
        // With the second lift running there is another way up there.
        operate(102, second);
        for (const u64 thing : { run, back, direct, home })
            expect(thing, Cause::WayHeld, "");
        sweep(0);
        for (const u64 thing : { run, back, direct, across, home })
            expect(thing, Cause::WayHeld, "");

        // The third lift stands still. Its piste is cut off with it, until a round over the two that run takes it in.
        ApplyNow(scene, C::kClose, C::ObjectCommand{ across });
        const u64 own = piste(275.0f, 206, 51, 50);
        RunUntil(scene, At(9, 2)); // the patrol takes note of it
        sweep(0);
        expect(own, Cause::LiftStopped, "Its lift does not run.");
        (void)piste(300.0f, 207, 31, 51);
        (void)piste(325.0f, 208, 50, 10);
        RunUntil(scene, At(9, 3));
        sweep(0);
        expect(own, Cause::LiftStopped, "");
    }

    // Without snow and out of reach it says both: snow alone brings nobody there.
    TEST_F(KestrelProblems, APisteWithoutSnowSaysThatNobodyGetsToIt)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 lift = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), run = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 20, { base.X, base.Z - 120'000 }, N::NodeKind::LiftStation, lift });
        ApplyNow(scene, N::kEditNode, N::Node{ 21, { base.X, base.Z - 129'000 }, N::NodeKind::LiftStation, lift });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 20, 21, 300, 200, lift });
        AddPiste(scene, 201, 21, 20, run);
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ run });
        const auto& record = *std::ranges::find(C::Find(scene)->Records, run, &C::Record::Id);
        Simulation::WorldEntity(scene).AddOrReplaceComponent<KestrelSnowpackComponent>().Mountain.Operations.Add(
            { .Id = run, .Asset = record.Asset, .Kind = Snow::Service::Piste, .Cover = Snow::RunCover::Thin, .SnowMm = 50 });
        const auto about = Problems::About(scene, run);
        ASSERT_FALSE(about.IsEmpty());
        EXPECT_EQ(about[0].Cause, Cause::NoSnow) << "the snow first";
        const auto* reach = FindCause(about, Cause::NoAccess);
        ASSERT_NE(reach, nullptr);
        EXPECT_EQ(reach->Level, Level::Expected) << "said at the piste: the list has its snow";
    }

    // An open lift that carries nobody because its piste lacks snow says so in the list, with the reason, while
    // the rest of the resort works. The owner's 925 m chairlift ran empty for a winter and nothing said why.
    TEST_F(KestrelProblems, AnOpenLiftWithoutASnowyWayBackIsInTheList)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 tow = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), chair = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 100.0f);
        const u64 easy = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f), back = Place(scene, C::Kind::Trail, "kestrel.work.trail", 125.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, { base.X, base.Z - 30'000 }, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 20, { base.X + 7'000, base.Z }, N::NodeKind::LiftStation, chair });
        ApplyNow(scene, N::kEditNode, N::Node{ 21, { base.X + 20'000, base.Z - 30'000 }, N::NodeKind::LiftStation, chair });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, tow });
        ApplyNow(scene, N::kEditLift, N::Link{ 102, 20, 21, 300, 200, chair });
        AddPiste(scene, 201, 11, 10, easy);
        AddPiste(scene, 202, 21, 20, back);
        for (const u64 lift : { tow, chair })
            ApplyNow(scene, C::kTest, C::ObjectCommand{ lift });
        RunUntil(scene, At(9));
        for (const u64 thing : { tow, chair, easy, back })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ thing });
        ApplyNow(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 101, ContentRef::FromId("kestrel.lift.t_bar"), tow, 600, 0 });
        ApplyNow(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 102, ContentRef::FromId("kestrel.lift.t_bar"), chair, 600, 0 });
        EXPECT_EQ(FindCause(Problems::About(scene, chair), Cause::ReturnClosed), nullptr);

        const auto cover = [&](u64 run, Snow::RunCover covered)
        {
            const auto& record = *std::ranges::find(C::Find(scene)->Records, run, &C::Record::Id);
            auto world = Simulation::WorldEntity(scene);
            auto& snow = world.HasComponent<KestrelSnowpackComponent>() ? world.GetComponent<KestrelSnowpackComponent>() : world.AddComponent<KestrelSnowpackComponent>();
            snow.Mountain.Operations.RemoveAll([&](const auto& known)
                                               { return known.Id == run; });
            snow.Mountain.Operations.Add({ .Id = run, .Asset = record.Asset, .Kind = Snow::Service::Piste, .Cover = covered, .SnowMm = covered == Snow::RunCover::Open ? 400 : 50 });
        };
        cover(easy, Snow::RunCover::Open);
        cover(back, Snow::RunCover::Thin);
        const auto about = Problems::About(scene, chair);
        const auto* way = FindCause(about, Cause::ReturnClosed);
        ASSERT_NE(way, nullptr);
        EXPECT_EQ(way->Level, Level::Note);
        EXPECT_NE(way->Why.ToView().find("snow"), std::string_view::npos) << way->Why.ToView();
        const auto words = [](const TArray<Problem>& problems)
        {
            const auto* row = FindCause(problems, Cause::ReturnClosed);
            return row ? std::string(row->What.ToView()) : std::string();
        };
        EXPECT_TRUE(words(about).ends_with(" carries nobody: its pistes lack snow")) << words(about);
        EXPECT_EQ(words(Problems::Collect(scene)), words(about)) << "and it is in the list, in the same words";
        // Before the first snow all of them wait, and the pistes say so.
        cover(easy, Snow::RunCover::Thin);
        way = nullptr;
        const auto early = Problems::About(scene, chair);
        way = FindCause(early, Cause::ReturnClosed);
        ASSERT_NE(way, nullptr);
        EXPECT_EQ(way->Level, Level::Expected);
    }

    // The last 40 m back to the lift are on foot, and after a storm nobody wades through: the lift carries nobody, and the
    // reason is not a lack of snow.
    TEST_F(KestrelProblems, AWayOnFootBuriedInSnowIsInTheList)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel, true));
        const u64 tow = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f), easy = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, { base.X, base.Z - 30'000 }, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 15, { base.X, base.Z - 4'000 }, N::NodeKind::Junction });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, tow });
        N::CorridorEdit corridor;
        corridor.Edge = { 201, 11, 15, 300, 200, easy };
        corridor.SampleCount = 2;
        corridor.Samples[0] = { { base.X, base.Z - 30'000 }, 5'000, 3'000 };
        corridor.Samples[1] = { { base.X, base.Z - 4'000 }, static_cast<i32>(C::Find(scene)->Records[0].Supports[0].Ground * 100.0), 3'000 };
        ApplyNow(scene, N::kEditCorridor, corridor);
        ApplyNow(scene, C::kTest, C::ObjectCommand{ tow });
        RunUntil(scene, At(9));
        for (const u64 thing : { tow, easy })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ thing });
        ApplyNow(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 101, ContentRef::FromId("kestrel.lift.t_bar"), tow, 600, 0 });

        auto world = Simulation::WorldEntity(scene);
        ASSERT_TRUE(world.HasComponent<KestrelSnowpackComponent>()) << "the georeferenced parcel must have a snow field";
        auto& field = world.GetComponent<KestrelSnowpackComponent>().Mountain;
        field.Operations.RemoveAll([&](const auto& known)
                                   { return known.Id == easy; });
        field.Operations.Add({ .Id = easy, .Asset = std::ranges::find(C::Find(scene)->Records, easy, &C::Record::Id)->Asset, .Kind = Snow::Service::Piste, .Cover = Snow::RunCover::Open, .SnowMm = 400 });
        const auto snow = [&](const Snowpack::Column& column)
        {
            const auto cell = [](i32 centimetres)
            { return static_cast<i32>((static_cast<f32>(centimetres) * 0.01f + 4'096.0f) / 8192.0f * static_cast<f32>(Snow::kResolution)); };
            field.Grid[field.Grid.Index(cell(base.X), cell(base.Z - 2'000))].Snow = column;
        };
        snow({ .Old = 60'000 });
        EXPECT_EQ(FindCause(Problems::About(scene, tow), Cause::ReturnClosed), nullptr);
        EXPECT_TRUE(Problems::OnFootFrom(scene, easy).starts_with("Guests walk from here to "));
        snow({ .Fresh = 80'000 });
        EXPECT_EQ(Problems::OnFootFrom(scene, easy), "") << "not while the snow is too deep";
        const auto about = Problems::About(scene, tow);
        const auto* way = FindCause(about, Cause::ReturnClosed);
        ASSERT_NE(way, nullptr);
        EXPECT_EQ(way->Why, Problems::OfDeepWay(true)->Why);
        EXPECT_EQ(way->Level, Level::Note);
        EXPECT_NE(FindCause(Problems::Collect(scene), Cause::ReturnClosed), nullptr) << "and it is in the list";

        // Deep snow anywhere on the way is in the way, not only in its middle.
        const f32 x = static_cast<f32>(base.X) * 0.01f;
        f32 edge = static_cast<f32>(base.Z) * 0.01f - 20.0f;
        for (u32 i = 0; i < 400 && Snow::LooseAt(scene, { x, edge }) > Guests::Tuning::kFootLooseSnow; ++i)
            edge += 1.0f;
        ASSERT_LT(Snow::LooseAt(scene, { x, edge }), Guests::Tuning::kFootLooseSnow) << "the snow ends somewhere";
        EXPECT_TRUE(Guests::IsTooDeep(scene, { .X = x, .Z = edge + 5.0f, .HalfZ = 20.0f }));
        EXPECT_FALSE(Guests::IsTooDeep(scene, { .X = x, .Z = edge + 21.0f, .HalfZ = 20.0f }));
    }

    // In the valley people walk further, round houses. A T-bar's track they cannot go round.
    TEST_F(KestrelProblems, NobodyWalksOverATBarsTrackOrThroughAHouseInTheValley)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const auto base = FirstDescent::kBase;
        const auto lift = [&](N::Id line, N::Id bottom, N::Point at, f32 x)
        {
            const u64 record = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", x);
            ApplyNow(scene, N::kEditNode, N::Node{ bottom, at, N::NodeKind::LiftStation, record });
            ApplyNow(scene, N::kEditNode, N::Node{ bottom + 1, { at.X, at.Z - 30'000 }, N::NodeKind::LiftStation, record });
            ApplyNow(scene, N::kEditLift, N::Link{ line, bottom, bottom + 1, 300, 200, record });
        };
        const auto joins = [&](N::Id from, N::Id to)
        {
            return std::ranges::any_of(Guests::FootLinksOf(scene, *N::Find(scene)), [&](const Guests::FootLink& link)
                                       { return link.From == from && link.To == to; });
        };
        lift(101, 10, base, 50.0f);
        lift(102, 20, { base.X + 8'000, base.Z }, 75.0f);
        EXPECT_TRUE(joins(10, 20)) << "80 m along the valley";
        lift(103, 30, { base.X + 4'000, base.Z + 3'000 }, 100.0f);
        EXPECT_FALSE(joins(10, 20)) << "the third lift's track lies between them";

        // 22 m apart, and the same with a house of the village between.
        const auto house = Arrival::Places::kHouses[3].At;
        lift(104, 40, { house.X - 1'100, house.Z }, 125.0f);
        lift(105, 50, { house.X + 1'100, house.Z }, 150.0f);
        EXPECT_FALSE(joins(40, 50));
        lift(106, 60, { base.X - 30'000, base.Z }, 175.0f);
        lift(107, 70, { base.X - 27'800, base.Z }, 200.0f);
        EXPECT_TRUE(joins(60, 70));
    }

    // A descent of two pistes: the lower one says that the upper one is closed.
    TEST_F(KestrelProblems, TheLowerPisteOfADescentNeedsTheUpperOne)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene, FirstDescent::kParcel));
        const u64 tow = Place(scene, C::Kind::Lift, "kestrel.lift.t_bar", 50.0f);
        const u64 feed = Place(scene, C::Kind::Trail, "kestrel.work.trail", 75.0f), lower = Place(scene, C::Kind::Trail, "kestrel.work.trail", 100.0f);
        const auto base = FirstDescent::kBase;
        ApplyNow(scene, N::kEditNode, N::Node{ 10, base, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 11, { base.X, base.Z - 60'000 }, N::NodeKind::LiftStation, tow });
        ApplyNow(scene, N::kEditNode, N::Node{ 15, { base.X, base.Z - 30'000 }, N::NodeKind::Junction });
        ApplyNow(scene, N::kEditLift, N::Link{ 101, 10, 11, 300, 200, tow });
        AddPiste(scene, 201, 11, 15, feed);
        AddPiste(scene, 202, 15, 10, lower);
        ApplyNow(scene, C::kTest, C::ObjectCommand{ tow });
        RunUntil(scene, At(9));
        for (const u64 thing : { tow, lower })
            ApplyNow(scene, C::kOpen, C::ObjectCommand{ thing });
        for (const u64 thing : { tow, lower })
            EXPECT_NE(FindCause(Problems::About(scene, thing), Cause::ReturnClosed), nullptr) << thing;
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ feed });
        for (const u64 thing : { tow, lower })
            EXPECT_EQ(FindCause(Problems::About(scene, thing), Cause::ReturnClosed), nullptr) << thing;

        // A round that only crosses a piste in its middle does not serve it.
        const u64 crossing = Place(scene, C::Kind::Trail, "kestrel.work.trail", 125.0f);
        ApplyNow(scene, N::kEditNode, N::Node{ 40, { base.X - 20'000, base.Z - 40'000 }, N::NodeKind::Junction });
        ApplyNow(scene, N::kEditNode, N::Node{ 41, { base.X + 20'000, base.Z - 20'000 }, N::NodeKind::Junction });
        AddRun(scene, 203, 40, 15, crossing);
        AddPiste(scene, 204, 15, 41, crossing);
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ crossing });
        EXPECT_NE(FindCause(Problems::About(scene, crossing), Cause::NoReturn), nullptr);
    }

    TEST_F(KestrelProblems, DebtComesFirstAndHasNoPlace)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        (void)Build(scene, 1);
        auto& ledger = *Ledger::Find(scene);
        const auto cash = Ledger::Balance(*Ledger::FindBook(ledger, C::kBook), Ledger::Account::Cash);
        ASSERT_EQ(Ledger::RecordExpense(ledger, C::kBook, { 1958, 1 }, Ledger::ExpenseCategory::OtherExpense, cash + 50'000), Ledger::PostingError::None);
        const auto list = Problems::Collect(scene);
        ASSERT_GE(list.Num(), 2);
        EXPECT_EQ(list[0].Cause, Cause::Debt);
        EXPECT_EQ(list[0].Level, Level::Serious);
        EXPECT_EQ(list[0].Why.ToView(), "Cash is -500.");
        EXPECT_TRUE(list[0].Things.IsEmpty());
    }

    // What the player can put right leaves the list with its cause, not at midnight and not an hour later. What counts
    // the day's guests stays until midnight on purpose (GuestsHungry, GuestsCold), and a queue is read once an hour.
    TEST_F(KestrelProblems, WhatWasPutRightLeavesTheListAtOnce)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain mountain = Build(scene, 1);
        const auto listed = [&](Cause cause)
        { return FindCause(Problems::Collect(scene), cause) != nullptr; };

        // 1. NotOpen -> cleared when tested & opened.
        EXPECT_TRUE(listed(Cause::NotOpen));
        ApplyNow(scene, C::kTest, C::ObjectCommand{ mountain.Lift });
        // 2. TestRun -> said at the lift only, as it is expected, and cleared when the test ends and the lift opens by itself.
        EXPECT_NE(FindCause(Problems::About(scene, mountain.Lift), Cause::TestRun), nullptr);
        RunUntil(scene, At(9));
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ mountain.Run });
        EXPECT_FALSE(listed(Cause::NotOpen));
        EXPECT_EQ(FindCause(Problems::About(scene, mountain.Lift), Cause::TestRun), nullptr);

        // 3. NoOperator -> cleared when staffing is satisfied.
        ApplyNow(scene, L::kSetOperatorLimitCommand, L::SetOperatorLimitCommand{ 0 });
        ApplyNow(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 0, 0 });
        EXPECT_TRUE(listed(Cause::NoOperator));
        ApplyNow(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
        EXPECT_FALSE(listed(Cause::NoOperator));

        // 4. ClosedForNow (temporary closure) -> cleared when closure ends.
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ mountain.Lift, C::Weather });
        EXPECT_TRUE(listed(Cause::ClosedForNow));
        ApplyNow(scene, C::kSetClosures, C::ClosuresCommand{ mountain.Lift, 0 });
        EXPECT_FALSE(listed(Cause::ClosedForNow));

        // 5. WindStop -> cleared when wind drops.
        Entity ground = scene.TryGetEntityWithUUID(UUID(kTerrainId)).value_or(Entity{});
        ASSERT_TRUE(ground);
        ground.AddComponent<KestrelGeoReferenceComponent>().BaseElevationMetres = Weather::kValleyFloorMetres;
        auto& weather = ground.AddComponent<KestrelWeatherComponent>();
        Weather::OpenDay(scene, weather, Clock::ConfigOf(*Clock::Find(scene)), 0);
        weather.Today.Station.GustMetresPerSecond = weather.Today.Summit.GustMetresPerSecond = 120.0f;
        EXPECT_TRUE(listed(Cause::WindStop));
        weather.Today.Station.GustMetresPerSecond = weather.Today.Summit.GustMetresPerSecond = 2.0f;
        EXPECT_FALSE(listed(Cause::WindStop));

        // 6. Debt -> cleared when cash is restored.
        auto& ledger = *Ledger::Find(scene);
        const auto cash = Ledger::Balance(*Ledger::FindBook(ledger, C::kBook), Ledger::Account::Cash);
        ASSERT_EQ(Ledger::RecordExpense(ledger, C::kBook, { 1958, 1 }, Ledger::ExpenseCategory::OtherExpense, cash + 50'000), Ledger::PostingError::None);
        EXPECT_TRUE(listed(Cause::Debt));
        ASSERT_EQ(Ledger::RecordRevenue(ledger, C::kBook, { 1958, 1 }, Ledger::RevenueCategory::PassSales, cash + 50'000), Ledger::PostingError::None);
        EXPECT_FALSE(listed(Cause::Debt));

        // 7. NoSnow & NotGroomed -> cleared when snowpack & grooming outcome are healthy.
        const auto& runRecord = *std::ranges::find(C::Find(scene)->Records, mountain.Run, &C::Record::Id);
        auto& snow = Simulation::WorldEntity(scene).AddOrReplaceComponent<KestrelSnowpackComponent>().Mountain;
        snow.Operations.Add({ .Id = mountain.Run, .Asset = runRecord.Asset, .Kind = Snow::Service::Piste, .Cover = Snow::RunCover::Thin, .SnowMm = 50, .Result = Snow::Outcome::NoShift });
        EXPECT_TRUE(listed(Cause::NoSnow));
        snow.Operations.Last().Cover = Snow::RunCover::Open;
        snow.Operations.Last().SnowMm = 300;
        EXPECT_FALSE(listed(Cause::NoSnow));
        EXPECT_TRUE(listed(Cause::NotGroomed));
        snow.Operations.Last().Result = Snow::Outcome::Packed;
        EXPECT_FALSE(listed(Cause::NotGroomed));
        Simulation::WorldEntity(scene).RemoveComponent<KestrelSnowpackComponent>();

        // 8. Unswept & SweepPending -> cleared when patrol sweeps.
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
        auto* patrol = P::Find(scene);
        ASSERT_NE(patrol, nullptr);
        patrol->Started = true;
        patrol->Runs.Reset();
        EXPECT_TRUE(listed(Cause::Unswept));
        ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
        EXPECT_TRUE(listed(Cause::SweepPending));
        patrol->Runs.Add({ .Segment = 221, .State = P::SweepState::Swept });
        EXPECT_FALSE(listed(Cause::SweepPending));
        EXPECT_FALSE(listed(Cause::Unswept));

        // 9. SkierHurt -> cleared when patrol reaches the skier.
        patrol->Tasks.Add({ .Id = 999, .Subject = 1, .Segment = 221, .ReportedAt = Clock::Now(scene), .Kind = P::TaskKind::Crash });
        EXPECT_TRUE(listed(Cause::SkierHurt));
        patrol->Tasks.Last().State = P::TaskState::Working;
        patrol->Tasks.Last().Patroller = 1;
        patrol->Tasks.Last().ReachedAt = Clock::Now(scene);
        EXPECT_FALSE(listed(Cause::SkierHurt));
    }

    // Nothing reads the list but the player (G-17).
    TEST_F(KestrelProblems, ReadingTheListChangesNothing)
    {
        const auto day = [](Scene& scene, bool read)
        {
            StartWorld(scene);
            const Mountain mountain = Build(scene, 1);
            Open(scene, mountain);
            ApplyNow(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, static_cast<u32>(P::SweepPolicy::Automatic), 0 });
            ApplyNow(scene, L::kSetDemandCommand, L::SetDemandCommand{ mountain.Line, 2'000, 30, 30 });
            u32 rows = 0;
            for (u64 at = At(7); at <= At(18); at += 1'800)
            {
                RunUntil(scene, at);
                if (!read)
                    continue;
                const auto before = StateDigest::Compute(scene);
                rows += static_cast<u32>(Problems::Collect(scene).Num());
                for (const u64 thing : { mountain.Lift, mountain.Run })
                    rows += static_cast<u32>(Problems::About(scene, thing).Num());
                EXPECT_EQ(StateDigest::Compute(scene), before);
            }
            EXPECT_EQ(rows > 0, read);
            return StateDigest::Compute(scene);
        };
        const auto open = day(*m_Scene, true);
        auto other = Scene::Create();
        other->SetRenderingEnabled(false);
        other->PinGameContent();
        ResetWaterSystems();
        EXPECT_EQ(day(*other, false), open) << "the list open all day, or closed";
    }

    // Finding 6: if no open hut can be reached from a lift area, the problem list names the lift area
    // and notes that a built hut stands closed there.
    TEST_F(KestrelProblems, LiftAreaWithClosedHutAndNoOpenFoodIsNamedInProblemList)
    {
        Scene& scene = *m_Scene;
        ASSERT_NO_FATAL_FAILURE(StartWorld(scene));
        const Mountain mountain = Build(scene, 1);
        Open(scene, mountain);
        // Place a hut beside the lift's bottom station and leave it closed.
        const auto& net = *N::Find(scene);
        const auto& bottom = net.GetNodes().at(net.GetGraph().Segments.at(mountain.Line).From).Position;
        auto place = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0,
                                   static_cast<f32>(bottom.X) / 100.0f + 15.0f, static_cast<f32>(bottom.Z) / 100.0f);
        place.QuotedCost = C::QuotePlacement(scene, place).Cost;
        ApplyNow(scene, C::kPlace, place);
        const u64 hut = C::Find(scene)->Records.Last().Id;
        ApplyNow(scene, C::kClose, C::ObjectCommand{ hut }); // ensure closed even after Finding 13 auto-open

        const auto list = Problems::Collect(scene);
        const Problem* noFood = FindCause(list, Cause::NoFoodInReach);
        ASSERT_NE(noFood, nullptr);
        EXPECT_EQ(noFood->Level, Level::Warning);
        EXPECT_NE(noFood->What.ToView().find("Lift"), std::string_view::npos) << noFood->What.ToView();
        EXPECT_NE(noFood->Why.ToView().find("closed"), std::string_view::npos) << noFood->Why.ToView();
        EXPECT_NE(noFood->Helps.ToView().find("Open"), std::string_view::npos) << noFood->Helps.ToView();

        // Opening the hut clears the problem.
        ApplyNow(scene, C::kOpen, C::ObjectCommand{ hut });
        EXPECT_EQ(FindCause(Problems::Collect(scene), Cause::NoFoodInReach), nullptr);
    }
} // namespace Kestrel::Tests
