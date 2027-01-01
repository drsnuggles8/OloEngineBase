// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The ski patrol (issue #1857) on small mountains, driven through the game's
// commands and clock: an injured guest lies where it falls until help comes and
// is never billed (G-09, G-14); help comes sooner with more patrollers and a
// shorter way, and the wait reaches the guests' crash complaint and the response
// time #1860 reads (G-11); runs open once swept, with the player's three orders;
// wages; the avalanche duties #1739 uses; midnight; save, digest and refusals.
// The replay at every speed is the Patrol scenario of KestrelReplayTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace G = Guests;
    namespace L = Lifts;
    namespace N = PisteNetwork;
    namespace P = Patrol;

    namespace
    {
        constexpr u64 kTerrainId = 18857001;
        constexpr u64 kSiteId = 18857002;
        constexpr N::Id kHome = 1;
        // Mountain i (1 or 2): stations 10 i and 10 i + 1, lift 100 + i, long run
        // 220 + i from the top down, connectors 200 + i there and 210 + i back.
        constexpr N::Id kNearRun = 221;
        constexpr N::Id kFarRun = 222;

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return static_cast<u64>(hour) * 3'600 + static_cast<u64>(minute) * 60;
        }

        template<typename T>
        void Apply(Scene& scene, std::string_view command, const T& payload)
        {
            const auto receipt = scene.GetGameState().Commands.Submit(scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            const auto outcome = scene.GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        }

        template<typename T>
        void ExpectRefused(Scene& scene, std::string_view command, const T& payload, std::string_view reason)
        {
            const auto before = StateDigest::Compute(scene);
            const auto receipt = scene.GetGameState().Commands.Submit(scene, command, payload);
            EXPECT_FALSE(receipt.Accepted) << command;
            EXPECT_NE(receipt.Reason.find(reason), std::string::npos) << receipt.Reason;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        i64 ContentInteger(std::string_view id, std::string_view field)
        {
            const auto* definition = GameModuleHost::GetActiveContent()->Database->Find(id);
            EXPECT_NE(definition, nullptr) << id;
            return definition ? definition->GetInteger(field).value_or(-1) : -1;
        }

        void RunUntil(Scene& scene, u64 when)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // An opened construction record a line follows, on its own 25 m slot.
        u64 BuildObject(Scene& scene, u32 slot, C::Kind kind, std::string_view definition, f32 length)
        {
            const f32 x = 20.0f + 25.0f * static_cast<f32>(slot);
            const std::array<glm::vec2, 2> line{ glm::vec2{ x, 20.0f }, glm::vec2{ x, 20.0f + length } };
            auto command = C::ShapeAt(kind, ContentRef::FromId(definition), 0, line, kind == C::Kind::Lift ? kLiftCorridor : 3.0f);
            command.QuotedCost = C::QuotePlacement(scene, command).Cost;
            Apply(scene, C::kPlace, command);
            const u64 object = C::Find(scene)->Records.Last().Id;
            if (kind == C::Kind::Lift)
            {
                Apply(scene, C::kTest, C::ObjectCommand{ object });
                RunUntil(scene, (Clock::Now(scene) + C::Find(scene)->TestDurationSeconds + 59) / 60 * 60);
            }
            Apply(scene, C::kOpen, C::ObjectCommand{ object });
            return object;
        }

        void Node(Scene& scene, N::Id id, N::Point at, N::NodeKind kind = N::NodeKind::LiftStation)
        {
            Apply(scene, N::kEditNode, N::Node{ id, at, kind });
        }

        void AddRun(Scene& scene, N::Id id, N::Id from, N::Id to, u32 travel, u64 object = 0)
        {
            N::CorridorEdit corridor;
            corridor.Edge = { id, from, to, travel, 200, object };
            corridor.SampleCount = 2;
            const auto& nodes = N::Find(scene)->GetNodes();
            corridor.Samples[0] = { nodes.at(from).Position, 100'000, 3'000 };
            corridor.Samples[1] = { nodes.at(to).Position, 80'000, 3'000 };
            Apply(scene, N::kEditCorridor, corridor);
            N::PisteEdit piste;
            piste.Key = id;
            piste.SegmentCount = 1;
            piste.Segments[0] = id;
            piste.Name = { 'R', 'u', 'n' };
            constexpr std::string_view kBlue = "kestrel.piste_rule.eu_blue";
            for (auto* rating : { &piste.Assessed, &piste.Advertised, &piste.Current })
                std::ranges::copy(kBlue, rating->begin());
            Apply(scene, N::kEditPiste, piste);
        }

        // One or two T-bar mountains on a flat 8 km parcel, the second 3 km from
        // the first, from 00:00 on Monday 6 January 1958, with test staffing.
        void StartWorld(Scene& scene, u32 mountains = 1)
        {
            auto& ground = scene.CreateEntityWithUUID(UUID(kTerrainId), "Ground").AddComponent<TerrainComponent>();
            ground.m_WorldSizeX = ground.m_WorldSizeZ = 8192.0f;
            auto& site = scene.CreateEntityWithUUID(UUID(kSiteId), "Site").AddComponent<KestrelConstructionComponent>();
            site.Parcel = kTerrainId;
            site.OpeningCapital = 100'000'000;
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
            Apply(scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId(kTech), ContentInteger(kTech, "ResearchCost") });
            Apply(scene, L::kSatisfyStaffingCommand, L::SatisfyStaffingCommand{ 1, 0 });
            Node(scene, kHome, { 0, 0 }, N::NodeKind::Access);
            for (u32 i = 1; i <= mountains; ++i)
            {
                const N::Id bottom = 10 * i, top = bottom + 1;
                const i32 x = static_cast<i32>(i - 1) * 300'000;
                Node(scene, bottom, { x, 10'000 });
                Node(scene, top, { x, 90'000 });
                const u64 object = BuildObject(scene, i - 1, C::Kind::Lift, "kestrel.lift.t_bar", 600.0f);
                Apply(scene, N::kEditLift, N::Link{ 100 + i, bottom, top, 300, 200, object });
                Apply(scene, L::kRegisterCommand, L::RegisterLiftCommand{ 100 + i, ContentRef::FromId("kestrel.lift.t_bar"), object, 600, 0 });
                AddRun(scene, 200 + i, kHome, bottom, 60);
                AddRun(scene, 210 + i, bottom, kHome, 60);
                AddRun(scene, 220 + i, top, bottom, 300);
            }
        }

        void Hire(Scene& scene, u32 patrollers, P::SweepPolicy sweeps = P::SweepPolicy::Automatic)
        {
            Apply(scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, patrollers, static_cast<u32>(sweeps), 0 });
        }

        const KestrelPatrolComponent& PatrolOf(const Scene& scene)
        {
            const auto* patrol = P::Find(scene);
            EXPECT_NE(patrol, nullptr);
            static const KestrelPatrolComponent s_None;
            return patrol ? *patrol : s_None;
        }

        P::SweepState SweepOf(const Scene& scene, u64 segment)
        {
            const auto* run = P::FindRun(PatrolOf(scene), segment);
            return run ? run->State : P::SweepState::Closed;
        }

        // A visitor with no money at a node, on its way home: it skis from there next, or at `at`.
        u64 VisitorAt(Scene& scene, N::Id node, u64 at = 0)
        {
            auto& guests = G::Ensure(scene);
            G::Guest visitor;
            visitor.Id = L::kGuestRiderBit | guests.NextSerial++;
            visitor.Home = kHome;
            visitor.Where = node;
            visitor.Since = visitor.WakeAt = std::max(at, Clock::Now(scene));
            visitor.Skill = 350;
            visitor.Mood = 700;
            visitor.Patience = 5;
            visitor.StaminaSeconds = G::Tuning::kStaminaMax;
            visitor.Leaving = G::Departure::Closing;
            guests.Present.Add(visitor);
            ++guests.ArrivedToday;
            guests.Wakes.Add({ visitor.WakeAt, visitor.Id });
            std::ranges::make_heap(guests.Wakes, [](const G::Wake& a, const G::Wake& b)
                                   { return a.At != b.At ? a.At > b.At : a.Id > b.Id; });
            G::Recount(guests);
            return visitor.Id;
        }

        const G::Guest& GuestOf(const Scene& scene, u64 id)
        {
            const auto* guest = G::FindGuest(*G::Find(scene), id);
            EXPECT_NE(guest, nullptr);
            static const G::Guest s_None;
            return guest ? *guest : s_None;
        }

        // Somebody falls on `run` at the current instant: the guest's ID, which is an
        // earlier visitor's when one is skiing the run too.
        u64 Injure(Scene& scene, u64 run)
        {
            const u64 id = VisitorAt(scene, N::Find(scene)->GetGraph().Segments.at(run).From);
            RunUntil(scene, Clock::Now(scene) + 60);
            EXPECT_EQ(GuestOf(scene, id).Where, run);
            Apply(scene, G::kInjureSkierCommand, G::InjureSkierCommand{ run });
            for (const G::Guest& guest : G::Find(scene)->Present)
            {
                if (guest.Where == run && guest.Act == G::Activity::Skiing && guest.Day.Injured != 0)
                    return guest.Id;
            }
            ADD_FAILURE() << "nobody fell on run " << run;
            return id;
        }

        // The seconds one guest falling on `run` at nine waits with `crew` patrollers.
        u32 ResponseTo(u64 run, u32 crew, u32 mountains = 2)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartWorld(*scene, mountains);
            Hire(*scene, crew);
            RunUntil(*scene, At(9));
            (void)Injure(*scene, run);
            RunUntil(*scene, At(11));
            const auto response = P::ResponseOf(*scene);
            EXPECT_TRUE(response && response->Today.Reached == 1);
            return response ? response->Today.WorstSeconds : 0;
        }

        i64 Balance(const Scene& scene, Ledger::Account account)
        {
            return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(scene), C::kBook), account);
        }

        std::vector<u8> Write(KestrelPatrolComponent& patrol)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            GameModuleHost::FindActiveComponent("KestrelPatrolComponent")->SerializeSaveGame(writer, &patrol);
            return bytes;
        }
    } // namespace

    using KestrelPatrol = KestrelSceneTest;

    TEST_F(KestrelPatrol, AnInjuredGuestLiesWhereItFellUntilThePatrolHasBroughtItDownUnbilled)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 1);
        RunUntil(*m_Scene, At(9));
        const i64 revenue = Balance(*m_Scene, Ledger::Account::OtherRevenue);
        const u64 id = Injure(*m_Scene, kNearRun);
        ASSERT_EQ(GuestOf(*m_Scene, id).Day.Injured, G::kFallsAtWake);
        RunUntil(*m_Scene, At(9, 2));

        const auto& patrol = PatrolOf(*m_Scene);
        ASSERT_EQ(GuestOf(*m_Scene, id).Day.Injured, G::kDown);
        EXPECT_EQ(G::Find(*m_Scene)->Occupancy.at(kNearRun), 1u) << "it still lies on the run";
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        const P::Task task = patrol.Tasks[0];
        EXPECT_EQ(task.State, P::TaskState::OnTheWay);
        EXPECT_EQ(task.Subject, id);
        EXPECT_EQ(task.ReportedAt, At(9, 1) + 1) << "the second it fell, not the tick's end";
        // The crew of one stands by at the only lift's top, where the run begins.
        const u32 permille = G::FallPermille(GuestOf(*m_Scene, id));
        EXPECT_EQ(task.ReachedAt - task.ReportedAt, 300u * permille / 1'000 * P::Tuning::kSkiPercent / 100);
        EXPECT_EQ(patrol.Crew[0].Does, P::Duty::Rescuing);
        EXPECT_TRUE(P::HasUnattendedCasualty(patrol, kNearRun, Clock::Now(*m_Scene)));
        const auto& views = m_Scene->GetGameState().Views;
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "Casualties")[0], 1u);
        EXPECT_EQ(views.GetColumn<u64>(P::kView, "NextHelpAt")[0], task.ReachedAt) << "the incident shows its progress";
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "NextHelpFromOutside")[0], 0u);
        EXPECT_EQ(views.GetColumn<u64>(P::kTasksView, "HelpAt")[0], task.ReachedAt);

        RunUntil(*m_Scene, (task.ReachedAt + 59) / 60 * 60);
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        EXPECT_EQ(patrol.Tasks[0].State, P::TaskState::Working);
        EXPECT_FALSE(P::HasUnattendedCasualty(patrol, kNearRun, Clock::Now(*m_Scene)));
        const u64 done = patrol.Tasks[0].DoneAt;
        EXPECT_GE(done - task.ReachedAt, P::Tuning::kTreatSeconds);

        RunUntil(*m_Scene, (done + 59) / 60 * 60);
        EXPECT_TRUE(patrol.Tasks.IsEmpty());
        EXPECT_EQ(GuestOf(*m_Scene, id).Leaving, G::Departure::Injured);
        EXPECT_EQ(G::Find(*m_Scene)->Occupancy.count(kNearRun), 0u);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::OtherRevenue), revenue) << "nobody pays for a rescue (G-14)";
        EXPECT_EQ(patrol.Today.Reached, 1u);
        EXPECT_EQ(patrol.Today.OutsideHelp, 0u);
        EXPECT_EQ(patrol.Today.WorstSeconds, task.ReachedAt - task.ReportedAt);
        RunUntil(*m_Scene, At(10));
        EXPECT_EQ(patrol.Crew[0].Does, P::Duty::Idle);
        EXPECT_EQ(patrol.Crew[0].At, 11u) << "back at its post";
    }

    // One accident is one complaint, whoever else skis past (playtest of 1 January 2027: 4 in 10 guests of a day
    // complained of a crash, most of whom had only come by).
    TEST_F(KestrelPatrol, OneAccidentIsOneComplaintHoweverManySkiPast)
    {
        StartWorld(*m_Scene, 2);
        Hire(*m_Scene, 1);
        RunUntil(*m_Scene, At(9));
        const u64 hurt = Injure(*m_Scene, kFarRun);
        for (u32 i = 0; i < 100 && PatrolOf(*m_Scene).Tasks.IsEmpty(); ++i)
            RunUntil(*m_Scene, Clock::Now(*m_Scene) + 60);
        ASSERT_EQ(GuestOf(*m_Scene, hurt).Day.Injured, G::kDown);
        const auto& task = PatrolOf(*m_Scene).Tasks[0];
        ASSERT_TRUE(P::IsUnattended(task, Clock::Now(*m_Scene)));
        const auto complaints = [&]
        { return G::Find(*m_Scene)->Day.Complaints[static_cast<u32>(G::Reason::Crash)]; };
        const u64 before = complaints();
        std::vector<u64> passers;
        for (u32 i = 0; i < 12; ++i)
            passers.push_back(VisitorAt(*m_Scene, N::Find(*m_Scene)->GetGraph().Segments.at(kFarRun).From));
        RunUntil(*m_Scene, Clock::Now(*m_Scene) + 60);
        const auto spoke = std::ranges::count_if(passers, [&](u64 id)
                                                 { return (GuestOf(*m_Scene, id).Day.Complaints & G::ReasonBit(G::Reason::Crash)) != 0; });
        EXPECT_EQ(spoke, 1) << "the first who came by";
        EXPECT_EQ(complaints(), before + 1);
    }

    TEST_F(KestrelPatrol, WithoutAPatrolTheAbstractRecoveryAtTheRunsEndStays)
    {
        StartWorld(*m_Scene);
        RunUntil(*m_Scene, At(9));
        const u64 id = Injure(*m_Scene, kNearRun);
        EXPECT_EQ(P::Find(*m_Scene), nullptr);
        EXPECT_EQ(GuestOf(*m_Scene, id).Day.Injured, G::kInjuredAtRunEnd);
        const u64 end = GuestOf(*m_Scene, id).WakeAt;
        RunUntil(*m_Scene, end / 60 * 60);
        EXPECT_EQ(GuestOf(*m_Scene, id).Act, G::Activity::Skiing);
        RunUntil(*m_Scene, end / 60 * 60 + 60);
        EXPECT_EQ(GuestOf(*m_Scene, id).Leaving, G::Departure::Injured);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetVersion(P::kView), 0u) << "no patrol, no patrol on screen";
    }

    TEST_F(KestrelPatrol, HelpComesSoonerWithMorePatrollersAndAShorterWay)
    {
        // One patroller stands on one of the two mountains, 3 km apart.
        const u32 nearOne = ResponseTo(kNearRun, 1);
        const u32 farOne = ResponseTo(kFarRun, 1);
        const u32 nearTwo = ResponseTo(kNearRun, 2);
        const u32 farTwo = ResponseTo(kFarRun, 2);
        EXPECT_GT(std::max(nearOne, farOne), 2 * std::min(nearOne, farOne)) << "distance";
        EXPECT_LT(std::max(nearTwo, farTwo), std::max(nearOne, farOne) / 2) << "a second patroller covers the other mountain";

        // Two guests fall together where one patroller stands by: the second waits
        // for the first to be brought down, or for a second patroller.
        const auto together = [](u32 crew)
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            StartWorld(*scene);
            Hire(*scene, crew);
            RunUntil(*scene, At(9));
            for (u32 i = 0; i < 2; ++i)
                (void)VisitorAt(*scene, 11);
            RunUntil(*scene, At(9, 1));
            for (u32 i = 0; i < 2; ++i)
                Apply(*scene, G::kInjureSkierCommand, G::InjureSkierCommand{ kNearRun });
            RunUntil(*scene, At(11));
            EXPECT_EQ(PatrolOf(*scene).Today.Reached, 2u);
            return PatrolOf(*scene).Today.WorstSeconds;
        };
        EXPECT_GT(together(1), together(2) + P::Tuning::kTreatSeconds / 2);
    }

    // G-11: the wait is the guest's own crash complaint, so the crash category and
    // the day's satisfaction carry it; #1860 reads the response time itself.
    TEST_F(KestrelPatrol, WithNobodyHiredOutsideHelpComesAtTheLimitAndTheWaitCostsSatisfaction)
    {
        const auto fall = [](Scene& scene, u32 crew)
        {
            StartWorld(scene);
            Hire(scene, crew);
            RunUntil(scene, At(9));
            const u64 id = Injure(scene, kNearRun);
            RunUntil(scene, At(10, 30));
            EXPECT_EQ(GuestOf(scene, id).Leaving, G::Departure::Injured) << "recovered with no crew and no money";
            EXPECT_NE(GuestOf(scene, id).Day.Complaints & G::ReasonBit(G::Reason::Crash), 0);
            return G::Satisfaction(*G::Find(scene));
        };
        const u32 alone = fall(*m_Scene, 0);
        EXPECT_EQ(PatrolOf(*m_Scene).Today.OutsideHelp, 1u);
        EXPECT_EQ(PatrolOf(*m_Scene).Today.WorstSeconds, P::Tuning::kOutsideHelpSeconds);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), 0);
        EXPECT_FALSE(P::HoldsRun(PatrolOf(*m_Scene), kNearRun)) << "nobody to sweep: the runs open unswept";
        EXPECT_TRUE(P::IsUnswept(PatrolOf(*m_Scene), kNearRun));

        auto staffed = Scene::Create();
        staffed->SetRenderingEnabled(false);
        staffed->PinGameContent();
        const u32 helped = fall(*staffed, 1);
        EXPECT_EQ(helped - alone, (P::Tuning::kOutsideHelpSeconds - G::Tuning::kToleratedHelpSeconds) / G::Tuning::kWaitSecondsPerPoint);
    }

    // With nobody to send, the player still sees how long the wait will be: until the
    // mountain rescue comes.
    TEST_F(KestrelPatrol, TheWaitForOutsideHelpIsShownFromTheFall)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 0);
        RunUntil(*m_Scene, At(9));
        (void)Injure(*m_Scene, kNearRun);
        RunUntil(*m_Scene, At(9, 2));
        const auto& patrol = PatrolOf(*m_Scene);
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        ASSERT_EQ(patrol.Tasks[0].State, P::TaskState::Waiting);
        const auto& views = m_Scene->GetGameState().Views;
        const u64 comes = patrol.Tasks[0].ReportedAt + P::Tuning::kOutsideHelpSeconds;
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "Casualties")[0], 1u);
        EXPECT_EQ(views.GetColumn<u64>(P::kView, "NextHelpAt")[0], comes);
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "NextHelpFromOutside")[0], 1u);
        EXPECT_EQ(views.GetColumn<u64>(P::kTasksView, "HelpAt")[0], comes);
        // Then it is there, at that second.
        RunUntil(*m_Scene, (comes + 59) / 60 * 60);
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        EXPECT_EQ(patrol.Tasks[0].ReachedAt, comes);
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "Casualties")[0], 0u);
        EXPECT_EQ(views.GetColumn<u64>(P::kView, "NextHelpAt")[0], 0u);
        EXPECT_EQ(views.GetColumn<u64>(P::kTasksView, "HelpAt")[0], 0u);
    }

    // Whoever is too many goes home at once, even when the one who stays to finish a
    // rescue stands behind it in the crew. Only that one is still paid.
    TEST_F(KestrelPatrol, ASmallerCrewKeepsOnlyWhoIsFinishingACall)
    {
        StartWorld(*m_Scene, 2);
        Hire(*m_Scene, 2);
        RunUntil(*m_Scene, At(9));
        const auto& patrol = PatrolOf(*m_Scene);
        ASSERT_EQ(patrol.Crew.Num(), 2);
        ASSERT_NE(patrol.Crew[0].At, patrol.Crew[1].At) << "one on each mountain";
        const bool lastIsNear = patrol.Crew[1].At == 11;
        (void)Injure(*m_Scene, lastIsNear ? kNearRun : kFarRun);
        RunUntil(*m_Scene, At(9, 2));
        ASSERT_EQ(patrol.Crew[0].Does, P::Duty::Idle);
        ASSERT_EQ(patrol.Crew[1].Does, P::Duty::Rescuing);
        const u64 rescue = patrol.Tasks[0].Id;
        const u64 done = patrol.Crew[1].Until;

        Hire(*m_Scene, 0);
        const u64 dismissed = Clock::Now(*m_Scene);
        const u64 paid = patrol.PaidSeconds;
        const u64 second = Injure(*m_Scene, lastIsNear ? kFarRun : kNearRun);
        ASSERT_EQ(patrol.Crew.Num(), 1);
        EXPECT_EQ(patrol.Crew[0].Does, P::Duty::Rescuing);
        EXPECT_EQ(P::FindTask(patrol, rescue)->Patroller, 1u) << "the call names it by its new position";
        {
            KestrelPatrolComponent copy = patrol;
            const auto bytes = Write(copy);
            KestrelPatrolComponent loaded;
            FMemoryReader reader(bytes);
            GameModuleHost::FindActiveComponent("KestrelPatrolComponent")->SerializeSaveGame(reader, &loaded);
            EXPECT_FALSE(reader.IsError()) << "crew and calls still name each other";
        }
        ASSERT_GT(done, Clock::Now(*m_Scene) + 60);
        RunUntil(*m_Scene, done / 60 * 60 + 60);
        EXPECT_TRUE(patrol.Crew.IsEmpty()) << "and goes home when it is done";
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        EXPECT_EQ(patrol.Tasks[0].Subject, second);
        EXPECT_EQ(patrol.Tasks[0].Patroller, 0u) << "a dismissed patroller takes no new call";
        EXPECT_EQ(patrol.PaidSeconds - paid, done - dismissed) << "one patroller's time, to the second it was done";
        const u64 owed = patrol.PaidSeconds;
        RunUntil(*m_Scene, Clock::Now(*m_Scene) + 600);
        EXPECT_EQ(patrol.PaidSeconds, owed);
    }

    // The injury test command on the last second of a run: the guest falls once, and a save
    // taken before that second has the same evening.
    TEST_F(KestrelPatrol, AFallInTheRunsLastSecondIsOneFall)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 0);
        RunUntil(*m_Scene, At(9));
        const u64 id = VisitorAt(*m_Scene, 11);
        RunUntil(*m_Scene, At(9, 1));
        ASSERT_EQ(GuestOf(*m_Scene, id).Where, kNearRun);
        auto& guests = G::Ensure(*m_Scene);
        const u64 falls = At(9, 1) + 1;
        std::ranges::find(guests.Present, id, &G::Guest::Id)->WakeAt = falls;
        ASSERT_EQ(guests.Wakes.Num(), 1);
        guests.Wakes[0].At = falls;
        Apply(*m_Scene, G::kInjureSkierCommand, G::InjureSkierCommand{ kNearRun });
        EXPECT_EQ(guests.Wakes.Num(), 1) << "one wake for one fall";

        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        for (auto scene : { m_Scene, restored })
        {
            RunUntil(*scene, At(9, 2));
            EXPECT_EQ(GuestOf(*scene, id).Act, G::Activity::Skiing);
            EXPECT_EQ(GuestOf(*scene, id).Day.Injured, G::kDown) << "it lies there until help comes";
            EXPECT_EQ(PatrolOf(*scene).Tasks.Num(), 1);
            RunUntil(*scene, At(10));
        }
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        EXPECT_EQ(PatrolOf(*m_Scene).Today.WorstSeconds, P::Tuning::kOutsideHelpSeconds);
    }

    // Midnight ends every wait. A patroller who is there in that very second was in time.
    TEST(KestrelPatrolDay, AWaitThatEndsAtMidnightIsCountedForWhoeverEndedIt)
    {
        constexpr u64 kMidnight = 86'400;
        KestrelPatrolComponent patrol;
        for (const u64 reached : { kMidnight, kMidnight + 1 })
        {
            P::Task task;
            task.State = P::TaskState::OnTheWay;
            task.ReportedAt = kMidnight - 600;
            task.ReachedAt = reached;
            task.Patroller = 1;
            patrol.Tasks.Add(task);
        }
        const P::ResponseDay day = P::DayEndingAt(patrol, kMidnight);
        EXPECT_EQ(day.Reached, 2u);
        EXPECT_EQ(day.WaitedSeconds, 1'200u);
        EXPECT_EQ(day.OutsideHelp, 1u);
        for (const P::Task& task : patrol.Tasks)
        {
            EXPECT_EQ(P::HelpOf(task).At, kMidnight) << "and nobody is promised help after it";
            EXPECT_EQ(P::HelpOf(task).Outside, task.ReachedAt > kMidnight);
        }
    }

    TEST_F(KestrelPatrol, GuestsWhoPassAnUnattendedCasualtyMindOnce)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 0);
        RunUntil(*m_Scene, At(9));
        (void)Injure(*m_Scene, kNearRun);
        RunUntil(*m_Scene, At(9, 2));
        const u64 id = VisitorAt(*m_Scene, 11);
        RunUntil(*m_Scene, At(9, 3));
        const auto& passer = GuestOf(*m_Scene, id);
        EXPECT_NE(passer.Day.Complaints & G::ReasonBit(G::Reason::Crash), 0);
        EXPECT_EQ(passer.Day.Injured, 0u);
    }

    // The guests act before the patrol in a tick, so they go by the second help arrives.
    TEST_F(KestrelPatrol, AGuestWhoPassesOnceHelpIsThereDoesNotMind)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 1);
        RunUntil(*m_Scene, At(9));
        (void)Injure(*m_Scene, kNearRun);
        RunUntil(*m_Scene, At(9, 2));
        const u64 reached = PatrolOf(*m_Scene).Tasks[0].ReachedAt;
        if (const u64 tick = reached / 60 * 60; tick > Clock::Now(*m_Scene))
            RunUntil(*m_Scene, tick);
        ASSERT_LT(Clock::Now(*m_Scene), reached) << "help arrives inside the next tick";
        ASSERT_EQ(PatrolOf(*m_Scene).Tasks[0].State, P::TaskState::OnTheWay);
        const u64 before = VisitorAt(*m_Scene, 11, reached - 1), after = VisitorAt(*m_Scene, 11, reached);
        const u64 crashes = G::Find(*m_Scene)->Day.Crashes;
        RunUntil(*m_Scene, reached / 60 * 60 + 60);
        ASSERT_EQ(GuestOf(*m_Scene, before).Where, kNearRun);
        ASSERT_EQ(GuestOf(*m_Scene, after).Where, kNearRun);
        ASSERT_EQ(G::Find(*m_Scene)->Day.Crashes, crashes) << "neither fell itself";
        EXPECT_NE(GuestOf(*m_Scene, before).Day.Complaints & G::ReasonBit(G::Reason::Crash), 0) << "nobody was there yet";
        EXPECT_EQ(GuestOf(*m_Scene, after).Day.Complaints & G::ReasonBit(G::Reason::Crash), 0);
    }

    TEST_F(KestrelPatrol, RunsOpenOnceSweptAndTheAutomaticCrewIsDoneBeforeTheLiftsOpen)
    {
        StartWorld(*m_Scene, 2);
        Apply(*m_Scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, 0, 0 });
        Apply(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 300, 34, 33 });
        RunUntil(*m_Scene, At(7));
        const auto& patrol = PatrolOf(*m_Scene);
        EXPECT_TRUE(patrol.Crew.IsEmpty()) << "nobody is on duty before the shift";
        RunUntil(*m_Scene, At(7, 1));
        // 840 s of open run: two started shares of kRunSecondsPerPatroller.
        EXPECT_EQ(patrol.Crew.Num(), 2);
        EXPECT_TRUE(P::HoldsRun(patrol, kNearRun));
        EXPECT_EQ(patrol.Crew[0].Does, P::Duty::Sweeping);
        RunUntil(*m_Scene, At(8, 29));
        for (const P::RunSweep& run : patrol.Runs)
        {
            EXPECT_EQ(run.State, P::SweepState::Swept) << run.Segment;
            EXPECT_GE(run.At, At(7) + 60) << run.Segment;
            EXPECT_FALSE(P::HoldsRun(patrol, run.Segment)) << run.Segment;
        }
        for (const auto& run : patrol.Ways.Runs)
            EXPECT_LT(run.CoverSeconds, P::Tuning::kOutsideHelpSeconds) << "every open run is covered: " << run.Segment;
        RunUntil(*m_Scene, At(10));
        EXPECT_GT(G::Find(*m_Scene)->RunsToday, 0u) << "guests ski the swept runs";
    }

    TEST_F(KestrelPatrol, ARunThatReopensWaitsForASweepUnlessThePlayerWaivesItOrSaysFirst)
    {
        StartWorld(*m_Scene);
        const u64 trail = BuildObject(*m_Scene, 10, C::Kind::Trail, "kestrel.work.trail", 100.0f);
        AddRun(*m_Scene, 231, 11, 10, 300, trail);
        AddRun(*m_Scene, 232, 11, 10, 300);
        Hire(*m_Scene, 1);
        Apply(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 232, static_cast<u32>(P::SweepOrder::First), 0 });
        RunUntil(*m_Scene, At(9));
        const auto& patrol = PatrolOf(*m_Scene);
        for (const P::RunSweep& run : patrol.Runs)
            EXPECT_GE(run.At, P::FindRun(patrol, 232)->At) << "232 is swept first, before " << run.Segment;

        const auto onTheRun = [&]
        { return std::ranges::any_of(G::Find(*m_Scene)->Routing.Segments, [](const G::RoutingSegment& segment)
                                     { return segment.Id == 231; }); };
        Apply(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 60, 34, 33 });
        RunUntil(*m_Scene, At(9, 30));
        EXPECT_TRUE(onTheRun());
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 1, 0 });
        RunUntil(*m_Scene, At(9, 31));
        EXPECT_EQ(SweepOf(*m_Scene, 231), P::SweepState::Closed);
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 0, 0 });
        RunUntil(*m_Scene, At(9, 33));
        EXPECT_EQ(SweepOf(*m_Scene, 231), P::SweepState::Sweeping);
        EXPECT_FALSE(onTheRun()) << "open, and still held for its sweep";
        Apply(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 231, static_cast<u32>(P::SweepOrder::Waived), 0 });
        RunUntil(*m_Scene, At(9, 34));
        EXPECT_TRUE(onTheRun()) << "waived: guests need not wait";
        EXPECT_TRUE(P::IsUnswept(patrol, 231)) << "at the risk of an unswept run";
        RunUntil(*m_Scene, At(10, 30));
        EXPECT_EQ(SweepOf(*m_Scene, 231), P::SweepState::Swept);
    }

    // A new game's patrol comes to work at seven. A piste built the evening before already has
    // its row, so the player can say then that it is swept first.
    TEST_F(KestrelPatrol, APisteBuiltBeforeTheFirstShiftCanBeGivenItsOrder)
    {
        StartWorld(*m_Scene);
        Apply(*m_Scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 0, 0, 0 });
        const u64 trail = BuildObject(*m_Scene, 10, C::Kind::Trail, "kestrel.work.trail", 100.0f);
        AddRun(*m_Scene, 231, 11, 10, 300, trail);
        m_Scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_TRUE(PatrolOf(*m_Scene).Runs.IsEmpty()) << "nobody has worked yet";
        const auto& views = m_Scene->GetGameState().Views;
        const auto segments = views.GetColumn<u64>(P::kRunsView, "Segment");
        EXPECT_TRUE(std::ranges::is_sorted(segments));
        const auto row = std::ranges::find(segments, 231u) - segments.begin();
        ASSERT_LT(row, std::ssize(segments));
        EXPECT_EQ(views.GetColumn<u64>(P::kRunsView, "Object")[row], trail);
        const u32 hired = views.GetColumn<u32>(P::kView, "Hired")[0];
        EXPECT_GT(hired, 0u) << "and the crew that will come for it is known";
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 1, 0 });
        EXPECT_LT(views.GetColumn<u32>(P::kView, "Hired")[0], hired) << "also when it is shut again at night";
        Apply(*m_Scene, C::kSetClosures, C::ClosuresCommand{ trail, 0, 0 });
        EXPECT_EQ(views.GetColumn<u32>(P::kView, "Hired")[0], hired);
        {
            // Also in the saved game, loaded and still paused.
            const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
            ASSERT_FALSE(save.empty());
            auto restored = Scene::Create();
            restored->SetRenderingEnabled(false);
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
            restored->OnUpdateRuntime(Timestep{ 0.0f });
            EXPECT_EQ(restored->GetGameState().Views.GetColumn<u32>(P::kView, "Hired")[0], hired);
        }
        Apply(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 231, static_cast<u32>(P::SweepOrder::First), 0 });
        EXPECT_EQ(views.GetColumn<u32>(P::kRunsView, "Order")[row], static_cast<u32>(P::SweepOrder::First));
        RunUntil(*m_Scene, At(7, 1));
        EXPECT_EQ(PatrolOf(*m_Scene).Crew[0].Subject, 231u) << "and it is";
    }

    // Runs guests already ski are not shut under them when the patrol comes.
    TEST_F(KestrelPatrol, SwitchingThePatrolOnMidDayKeepsTheRunsOpen)
    {
        StartWorld(*m_Scene);
        RunUntil(*m_Scene, At(11));
        Hire(*m_Scene, 1);
        EXPECT_FALSE(P::HoldsRun(PatrolOf(*m_Scene), kNearRun));
        RunUntil(*m_Scene, At(11, 1));
        EXPECT_EQ(PatrolOf(*m_Scene).Crew.Num(), 1);
        EXPECT_EQ(SweepOf(*m_Scene, kNearRun), P::SweepState::Swept);
    }

    TEST_F(KestrelPatrol, TheCrewIsPaidForItsShiftAndMidnightStartsAFreshDay)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 3);
        RunUntil(*m_Scene, At(9));
        (void)Injure(*m_Scene, kNearRun);
        RunUntil(*m_Scene, At(23));
        const auto& patrol = PatrolOf(*m_Scene);
        // 07:00 to 18:00.
        const i64 hourly = ContentInteger("kestrel.economy.slice_1950s", "OperatorHourlyWage") * P::Tuning::kWagePercent / 100;
        EXPECT_EQ(patrol.WagesToday, 3 * 11 * hourly);
        EXPECT_EQ(Balance(*m_Scene, Ledger::Account::Wages), 3 * 11 * hourly);
        EXPECT_EQ(patrol.UnpostedWages, 0);
        EXPECT_TRUE(patrol.Crew.IsEmpty());
        const P::ResponseDay today = patrol.Today;
        ASSERT_EQ(today.Reached, 1u);
        RunUntil(*m_Scene, At(24, 1));
        EXPECT_EQ(patrol.Yesterday, today);
        EXPECT_EQ(patrol.Today, P::ResponseDay{});
        EXPECT_EQ(patrol.WagesToday, 0);
        EXPECT_EQ(SweepOf(*m_Scene, kNearRun), P::SweepState::Pending) << "every day starts with a sweep";
    }

    // Lifts that close at 16:32 end the shift at 18:02, inside a five-minute tick: from that
    // second nobody takes a call, and whoever is still busy is paid until it is done.
    TEST_F(KestrelPatrol, AShiftThatEndsInsideATickEndsAtItsOwnSecond)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 2);
        RunUntil(*m_Scene, At(6)); // on the coarser grid too
        auto& clock = Clock::Ensure(*m_Scene);
        clock.TickSeconds = 300;
        clock.LiftsCloseMinute = 16 * 60 + 32;
        RunUntil(*m_Scene, At(17, 45));
        // From the post at the run's top: 105 s down to it, 600 s of treating, 300 s to the foot.
        constexpr u64 kDone = At(18, 4);
        ASSERT_TRUE(P::ReportCrash(*m_Scene, { .Guest = 0, .Segment = kNearRun, .Permille = 500, .End = 10, .At = kDone - 1'005 }));
        RunUntil(*m_Scene, At(18));
        const auto& patrol = PatrolOf(*m_Scene);
        ASSERT_EQ(patrol.Crew.Num(), 2);
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        ASSERT_EQ(patrol.Tasks[0].DoneAt, kDone);
        const u64 paid = patrol.PaidSeconds;
        ASSERT_TRUE(P::ReportCrash(*m_Scene, { .Guest = 0, .Segment = kNearRun, .Permille = 500, .End = 10, .At = At(18, 3) }));
        RunUntil(*m_Scene, At(18, 5));
        EXPECT_TRUE(patrol.Crew.IsEmpty());
        ASSERT_EQ(patrol.Tasks.Num(), 1);
        EXPECT_EQ(patrol.Tasks[0].State, P::TaskState::Waiting) << "a call after the shift is the mountain rescue's";
        EXPECT_EQ(patrol.PaidSeconds - paid, 120u + 240u) << "one until the shift's end, one until its rescue was done";
        RunUntil(*m_Scene, At(18, 10));
        EXPECT_EQ(patrol.PaidSeconds - paid, 120u + 240u);
    }

    // Work at the very place a patroller stands starts and ends in its own seconds, one
    // order after the other, not at the next tick.
    TEST_F(KestrelPatrol, WorkWhereAPatrollerStandsStartsAtOnce)
    {
        StartWorld(*m_Scene);
        Hire(*m_Scene, 1);
        RunUntil(*m_Scene, At(10));
        const auto& patrol = PatrolOf(*m_Scene);
        ASSERT_EQ(patrol.Crew[0].Does, P::Duty::Idle);
        ASSERT_EQ(patrol.Crew[0].At, 11u);
        for (const u64 sector : { 7u, 8u })
            ASSERT_NE(P::OrderControl(*m_Scene, { .Subject = sector, .Node = 11, .Place = { 0, 90'000 }, .WorkSeconds = 10, .At = At(10) }), 0u);
        RunUntil(*m_Scene, At(10, 1));
        EXPECT_EQ(P::ControlledAt(*m_Scene, 7), At(10) + 10);
        EXPECT_EQ(P::ControlledAt(*m_Scene, 8), At(10) + 20);
        EXPECT_TRUE(patrol.Tasks.IsEmpty());
        EXPECT_EQ(patrol.Crew[0].Does, P::Duty::Idle);
    }

    // #1739's interface: control work with a record of when it was done, and a
    // rescue that comes before a crash reported earlier.
    TEST_F(KestrelPatrol, AvalancheDutiesAreOrderedReportedAndDoneByTheSameCrew)
    {
        StartWorld(*m_Scene);
        EXPECT_EQ(P::OrderControl(*m_Scene, { .Subject = 7, .Node = 11, .Place = { 0, 95'000 }, .WorkSeconds = 900, .At = 0 }), 0u) << "no patrol";
        Hire(*m_Scene, 1);
        const u64 order = P::OrderControl(*m_Scene, { .Subject = 7, .Node = 11, .Place = { 0, 95'000 }, .WorkSeconds = 900, .At = Clock::Now(*m_Scene) });
        ASSERT_NE(order, 0u);
        EXPECT_EQ(P::OrderControl(*m_Scene, { .Subject = 7, .Node = 11, .Place = {}, .WorkSeconds = 900, .At = 0 }), order) << "one open order a sector";
        EXPECT_FALSE(P::ControlledAt(*m_Scene, 7));
        RunUntil(*m_Scene, At(7, 1));
        ASSERT_NE(P::FindTask(PatrolOf(*m_Scene), order), nullptr);
        EXPECT_EQ(P::FindTask(PatrolOf(*m_Scene), order)->State, P::TaskState::OnTheWay) << "control work comes before the sweeps";
        RunUntil(*m_Scene, At(8));
        ASSERT_TRUE(P::ControlledAt(*m_Scene, 7).has_value());
        EXPECT_GE(*P::ControlledAt(*m_Scene, 7), At(7) + 900);
        EXPECT_EQ(P::FindTask(PatrolOf(*m_Scene), order), nullptr);

        RunUntil(*m_Scene, At(10));
        ASSERT_TRUE(P::ReportCrash(*m_Scene, { .Guest = 0, .Segment = kNearRun, .Permille = 500, .End = 10, .At = At(10) }));
        const u64 slide = P::ReportAvalanche(*m_Scene, { .Subject = 0, .Node = 11, .Place = { 5'000, 95'000 }, .WorkSeconds = 600, .At = At(10) + 1 });
        ASSERT_NE(slide, 0u);
        // Both are open when the crew of one is next free: hold it with the crash
        // first, so only the slide's rank could put it ahead.
        auto& patrol = *P::Find(*m_Scene);
        patrol.Crew[0].Until = At(10) + 2;
        ASSERT_EQ(patrol.Crew[0].Does, P::Duty::Idle);
        RunUntil(*m_Scene, At(10, 1));
        EXPECT_NE(P::FindTask(patrol, slide)->Patroller, 0u) << "the slide first";
        EXPECT_EQ(patrol.Tasks[0].State, P::TaskState::Waiting);
        RunUntil(*m_Scene, At(12));
        EXPECT_EQ(patrol.Today.Reached, 2u);
    }

    TEST_F(KestrelPatrol, ASaveInTheMiddleOfARescueContinuesToTheSameState)
    {
        StartWorld(*m_Scene, 2);
        Hire(*m_Scene, 2);
        Apply(*m_Scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kHome, 400, 34, 33 });
        RunUntil(*m_Scene, At(9));
        const u64 id = Injure(*m_Scene, kFarRun);
        RunUntil(*m_Scene, At(9, 2));
        ASSERT_EQ(GuestOf(*m_Scene, id).Day.Injured, G::kDown);
        const auto before = StateDigest::Compute(*m_Scene);
        const auto save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        ASSERT_FALSE(save.empty());
        auto restored = Scene::Create();
        restored->SetRenderingEnabled(false);
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*restored, save));
        EXPECT_EQ(StateDigest::Compute(*restored), before);
        // Loaded and still paused, it says how soon help is where, as the game that was saved did.
        for (auto scene : { m_Scene, restored })
            scene->OnUpdateRuntime(Timestep{ 0.0f });
        const auto covers = [](Scene& scene)
        {
            const auto column = scene.GetGameState().Views.GetColumn<u32>(P::kRunsView, "CoverSeconds");
            return std::vector<u32>(column.begin(), column.end());
        };
        EXPECT_EQ(covers(*restored), covers(*m_Scene));
        EXPECT_EQ(std::ranges::count(covers(*restored), 0u), 0);
        for (auto scene : { m_Scene, restored })
            RunUntil(*scene, At(12));
        EXPECT_EQ(StateDigest::Compute(*restored), StateDigest::Compute(*m_Scene));
        EXPECT_EQ(PatrolOf(*restored).Today.Reached, PatrolOf(*m_Scene).Today.Reached);
        EXPECT_GE(PatrolOf(*restored).Today.Reached, 1u);

        // Negative control: one patroller's changed second is seen in this section alone.
        const auto parts = StateDigest::ComputeParts(*restored);
        ++P::Find(*restored)->Crew[0].Until;
        const auto changed = StateDigest::ComputeParts(*restored);
        for (sizet i = 0; i < parts.size(); ++i)
            EXPECT_EQ(parts[i].Value == changed[i].Value, parts[i].Name != P::kDigestSection) << parts[i].Name;
    }

    TEST_F(KestrelPatrol, AnInconsistentPatrolSaveIsRefused)
    {
        KestrelPatrolComponent patrol;
        patrol.NextTask = 3;
        patrol.Today = { 1, 0, 120, 120 };
        patrol.Crew.Add({ 11, 100, 900, 2, P::Duty::Rescuing });
        P::Task task;
        task.Id = 2;
        task.ReportedAt = 100;
        task.ReachedAt = 300;
        task.Patroller = 1;
        task.State = P::TaskState::OnTheWay;
        patrol.Tasks.Add(task);
        patrol.Runs.Add({ 221, 0, P::SweepOrder::First, P::SweepState::Pending });
        const auto refuses = [](KestrelPatrolComponent component)
        {
            const auto bytes = Write(component);
            KestrelPatrolComponent loaded;
            FMemoryReader reader(bytes);
            GameModuleHost::FindActiveComponent("KestrelPatrolComponent")->SerializeSaveGame(reader, &loaded);
            EXPECT_TRUE(!reader.IsError() || loaded.Tasks.IsEmpty()) << "a refused block leaves nothing behind";
            return reader.IsError();
        };
        ASSERT_FALSE(refuses(patrol)) << "control: the block itself loads";
        const auto expect = [&](auto&& corrupt, std::string_view what)
        {
            KestrelPatrolComponent broken = patrol;
            corrupt(broken);
            EXPECT_TRUE(refuses(broken)) << what;
        };
        expect([](auto& broken)
               { broken.Crew[0].Subject = 1; }, "a patroller on a call that is not open");
        expect([](auto& broken)
               { broken.Tasks[0].Patroller = 0; }, "a call answered by nobody");
        expect([](auto& broken)
               { broken.Tasks[0].ReachedAt = 50; }, "help before the fall");
        expect([](auto& broken)
               { broken.Tasks[0].Id = 3; }, "a call this world never took");
        expect([](auto& broken)
               { broken.Today.WorstSeconds = 121; }, "a longest wait above all waits");
        expect([](auto& broken)
               { broken.Today.WorstSeconds = 119; }, "one wait longer than the longest");
        expect([](auto& broken)
               { broken.Today.WorstSeconds = 0; }, "waits without a longest one");
        expect([](auto& broken)
               { broken.Today.WaitedSeconds = broken.Today.WorstSeconds = P::Tuning::kOutsideHelpSeconds + 1; }, "a wait longer than outside help takes");
        expect([](auto& broken)
               { broken.Patrollers = P::kMaxPatrollers + 1; }, "a crew above the limit");
        expect([](auto& broken)
               { broken.Runs.Add({ 221 }); }, "a run twice");
        expect([](auto& broken)
               { broken.Runs[0].State = P::SweepState::Count; }, "a sweep state out of range");
    }

    TEST_F(KestrelPatrol, MalformedPatrolCommandsAreRefusedWithTheirReason)
    {
        StartWorld(*m_Scene);
        ExpectRefused(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ kNearRun, 1, 0 }, "no ski patrol");
        ExpectRefused(*m_Scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 1, 4, 0, 0 }, "automatic");
        ExpectRefused(*m_Scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, P::kMaxPatrollers + 1, 0, 0 }, "at most");
        ExpectRefused(*m_Scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, 1, 2, 0 }, "0 or 1");
        EXPECT_EQ(P::Find(*m_Scene), nullptr) << "a refusal switches nothing on";
        Hire(*m_Scene, 1);
        ExpectRefused(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ 101, 1, 0 }, "piste");
        ExpectRefused(*m_Scene, P::kSetRunSweepCommand, P::SetRunSweepCommand{ kNearRun, 3, 0 }, "checked");
        ExpectRefused(*m_Scene, G::kInjureSkierCommand, G::InjureSkierCommand{ kNearRun }, "No uninjured guest");
    }

    // On screen: the patroller skis down to the casualty, stands beside it, then
    // leads the sled to the run's end; the casualty lies where it fell until then.
    TEST(GuestCrowdPatrol, TheRescueIsDrawnOnTheRun)
    {
        GuestCrowd::ProxyWorld world;
        GuestCrowd::Path path;
        for (const f32 z : { 0.0f, 500.0f, 1'000.0f })
        {
            path.Points.Add({ 0.0f, 500.0f - 0.5f * z, z });
            path.HalfWidth.Add(15.0f);
            path.Along.Add(path.Points.Num() == 1 ? 0.0f : path.Along.Last() + glm::distance(path.Points[path.Points.Num() - 2], path.Points.Last()));
        }
        path.Length = path.Along.Last();
        world.Runs.emplace(7, std::move(path));
        world.Nodes.emplace(1, glm::vec3(0.0f, 500.0f, 0.0f));

        G::Guest guest;
        guest.Id = L::kGuestRiderBit | 3;
        guest.Act = G::Activity::Skiing;
        guest.Where = 7;
        guest.Since = 1'000;
        guest.WakeAt = 1'050;
        guest.Skill = 400;
        guest.Day.Injured = G::kDown;
        // Metres along Z: the run is 1 000 m of it. It falls between two turns near there, and slides on.
        const f32 fell = static_cast<f32>(G::FallPermille(guest));
        P::Task task;
        task.State = P::TaskState::OnTheWay;
        task.BeyondSeconds = 100;
        task.ReachedAt = 1'500;

        GuestCrowd::Proxy casualty, helper;
        ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, 1'450.0, 0.0f, casualty, &task));
        EXPECT_EQ(casualty.Pose, GuestCrowd::Clip::Lie) << "minutes later it is still down";
        EXPECT_NEAR(casualty.Position.z, fell, 45.0f);
        const glm::vec3 lies = casualty.Position;
        EXPECT_FALSE(GuestCrowd::MapRescuer(task, guest, world, 1'300.0, 0.0f, helper)) << "not on this run yet";
        ASSERT_TRUE(GuestCrowd::MapRescuer(task, guest, world, 1'450.0, 0.0f, helper));
        EXPECT_NEAR(helper.Position.z, lies.z / 2.0f, 8.0f) << "half-way down to it";
        ASSERT_TRUE(GuestCrowd::MapRescuer(task, guest, world, 1'499.99, 0.0f, helper));
        EXPECT_LT(glm::distance(helper.Position, lies), 3.0f) << "to where it lies, not to where the simulation has it";

        task.State = P::TaskState::Working;
        task.DoneAt = 1'500 + P::Tuning::kTreatSeconds + 200;
        ASSERT_TRUE(GuestCrowd::MapRescuer(task, guest, world, 1'600.0, 0.0f, helper));
        ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, 1'600.0, 0.0f, casualty, &task));
        EXPECT_LT(glm::distance(helper.Position, casualty.Position), 3.0f) << "beside it";
        EXPECT_GT(glm::distance(helper.Position, casualty.Position), 2.4f) << "and not on its poles, 1.9 m to the side";
        EXPECT_LT(glm::distance(casualty.Position, lies), 1e-3f) << "which has not moved";
        EXPECT_EQ(helper.Body, GuestMotion::Active().Patroller);
        // From beside to in front of the sled without skiing over it: 0.31 m to either side of its middle, 1.0 m ahead.
        // Whoever brakes it takes up 0.6 m to either side and 0.9 m behind.
        u32 changesOver = 0;
        for (f64 at = 1'500.0; at < static_cast<f64>(task.DoneAt); at += 0.05)
        {
            ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, at, 0.0f, casualty, &task));
            ASSERT_TRUE(GuestCrowd::MapRescuer(task, guest, world, at, 0.0f, helper));
            const glm::vec3 off = helper.Position - casualty.Position;
            const f32 ahead = off.x * std::sin(casualty.Yaw) + off.z * std::cos(casualty.Yaw), left = off.x * std::cos(casualty.Yaw) - off.z * std::sin(casualty.Yaw);
            ASSERT_TRUE(left > 0.92f || ahead > 1.95f) << at << ": " << left << " m to the left, " << ahead << " m ahead";
            EXPECT_EQ(helper.Pose == GuestCrowd::Clip::Sled, std::abs(left) < 1e-3f) << at << ": the handles are the sled's";
            changesOver += left > 0.01f && ahead > 0.01f ? 1 : 0;
        }
        EXPECT_GT(changesOver, 10u) << "control: the way over was looked at";
        ASSERT_TRUE(GuestCrowd::MapGuest(guest, world, static_cast<f64>(task.DoneAt), 0.0f, casualty, &task));
        EXPECT_NEAR(casualty.Position.z, 1'000.0f, 8.0f) << "at the foot of the run";
        EXPECT_EQ(casualty.Pose, GuestCrowd::Clip::OnSled);
        EXPECT_LT(casualty.Hold, 0.0f) << "and breathes";
        ASSERT_TRUE(GuestCrowd::MapRescuer(task, guest, world, static_cast<f64>(task.DoneAt), 0.0f, helper));
        EXPECT_LT(glm::distance(helper.Position, casualty.Position), 4.0f) << "in front of the sled";
        EXPECT_EQ(helper.Pose, GuestCrowd::Clip::Sled);

        P::Patroller patroller{ 1, 0, 0 };
        ASSERT_TRUE(GuestCrowd::MapPatroller(patroller, 0, world, 5.0, 0.0f, helper));
        EXPECT_FLOAT_EQ(helper.Upright, 1.0f) << "stands about";
        // On a slope they stand on the snow, apart from each other, uphill of the station too.
        const auto ground = [](f32 x, f32 z)
        { return 500.0f + 0.1f * x - 0.5f * z; };
        LiftVisuals::GroundGrid snow;
        snow.First = { -8.0f, -8.0f };
        snow.Across = snow.Down = 9;
        for (i32 i = 0; i < 81; ++i)
            snow.Heights.Add(ground(-8.0f + 2.0f * static_cast<f32>(i % 9), -8.0f + 2.0f * static_cast<f32>(i / 9)));
        world.Snow.emplace(1, std::move(snow));
        std::vector<glm::vec3> places;
        for (u32 i = 0; i < 6; ++i)
        {
            ASSERT_TRUE(GuestCrowd::MapPatroller(patroller, i, world, 5.0, 0.0f, helper));
            EXPECT_NEAR(helper.Position.y, ground(helper.Position.x, helper.Position.z), 0.15f) << i;
            for (const glm::vec3& other : places)
                EXPECT_GT(glm::distance(other, helper.Position), 3.0f) << i;
            places.push_back(helper.Position);
        }
        patroller = { 1, 100, 200, 7, P::Duty::Sweeping };
        EXPECT_FALSE(GuestCrowd::MapPatroller(patroller, 0, world, 50.0, 0.0f, helper)) << "still on its way up";
        ASSERT_TRUE(GuestCrowd::MapPatroller(patroller, 0, world, 150.0, 0.0f, helper));
        EXPECT_NEAR(helper.Position.z, 500.0f, 8.0f);
    }
} // namespace Kestrel::Tests
