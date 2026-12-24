// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The ski patrol (#1857), the ski school (#1859) and the reputation (#1860) in one
// resort: the safety category counts the patrol's own record of a day and a crash
// once, however many saw it; a lesson leaves a happier guest; every wage and lesson
// reaches the book once, over a month's end; and a save with all three at work
// resumes to the same evening. Each on its own is in the file of its name, and all
// three at every speed, frame budget and camera are the Patrol scenario of
// KestrelReplayTest.cpp.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace G = Guests;
    namespace P = Patrol;
    namespace R = Reputation;
    namespace S = SkiSchool;

    namespace
    {
        using Json = nlohmann::json;
        // The region's access node, and the blue run from its mid station to its base
        // (KestrelFixture.cpp).
        constexpr u64 kAccess = 1;
        constexpr u64 kBase = 1'000;
        constexpr u64 kBlueRun = 200'007;

        constexpr sizet Index(auto value)
        {
            return static_cast<sizet>(value);
        }

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return hour * 3'600ull + minute * 60ull;
        }

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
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

        void RunUntil(Scene& scene, u64 when)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // A January day in 1958 on one lift group with a ski school, a reputation and
        // `patrollers` in its patrol, visited by `visitors`.
        Ref<Scene> Resort(u32 patrollers, u32 visitors = 300, u32 instructors = 2)
        {
            const Json configuration = { { "id", "services" },
                                         { "engine_steps", 1u },
                                         { "stress", false },
                                         { "data", { { "visitors", std::max(visitors, 1u) }, { "groups", 1u }, { "beginner_percent", 40u }, { "intermediate_percent", 40u }, { "schools", 1u }, { "instructors", instructors }, { "lesson_price", 300u } } } };
            auto scene = PrepareGameFixtureScene(LoadDocument("cp5-ski-school.json"), configuration, 42);
            (void)R::Ensure(*scene);
            Apply(*scene, P::kSetPatrolCommand, P::SetPatrolCommand{ 0, patrollers, 0, 0 });
            if (visitors == 0)
                Apply(*scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kAccess, 0, 0, 0 });
            return scene;
        }

        // Somebody skiing now falls. The run it fell on, 0 when nobody skis.
        u64 InjureSomebody(Scene& scene)
        {
            const auto& present = G::Find(scene)->Present;
            const auto skier = std::ranges::find_if(present, [now = Clock::Now(scene)](const G::Guest& guest)
                                                    { return guest.Act == G::Activity::Skiing && guest.Day.Injured == 0 && guest.WakeAt > now; });
            if (skier == present.end())
                return 0;
            const u64 run = skier->Where;
            Apply(scene, G::kInjureSkierCommand, G::InjureSkierCommand{ run });
            return run;
        }
    } // namespace

    using KestrelResortServices = KestrelSceneTest;

    // The patrol keeps the one record of how long the injured waited, and the safety
    // category is worked out from exactly that, the wait that midnight ended included:
    // the reputation's day is closed before the patrol's.
    TEST_F(KestrelResortServices, TheSafetyCategoryCountsThePatrolsOwnRecordOfTheDay)
    {
        u32 cost[2]{};
        for (const u32 patrollers : { 0u, 3u })
        {
            SCOPED_TRACE(patrollers);
            auto resort = Resort(patrollers);
            RunUntil(*resort, At(11));
            ASSERT_NE(InjureSomebody(*resort), 0u);
            ASSERT_NE(InjureSomebody(*resort), 0u);
            RunUntil(*resort, At(23, 50));
            // A search with no guest record that nobody has reached by midnight.
            ASSERT_TRUE(P::ReportCrash(*resort, { .Guest = 0, .Segment = kBlueRun, .Permille = 500, .End = kBase, .At = At(23, 50) }));
            RunUntil(*resort, At(23, 51));
            const auto& views = resort->GetGameState().Views;
            EXPECT_EQ(views.GetColumn<u64>(P::kView, "NextHelpAt")[0], At(24)) << "midnight ends the wait, so nobody is promised 00:30";
            EXPECT_EQ(views.GetColumn<u32>(P::kView, "NextHelpFromOutside")[0], 1u);
            // Every queue of the day is counted once, by the lifts and the guests who end it.
            {
                u64 queues = 0;
                for (const auto& lift : Lifts::Find(*resort)->Operated)
                    queues += lift.BoardedToday + lift.TurnedAwayToday;
                EXPECT_GT(queues, 0u);
                EXPECT_EQ(R::Find(*resort)->Today.Waits, queues);
            }
            const auto today = P::ResponseOf(*resort)->Today;
            const auto& guests = *G::Find(*resort);
            const u64 visitors = guests.ArrivedToday, crashes = guests.Day.Crashes;
            const u64 complaints = guests.Day.Complaints[Index(G::Reason::Crash)];
            const u64 injured = guests.LeftToday[Index(G::Departure::Injured)];
            ASSERT_GE(visitors, R::Tuning::kMinimumGuests);
            ASSERT_GE(today.Reached, 2u);
            RunUntil(*resort, At(24, 1));

            const auto closed = P::ResponseOf(*resort)->Yesterday;
            EXPECT_EQ(closed.Reached, today.Reached + 1) << "the last wait is in the day that ended";
            EXPECT_EQ(closed.WaitedSeconds, today.WaitedSeconds + 600);
            const auto& reputation = *R::Find(*resort);
            ASSERT_EQ(reputation.Days.Num(), 1);
            const auto counted = [&](R::Cause cause)
            { return reputation.Memory.Causes[Index(cause)] / R::kEvidenceScale; };
            KestrelGuestsComponent same;
            same.ArrivedToday = visitors;
            EXPECT_EQ(counted(R::Cause::SlowRescue), R::CountsOf(&same, {}, closed).Causes[Index(R::Cause::SlowRescue)]);
            // One fall is one crash, whoever skied past it.
            EXPECT_EQ(counted(R::Cause::Crashes), std::min(crashes, visitors));
            EXPECT_EQ(counted(R::Cause::Injuries), injured);
            if (patrollers == 0)
                EXPECT_GT(complaints, crashes) << "guests who skied past somebody nobody had reached mind it";
            cost[patrollers == 0 ? 0 : 1] = R::Assess(reputation.Memory).Causes[Index(R::Cause::SlowRescue)].RatingHundredths;
        }
        EXPECT_GT(cost[0], cost[1]) << "patrollers on the mountain are worth stars";
    }

    // Midnight takes home whoever is still out. A guest whose run home ends in that very
    // second is home, and the safety category counts only the one staff brought.
    TEST_F(KestrelResortServices, AGuestWhoIsHomeAtMidnightItselfIsNotStranded)
    {
        constexpr u64 kRunHome = 200'001;
        auto resort = Resort(0, 0);
        RunUntil(*resort, At(23, 59));
        auto& guests = G::Ensure(*resort);
        for (const u64 arrives : { At(24), At(24, 5) })
        {
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
            guest.Home = guest.Destination = kAccess;
            guest.Where = kRunHome;
            guest.Since = At(23, 58);
            guest.WakeAt = arrives;
            guest.Act = G::Activity::Skiing;
            guest.Leaving = G::Departure::Closing;
            guest.Skill = 400;
            guest.Mood = 700;
            guest.Patience = 5;
            guest.StaminaSeconds = G::Tuning::kStaminaMax;
            guests.Present.Add(guest);
            guests.Wakes.Add({ guest.WakeAt, guest.Id }); // the earlier one first: a heap
            ++guests.Occupancy[kRunHome];
            ++guests.ArrivedToday;
        }
        G::Recount(guests);
        RunUntil(*resort, At(24, 1));
        EXPECT_EQ(guests.RecoveredOvernight, 1u);
        const auto& reputation = *R::Find(*resort);
        EXPECT_EQ(reputation.GuestsRated, 2u);
        EXPECT_EQ(reputation.Memory.Causes[Index(R::Cause::Stranded)] / R::kEvidenceScale, guests.RecoveredOvernight);
    }

    // What a lesson does to the rest of the day (G-13): the pupil's mood rises with it,
    // and so does the day's satisfaction. Which runs it then skis is
    // KestrelSkiSchool.ALessonOpensHarderRunsToTheSameGuest.
    TEST_F(KestrelResortServices, ALessonLeavesAHappierGuest)
    {
        auto resort = Resort(0, 0); // nobody to sweep, so every run is open at nine
        RunUntil(*resort, At(9));
        auto& guests = G::Ensure(*resort);
        G::Guest guest;
        guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        guest.Home = kAccess;
        guest.Where = kBase;
        guest.Since = guest.WakeAt = Clock::Now(*resort);
        guest.Skill = 100;
        guest.Challenge = 150;
        guest.Mood = 500;
        guest.Patience = 5;
        guest.StaminaSeconds = G::Tuning::kStaminaMax;
        guest.Budget = 2'000;
        guests.Present.Add(guest);
        guests.Wakes.Add({ guest.WakeAt, guest.Id });
        ++guests.ArrivedToday;
        G::Recount(guests);
        RunUntil(*resort, At(9, 1));
        ASSERT_EQ(G::FindGuest(guests, guest.Id)->Act, G::Activity::Learning);
        const u32 before = G::Satisfaction(guests);
        const auto& rules = *S::DeskOf(*resort, *S::Find(*resort)).Rules;
        RunUntil(*resort, At(9) + rules.Seconds + 60);
        const auto* pupil = G::FindGuest(guests, guest.Id);
        ASSERT_NE(pupil->Act, G::Activity::Learning);
        // Its first run after the lesson may have cost it a little of that again.
        EXPECT_GE(pupil->Mood, 500 + static_cast<i32>(rules.MoodGain) + G::Tuning::kRunMisery);
        EXPECT_GT(pupil->Mood, 500);
        EXPECT_GT(G::Satisfaction(guests), before);
    }

    // The first winter weeks of a region with paid operators, patrollers and instructors:
    // each works its own hours and all are in Wages, once, in the month they worked.
    TEST_F(KestrelResortServices, EveryWageAndLessonReachesTheBookOnceAndTheMonthCloses)
    {
        const Json fixture = LoadDocument("cp2-region.json");
        constexpr u32 kSteps = 33 * 24; // an hour each, into January
        const Json configuration = { { "id", "services" },
                                     { "engine_steps", kSteps },
                                     { "stress", false },
                                     { "data", { { "groups", 2u }, { "restaurants", 1u }, { "schools", 1u }, { "patrol", 1u }, { "reputation", 1u }, { "market_percent", 250u }, { "day_pass_price", 500u }, { "season", 0u } } } };
        auto region = PrepareGameFixtureScene(fixture, configuration, 42);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        Json metrics = Json::object(), invariants = Json::object();
        for (u32 step = 0; step < kSteps; ++step)
        {
            region->OnUpdateRuntimeFixed(Timestep{ 1.0f / 60.0f }, 1.0f / 60.0f);
            hooks.Observe(*region, fixture, metrics);
        }
        hooks.Inspect(*region, fixture, configuration.at("data"), metrics, invariants);
        const auto& business = metrics.at("business");
        SCOPED_TRACE(business.dump());
        for (const auto& [name, result] : invariants.items())
            EXPECT_EQ(result, Json(true)) << name;
        for (const char* wanted : { "running_costs_once", "lesson_income_once", "days_match_ledger", "reputation_days", "reputation_explained" })
            EXPECT_TRUE(invariants.contains(wanted)) << wanted;
        for (const char* moved : { "patrol_wages_minor", "instructor_wages_minor", "lesson_income_minor" })
            EXPECT_GT(business.at(moved).get<i64>(), 0) << moved << ": nothing moved, so nothing was tested";
        const auto* book = Ledger::FindBook(*Ledger::Find(*region), Construction::kBook);
        EXPECT_EQ(book->ClosedThrough, (Ledger::LedgerMonth{ 1958, 12 }.ToIndex())) << "December closed with nobody's pay owed";

        // The audit is not an identity: an hour nobody was paid for, or a lesson nobody took, fails it.
        P::Find(*region)->PaidSeconds += 3'600;
        S::Ensure(*region).LessonTakings += 1;
        invariants = Json::object();
        hooks.Inspect(*region, fixture, configuration.at("data"), metrics, invariants);
        EXPECT_NE(invariants.at("running_costs_once"), Json(true));
        EXPECT_NE(invariants.at("lesson_income_once"), Json(true));
    }

    TEST_F(KestrelResortServices, ASaveWithAllThreeAtWorkResumesToTheSameMidnight)
    {
        auto resort = Resort(2);
        RunUntil(*resort, At(10, 17));
        ASSERT_NE(InjureSomebody(*resort), 0u);
        RunUntil(*resort, At(10, 18));
        ASSERT_FALSE(P::Find(*resort)->Tasks.IsEmpty()) << "somebody lies on the snow";
        ASSERT_GT(G::CensusOf(*G::Find(*resort)).Learning, 0u) << "a class is on";
        ASSERT_GT(R::Find(*resort)->Today.Runs, 0u) << "and the day is being counted";
        const auto save = SaveGameSerializer::CaptureSceneState(*resort);
        ASSERT_FALSE(save.empty());
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*resort));
        for (const u64 when : { At(18), At(24, 1) })
        {
            RunUntil(*resort, when);
            RunUntil(*loaded, when);
            EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*resort)) << when;
        }
        EXPECT_EQ(R::Find(*loaded)->Days, R::Find(*resort)->Days);
        EXPECT_EQ(R::Find(*loaded)->Days.Num(), 1);
    }

    // A new game asks for the two that are off unless wanted; the ski school is switched on
    // by building one.
    TEST_F(KestrelResortServices, ANewWorldHasAPatrolAndAReputationOnlyWhenAsked)
    {
        for (const bool asked : { false, true })
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            GameNewWorldParams params;
            params.Data = asked ? Json{ { "patrol", 1u }, { "reputation", 1u } } : Json::object();
            scene->PrepareNewGameWorld(params);
            EXPECT_EQ(P::Find(std::as_const(*scene)) != nullptr, asked);
            EXPECT_EQ(R::Find(*scene) != nullptr, asked);
            EXPECT_TRUE(S::SchoolsOf(*scene).empty());
            if (asked)
                EXPECT_TRUE(P::Find(std::as_const(*scene))->AutomaticCrew);
        }
    }
} // namespace Kestrel::Tests
