// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The ski school (issue #1859, G-13, AUD-25): who takes a lesson (skill, wish, price,
// money), the places instructors give, a bounded gain that changes the runs a guest
// skis afterwards, wages and income in the ledger, save and load, refusals, and the class
// on screen. The world is the ski school lab's region (KestrelFixture.cpp) with one lift
// group; the day at scale is KestrelSkiSchoolLabTest.cpp, and the replay at every speed
// is the Guests scenario of KestrelReplayTest.cpp, whose resort has a ski school.

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Presentation/SkiClass.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Serialization/Archive.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace C = Construction;
    namespace G = Guests;
    namespace S = SkiSchool;

    namespace
    {
        using Json = nlohmann::json;
        // The region's first group (KestrelFixture.cpp): its base station's node, and its
        // runs of each rank below the two lifts.
        constexpr u64 kAccess = 1;
        constexpr u64 kBase = 1'000;
        const std::set<u64> kHarderRuns{ 200'005, 200'006, 200'008, 200'009 };

        constexpr u64 At(u32 hour, u32 minute = 0)
        {
            return hour * 3'600ull + minute * 60ull;
        }

        // The lab's region with one lift group and nobody arriving.
        Ref<Scene> World(u32 schools, u32 instructors, u32 price = 300, u32 visitors = 0)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / "cp5-ski-school.json");
            const Json configuration = { { "id", "school-test" },
                                         { "engine_steps", 1u },
                                         { "stress", false },
                                         { "data", { { "visitors", std::max(visitors, 1u) }, { "groups", 1u }, { "beginner_percent", 40u }, { "intermediate_percent", 40u }, { "schools", schools }, { "instructors", instructors }, { "lesson_price", price } } } };
            auto scene = PrepareGameFixtureScene(Json::parse(input), configuration, 42);
            if (visitors == 0)
                (void)scene->GetGameState().Commands.Submit(*scene, G::kSetArrivalsCommand, G::SetArrivalsCommand{ kAccess, 0, 0, 0 });
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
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
            EXPECT_EQ(StateDigest::Compute(scene), before);
        }

        void RunUntil(Scene& scene, u64 when)
        {
            Apply(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 });
            for (int i = 0; i < 100'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene), when);
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // A guest at `node` now. Its wish, skill and money are the test's; everything it
        // does afterwards is the game's.
        u64 AddGuest(Scene& scene, u16 skill, i16 challenge, i64 budget = 2'000, u64 node = kAccess)
        {
            auto& guests = G::Ensure(scene);
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
            guest.Home = kAccess;
            guest.Where = node;
            guest.Since = guest.WakeAt = Clock::Now(scene);
            guest.Skill = skill;
            guest.Challenge = challenge;
            guest.Mood = 700;
            guest.Patience = 5;
            guest.StaminaSeconds = G::Tuning::kStaminaMax;
            guest.Budget = budget;
            guests.Present.Add(guest);
            guests.Wakes.Add({ guest.WakeAt, guest.Id });
            ++guests.ArrivedToday;
            G::Recount(guests);
            return guest.Id;
        }

        const G::Guest& GuestOf(const Scene& scene, u64 id)
        {
            const auto* guest = G::FindGuest(*G::Find(scene), id);
            EXPECT_NE(guest, nullptr);
            static const G::Guest s_None;
            return guest ? *guest : s_None;
        }

        const S::Desk& Desk(const Scene& scene)
        {
            return S::DeskOf(scene, *S::Find(scene));
        }

        i64 Balance(const Scene& scene, Ledger::Account account)
        {
            const auto* book = Ledger::FindBook(*Ledger::Find(scene), C::kBook);
            EXPECT_NE(book, nullptr);
            return book ? Ledger::Balance(*book, account) : -1;
        }

        u64 PartOf(const Scene& scene, std::string_view section)
        {
            for (const auto& part : StateDigest::ComputeParts(scene))
            {
                if (part.Name == section)
                    return part.Value;
            }
            ADD_FAILURE() << section << " is not a digest section";
            return 0;
        }
    } // namespace

    using KestrelSkiSchool = KestrelSceneTest;

    // No lesson makes a master (AUD-25), at any skill and on any snow.
    TEST_F(KestrelSkiSchool, ALessonGivesABoundedGainThatShrinksTowardsTheCeiling)
    {
        const auto rules = S::DeskOf(*m_Scene, S::Ensure(*m_Scene)).Rules;
        ASSERT_TRUE(rules) << "the project's content has the ski school's rules";
        u32 last = ~0u;
        for (u32 skill = 0; skill <= 1'000; ++skill)
        {
            const u32 good = S::GainOf(*rules, skill, Snow::Quality::Packed);
            ASSERT_LE(good, rules->MaxGain) << skill;
            ASSERT_LE(good, last) << "a better skier learns less: " << skill;
            ASSERT_LE(skill + good, std::max(skill, rules->SkillCeiling)) << skill;
            ASSERT_LE(G::TierOf(skill + good), G::TierOf(skill) + 1) << "one class of run at most: " << skill;
            ASSERT_LE(S::GainOf(*rules, skill, Snow::Quality::Ice), good) << skill;
            ASSERT_EQ(S::GainOf(*rules, skill, Snow::Quality::Bare), 0u) << skill;
            last = good;
        }
        EXPECT_EQ(S::GainOf(*rules, 0, Snow::Quality::Powder), rules->MaxGain);
        EXPECT_LT(S::GainOf(*rules, 100, Snow::Quality::Ice), S::GainOf(*rules, 100, Snow::Quality::Powder)) << "the snow matters";
        EXPECT_EQ(G::TierOf(S::GainOf(*rules, 0, Snow::Quality::Powder)), 1u) << "a first-day skier stays on the blue runs";
    }

    // The bound is the module's, not the shipped numbers': no content the schema accepts takes
    // a guest past the next harder class of run in one lesson.
    TEST_F(KestrelSkiSchool, NoValidContentTeachesMoreThanOneClassOfRunAtOnce)
    {
        for (const u32 most : { 0u, 120u, S::kMaxSkillGain })
        {
            for (const u32 ceiling : { 1u, 251u, 700u, S::kMaxSkillCeiling })
            {
                const S::Terms terms{ .MaxGain = most, .SkillCeiling = ceiling };
                for (u32 skill = 0; skill <= 1'000; ++skill)
                {
                    const u32 gain = S::GainOf(terms, skill, Snow::Quality::Packed);
                    ASSERT_LE(gain, most) << skill;
                    ASSERT_LE(skill + gain, std::max(skill, ceiling)) << skill;
                    ASSERT_LE(G::TierOf(skill + gain), G::TierOf(skill) + 1) << most << " to " << ceiling << ": " << skill;
                }
            }
        }
        const S::Terms generous{ .MaxGain = S::kMaxSkillGain, .SkillCeiling = S::kMaxSkillCeiling };
        EXPECT_EQ(220 + S::GainOf(generous, 220, Snow::Quality::Packed), G::LeastSkillOf(3) - 1) << "as good as the red runs ask, not one point more";
        EXPECT_EQ(S::GainOf(generous, 600, Snow::Quality::Packed), 200u) << "the bound cuts nobody else short";
    }

    TEST_F(KestrelSkiSchool, AGuestTakesALessonForItsSkillItsWishThePriceAndItsMoney)
    {
        auto world = World(1, 2);
        const auto& office = *S::Find(*world);
        const auto wants = [&](u16 skill, i16 challenge, i64 budget)
        {
            G::Guest guest;
            guest.Id = Lifts::kGuestRiderBit | 999;
            guest.Skill = skill;
            guest.Challenge = challenge;
            guest.Budget = budget;
            return S::Wants(*world, office, guest);
        };
        EXPECT_TRUE(wants(100, 100, 2'000)) << "the control: a beginner who wants harder runs and can pay";
        EXPECT_FALSE(wants(690, 100, 2'000)) << "a good skier has little left to learn";
        EXPECT_FALSE(wants(100, -150, 2'000)) << "one who wants an easy day does not";
        EXPECT_FALSE(wants(100, 100, 299)) << "nor one without the money";
        EXPECT_TRUE(wants(100, 100, 300));
        Apply(*world, S::kSetLessonPriceCommand, S::SetLessonPriceCommand{ 900 });
        EXPECT_FALSE(wants(100, 100, 2'000)) << "a lesson can cost more than it is worth to a guest";
        Apply(*world, S::kSetLessonPriceCommand, S::SetLessonPriceCommand{ 0 });
        EXPECT_TRUE(wants(100, 100, 0));
        EXPECT_FALSE(wants(800, 150, 0)) << "a free lesson teaches an expert nothing";
    }

    // The whole point (G-13): the same guest skis harder runs once it has had a lesson, and
    // never before. The control world is the same resort with nobody to teach.
    TEST_F(KestrelSkiSchool, ALessonOpensHarderRunsToTheSameGuest)
    {
        for (const u32 instructors : { 0u, 2u })
        {
            SCOPED_TRACE(instructors);
            auto world = World(1, instructors);
            RunUntil(*world, At(9));
            const u64 id = AddGuest(*world, 220, 150);
            ASSERT_EQ(G::TierOf(220), 1u);
            u32 harderBefore = 0, harderAfter = 0;
            u64 inClass = 0;
            for (u64 at = At(9, 1); at <= At(15); at += 60)
            {
                RunUntil(*world, at);
                const auto& guest = GuestOf(*world, id);
                if (guest.Act == G::Activity::Learning)
                {
                    ++inClass;
                    EXPECT_EQ(guest.Day.Facility, Desk(*world).Schools[0].Id);
                }
                if (guest.Act == G::Activity::Skiing && kHarderRuns.contains(guest.Where))
                    ++(guest.Skill == 220 ? harderBefore : harderAfter);
            }
            const auto& guest = GuestOf(*world, id);
            EXPECT_EQ(harderBefore, 0u) << "a beginner is never sent down a red run";
            if (instructors == 0)
            {
                EXPECT_EQ(guest.Skill, 220);
                EXPECT_EQ(guest.Budget, 2'000 - G::Tuning::kMealPrice * guest.Day.Ate);
                EXPECT_EQ(Balance(*world, Ledger::Account::SkiSchool), 0);
                EXPECT_EQ(Balance(*world, Ledger::Account::Wages), 0);
                continue;
            }
            const auto& rules = *Desk(*world).Rules;
            EXPECT_EQ(inClass, rules.Seconds / 60) << "one lesson, of the length the rules give";
            EXPECT_EQ(guest.Skill, 220 + S::GainOf(rules, 220, Snow::Quality::Packed));
            EXPECT_EQ(G::TierOf(guest.Skill), 2u);
            EXPECT_GT(harderAfter, 0u) << "and then it chooses red runs";
            EXPECT_EQ(guest.Budget, 2'000 - 300 - G::Tuning::kMealPrice * guest.Day.Ate);
            EXPECT_EQ(Balance(*world, Ledger::Account::SkiSchool), 300);
            const auto& views = world->GetGameState().Views;
            EXPECT_EQ(views.GetColumn<u32>(S::kView, "LearnedToday")[0], 1u);
            EXPECT_EQ(views.GetColumn<u32>(S::kView, "PromotedToday")[0], 1u);
            EXPECT_EQ(views.GetColumn<i64>(S::kSchoolsView, "IncomeToday")[0], 300);
        }
    }

    TEST_F(KestrelSkiSchool, AnInstructorTeachesOneGroupAndTheRestSkiOn)
    {
        auto world = World(1, 1);
        RunUntil(*world, At(9));
        const u32 group = Desk(*world).Rules->Group;
        std::vector<u64> guests;
        for (u32 i = 0; i < group + 3; ++i)
            guests.push_back(AddGuest(*world, 100, 150, 2'000, kBase));
        RunUntil(*world, At(9, 1));
        EXPECT_EQ(Desk(*world).Today.Learning, group);
        EXPECT_EQ(Desk(*world).Today.NoPlace, 3u);
        EXPECT_EQ(G::CensusOf(*G::Find(*world)).Learning, group);
        std::set<u16> places;
        for (const S::Pupil& pupil : S::Find(*world)->Pupils)
        {
            if (pupil.State == S::Lesson::Learning)
                places.insert(pupil.Place);
            else
                EXPECT_NE(GuestOf(*world, pupil.Guest).Act, G::Activity::Learning);
        }
        EXPECT_EQ(places.size(), group) << "each pupil has its own place";

        // Sending the instructor home ends no lesson, and starts none.
        const u64 school = Desk(*world).Schools[0].Id;
        Apply(*world, S::kSetInstructorsCommand, S::SetInstructorsCommand{ school, 0, 0 });
        RunUntil(*world, At(9, 30));
        EXPECT_EQ(Desk(*world).Today.Learning, group);
        RunUntil(*world, At(10, 30));
        EXPECT_EQ(Desk(*world).Today.Learning, 0u);
        EXPECT_EQ(Desk(*world).Today.Learned, group);

        // With somebody to teach again, a guest who was turned away joins as it passes.
        Apply(*world, S::kSetInstructorsCommand, S::SetInstructorsCommand{ school, 1, 0 });
        RunUntil(*world, At(14));
        EXPECT_EQ(Desk(*world).Today.Lessons, group + 3);
        EXPECT_EQ(Desk(*world).Today.NoPlace, 0u);
        EXPECT_EQ(Balance(*world, Ledger::Account::SkiSchool), 300 * static_cast<i64>(group + 3));

        RunUntil(*world, At(24, 1));
        EXPECT_TRUE(S::Find(*world)->Pupils.IsEmpty()) << "tomorrow everyone may learn again";
        EXPECT_EQ(Desk(*world).Today.Lessons, 0u);
    }

    // D-18's rule for lifts holds here too: an open school costs its hours, taught or not.
    TEST_F(KestrelSkiSchool, InstructorsArePaidForOpenHoursOnly)
    {
        auto world = World(1, 2);
        const i64 wage = Desk(*world).Rules->HourlyWage;
        RunUntil(*world, At(8));
        EXPECT_EQ(Balance(*world, Ledger::Account::Wages), 0);
        RunUntil(*world, At(12, 30));
        EXPECT_EQ(Balance(*world, Ledger::Account::Wages), 2 * wage * 4);
        const u64 school = Desk(*world).Schools[0].Id;
        Apply(*world, C::kSetClosures, C::ClosuresCommand{ school, 1, 0 });
        RunUntil(*world, At(13, 30));
        EXPECT_EQ(Balance(*world, Ledger::Account::Wages), 2 * wage * 4) << "a closed school pays nobody";
        Apply(*world, C::kSetClosures, C::ClosuresCommand{ school, 0, 0 });
        RunUntil(*world, At(20));
        EXPECT_EQ(Balance(*world, Ledger::Account::Wages), 2 * wage * 7) << "until the lifts close at 16:30";
        EXPECT_TRUE(Ledger::CheckInvariants(*Ledger::Find(*world)).empty());
    }

    // How it is switched on: a resort whose school has nobody to teach is, to its guests, a
    // resort without one. Not one decision or random draw differs.
    TEST_F(KestrelSkiSchool, WithoutAStaffedSchoolTheGuestsDayIsUnchanged)
    {
        std::vector<u64> guests, streams;
        for (const auto& [schools, instructors] : { std::pair{ 0u, 2u }, std::pair{ 1u, 0u }, std::pair{ 1u, 2u } })
        {
            auto world = World(schools, instructors, 300, 300);
            RunUntil(*world, At(13));
            guests.push_back(PartOf(*world, "Kestrel.Guests"));
            streams.push_back(PartOf(*world, "rng:Kestrel.Guests"));
        }
        EXPECT_EQ(guests[0], guests[1]);
        EXPECT_EQ(streams[0], streams[1]);
        EXPECT_NE(guests[0], guests[2]) << "negative control: a staffed school does change the day";
    }

    TEST_F(KestrelSkiSchool, CommandsRefuseWhatTheRulesDoNotAllow)
    {
        auto world = World(1, 2);
        const u64 school = Desk(*world).Schools[0].Id;
        ExpectRefused(*world, S::kSetLessonPriceCommand, S::SetLessonPriceCommand{ -1 }, "A lesson costs");
        ExpectRefused(*world, S::kSetLessonPriceCommand, S::SetLessonPriceCommand{ S::kMaxLessonPrice + 1 }, "A lesson costs");
        ExpectRefused(*world, S::kSetInstructorsCommand, S::SetInstructorsCommand{ school, Desk(*world).Rules->MaxInstructors + 1, 0 }, "instructors");
        const u64 lift = C::Find(*world)->Records[0].Id;
        ExpectRefused(*world, S::kSetInstructorsCommand, S::SetInstructorsCommand{ lift, 1, 0 }, "no ski school");
    }

    // Demolishing the school during a lesson: the class ends its hour, the day's figures keep it.
    TEST_F(KestrelSkiSchool, ADemolishedSchoolFinishesItsClassAndStopsCosting)
    {
        auto world = World(1, 1);
        RunUntil(*world, At(9));
        const u64 id = AddGuest(*world, 100, 150, 2'000, kBase);
        RunUntil(*world, At(9, 1));
        ASSERT_EQ(GuestOf(*world, id).Act, G::Activity::Learning);
        const i64 wages = Balance(*world, Ledger::Account::Wages);
        Apply(*world, C::kDemolish, C::ObjectCommand{ Desk(*world).Schools[0].Id });
        RunUntil(*world, At(10, 5));
        EXPECT_GT(GuestOf(*world, id).Skill, 100);
        EXPECT_EQ(Desk(*world).Schools.Num(), 0);
        EXPECT_EQ(Desk(*world).Today.Learned, 1u);
        EXPECT_EQ(Balance(*world, Ledger::Account::Wages), wages);
    }

    // The guest and its lesson are two blocks of a save. A gain fit for a beginner is not
    // added to a better skier because the two disagree.
    TEST_F(KestrelSkiSchool, ALessonForAnotherSkillTeachesNothing)
    {
        auto world = World(1, 1);
        RunUntil(*world, At(9));
        const u64 id = AddGuest(*world, 220, 150, 2'000, kBase);
        RunUntil(*world, At(9, 1));
        ASSERT_EQ(GuestOf(*world, id).Act, G::Activity::Learning);
        S::Ensure(*world).Pupils[0].SkillBefore = 100;
        S::Ensure(*world).Roster.Valid = false;
        RunUntil(*world, At(10, 5));
        EXPECT_NE(GuestOf(*world, id).Act, G::Activity::Learning);
        EXPECT_EQ(GuestOf(*world, id).Skill, 220);
        EXPECT_EQ(Desk(*world).Today.Learned, 1u) << "its place is free again";
        EXPECT_EQ(Desk(*world).Today.Gained, 0u);
    }

    TEST_F(KestrelSkiSchool, ASaveInTheMiddleOfALessonResumesToTheSameEvening)
    {
        auto world = World(1, 2, 300, 200);
        Apply(*world, S::kSetLessonPriceCommand, S::SetLessonPriceCommand{ 200 });
        RunUntil(*world, At(10, 17));
        ASSERT_GT(Desk(*world).Today.Learning, 0u);
        const auto save = SaveGameSerializer::CaptureSceneState(*world);
        ASSERT_FALSE(save.empty());
        auto loaded = Scene::Create();
        loaded->SetRenderingEnabled(false);
        loaded->PinGameContent();
        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*world));
        EXPECT_EQ(Desk(*loaded).Today.Learning, Desk(*world).Today.Learning);
        RunUntil(*world, At(18));
        RunUntil(*loaded, At(18));
        EXPECT_EQ(StateDigest::Compute(*loaded), StateDigest::Compute(*world));
    }

    // Any building may be a school, so a save reads back staffing for as many as it can hold.
    TEST_F(KestrelSkiSchool, StaffingForThousandsOfSchoolsIsReadBack)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelSkiSchoolComponent");
        ASSERT_NE(info, nullptr);
        KestrelSkiSchoolComponent office;
        for (u64 school = 1; school <= 5'000; ++school)
            office.Staff.Add({ school, 1 });
        std::vector<u8> bytes;
        FMemoryWriter writer(bytes);
        info->SerializeSaveGame(writer, &office);
        KestrelSkiSchoolComponent loaded;
        FMemoryReader reader(bytes);
        info->SerializeSaveGame(reader, &loaded);
        ASSERT_FALSE(reader.IsError());
        EXPECT_EQ(loaded.Staff.Num(), 5'000);
        EXPECT_EQ(loaded.Staff.Last().Building, 5'000u);
    }

    // D-6: a block this module could not have written refuses the load.
    TEST_F(KestrelSkiSchool, AnInconsistentSaveIsRefusedLoudly)
    {
        const GameComponentInfo* info = GameModuleHost::FindActiveComponent("KestrelSkiSchoolComponent");
        ASSERT_NE(info, nullptr);
        KestrelSkiSchoolComponent office;
        office.HasPrice = true;
        office.LessonPrice = 400;
        office.WageRemainder = 7;
        office.Staff.Add({ 5, 3 });
        const u64 rider = Lifts::kGuestRiderBit;
        office.Pupils.Add({ rider | 1, 5, 400, 100, 80, 0, S::Lesson::Learning });
        office.Pupils.Add({ rider | 2, 5, 400, 150, 70, 1, S::Lesson::Learning });
        office.Pupils.Add({ rider | 3, 5, 0, 150, 0, 0, S::Lesson::NoPlace });
        const auto write = [&](KestrelSkiSchoolComponent component)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            info->SerializeSaveGame(writer, &component);
            return bytes;
        };
        const auto read = [&](const std::vector<u8>& bytes, KestrelSkiSchoolComponent& component)
        {
            FMemoryReader reader(bytes);
            info->SerializeSaveGame(reader, &component);
            return !reader.IsError();
        };
        {
            KestrelSkiSchoolComponent loaded;
            ASSERT_TRUE(read(write(office), loaded));
            ASSERT_EQ(loaded.Pupils.Num(), 3);
            EXPECT_EQ(loaded.LessonPrice, 400);
            EXPECT_EQ(loaded.WageRemainder, 7u);
            EXPECT_EQ(loaded.Staff[0].Instructors, 3u);
            EXPECT_EQ(loaded.Pupils[1].Gain, 70);
            EXPECT_EQ(loaded.Pupils[2].State, S::Lesson::NoPlace);
        }
        const auto refused = [&](auto&& corrupt, std::string_view what)
        {
            KestrelSkiSchoolComponent broken = office;
            corrupt(broken);
            KestrelSkiSchoolComponent loaded;
            EXPECT_FALSE(read(write(broken), loaded)) << what;
            EXPECT_TRUE(loaded.Pupils.IsEmpty()) << what << " leaves nothing behind";
        };
        refused([](auto& broken)
                { broken.LessonPrice = -1; }, "a negative price");
        refused([](auto& broken)
                { broken.WageRemainder = 3'600; }, "a whole minor unit left in the remainder");
        refused([](auto& broken)
                { broken.Staff[0].Instructors = S::kMaxInstructors + 1; }, "more instructors than any school has");
        refused([](auto& broken)
                { std::swap(broken.Pupils[0], broken.Pupils[1]); }, "pupils out of order");
        refused([](auto& broken)
                { broken.Pupils[0].Guest = 1; }, "a pupil who is no guest");
        refused([](auto& broken)
                { broken.Pupils[1].Place = 0; }, "two pupils in one place");
        refused([](auto& broken)
                { broken.Pupils[0].Gain = 950; }, "a gain past the skill scale");
        refused([](auto& broken)
                { broken.Pupils[0].Gain = 900; }, "a first-day skier taught to the top of the scale");
        refused([](auto& broken)
                { broken.Pupils[0].Gain = 450; }, "a gain from blue runs to black");
        refused([](auto& broken)
                { broken.Pupils[0].SkillBefore = 900; }, "a good skier who learned as much as a beginner");
        refused([](auto& broken)
                { broken.Pupils[2].SkillBefore = 1'001; }, "a skill past the scale");
        refused([](auto& broken)
                { broken.Pupils[2].Gain = 10; }, "a guest who learned without a place");
        auto foreign = write(office);
        const u32 other = 99;
        std::memcpy(foreign.data(), &other, sizeof(other));
        KestrelSkiSchoolComponent loaded;
        EXPECT_FALSE(read(foreign, loaded)) << "another format";
        auto cut = write(office);
        cut.resize(cut.size() - 3);
        EXPECT_FALSE(read(cut, loaded)) << "a truncated block";
    }

    // What the player sees: pupils in lanes beside the building, on the ground, skiing down
    // and stepping back up without ever jumping.
    TEST(KestrelSkiClass, PupilsPractiseOnTheSnowBesideTheSchoolWithoutJumping)
    {
        S::School school;
        school.Id = 7;
        school.Center = { 100.0f, 53.5f, 200.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        // A plane that falls 1 m in 10 along +X.
        const SkiClass::Ground ground = [](glm::vec2 at) -> std::optional<f32>
        { return 60.0f - 0.1f * at.x; };
        const u32 places = 48;
        const auto meadow = SkiClass::LayOut(school, places, { 100.0f, 140.0f }, ground);
        ASSERT_EQ(meadow.Lanes.Num(), static_cast<i32>(places));
        EXPECT_NEAR(meadow.Downhill.x, 1.0f, 1e-3f) << "they ski downhill";
        EXPECT_FALSE(SkiClass::At(meadow, places, 0.0f).has_value());

        const f32 corner = 0.5f * std::hypot(school.Size.x, school.Size.z);
        const glm::vec2 centre{ school.Center.x, school.Center.z };
        for (u32 place = 0; place < places; ++place)
        {
            SCOPED_TRACE(place);
            auto last = SkiClass::At(meadow, place, 0.0f);
            ASSERT_TRUE(last);
            f32 low = last->Position.x, high = last->Position.x;
            bool skied = false;
            for (f32 t = 0.05f; t < 120.0f; t += 0.05f)
            {
                const auto pose = SkiClass::At(meadow, place, t);
                ASSERT_TRUE(pose);
                ASSERT_LT(glm::distance(pose->Position, last->Position), 0.25f) << "at " << t;
                ASSERT_LT(std::abs(std::remainder(pose->Yaw - last->Yaw, 6.2831853f)), 0.2f) << "at " << t;
                ASSERT_NEAR(pose->Position.y, 60.0f - 0.1f * pose->Position.x, 0.01f) << "on the snow";
                ASSERT_GT(glm::distance(glm::vec2(pose->Position.x, pose->Position.z), centre), corner) << "clear of the building";
                if (pose->Skiing)
                {
                    skied = true;
                    ASSERT_GE(pose->Position.x, last->Position.x - 1e-3f) << "skiing goes downhill";
                }
                low = std::min(low, pose->Position.x);
                high = std::max(high, pose->Position.x);
                last = pose;
            }
            EXPECT_TRUE(skied);
            EXPECT_NEAR(high - low, SkiClass::kDescentMetres, 0.05f);
            for (u32 other = 0; other < place; ++other)
                EXPECT_GT(glm::distance(meadow.Lanes[static_cast<i32>(place)][0], meadow.Lanes[static_cast<i32>(other)][0]), 1.0f) << other;
        }
    }

    // Beside its class, on the snow, looking at it, and nobody skis into it.
    TEST(KestrelSkiClass, AnInstructorStandsBesideTheClassAndTeaches)
    {
        S::School school;
        school.Id = 7;
        school.Center = { 100.0f, 53.5f, 200.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        GuestCrowd::ProxyWorld world;
        const u32 places = 48, groups = places / SkiClass::kLanes;
        const auto& meadow = world.Classes.Meadows.emplace(school.Id, SkiClass::LayOut(school, places, { 100.0f, 140.0f }, [](glm::vec2 at) -> std::optional<f32>
                                                                                       { return 60.0f - 0.1f * at.x; }))
                                 .first->second;
        const f32 corner = 0.5f * std::hypot(school.Size.x, school.Size.z);
        ASSERT_EQ(meadow.Teachers.Num(), static_cast<i32>(groups));
        for (u32 group = 0; group < groups; ++group)
        {
            SCOPED_TRACE(group);
            const auto stand = SkiClass::TeacherAt(meadow, group);
            ASSERT_TRUE(stand);
            EXPECT_NEAR(stand->Position.y, 60.0f - 0.1f * stand->Position.x, 0.01f) << "on the snow";
            EXPECT_GT(glm::distance(glm::vec2(stand->Position.x, stand->Position.z), glm::vec2(100.0f, 200.0f)), corner) << "clear of the building";
            const glm::vec3 looks(std::sin(stand->Yaw), 0.0f, std::cos(stand->Yaw));
            EXPECT_NEAR(glm::dot(looks, meadow.Downhill), 0.0f, 1e-3f) << "skis across the slope";
            for (u32 place = 0; place < places; ++place)
            {
                for (const auto& at : meadow.Lanes[static_cast<i32>(place)])
                {
                    EXPECT_GT(glm::distance(at, stand->Position), 2.5f) << place;
                    EXPECT_TRUE(place / SkiClass::kLanes != group || glm::dot(at - stand->Position, looks) > 2.0f) << "in front of it";
                }
            }

            // The figure: its own clothes, on the slope, and no jump between teaching and watching.
            std::set<GuestCrowd::Clip> does;
            for (f32 t = 0.0f; t < 30.0f; t += 0.05f)
            {
                GuestCrowd::Proxy drawn;
                ASSERT_TRUE(GuestCrowd::MapInstructor({ school.Id, group }, world, t, drawn));
                EXPECT_EQ(drawn.Position, stand->Position);
                EXPECT_EQ(drawn.Body, GuestMotion::Active().SkiInstructor);
                EXPECT_NEAR(drawn.Ground.x / drawn.Ground.y, 0.1f, 1e-3f) << "it stands on the slope as it falls";
                ASSERT_GE(drawn.Hold, 0.0f);
                ASSERT_LT(drawn.Hold, 1.0f);
                does.insert(drawn.Pose);
            }
            EXPECT_EQ(does, (std::set{ GuestCrowd::Clip::Queue, GuestCrowd::Clip::Instruct }));
        }
        EXPECT_FALSE(SkiClass::TeacherAt(meadow, groups));
        GuestCrowd::Proxy drawn;
        EXPECT_FALSE(GuestCrowd::MapInstructor({ 8, 0 }, world, 0.0f, drawn)) << "a school that is gone";
        const auto scene = Scene::Create();
        EXPECT_EQ(PeopleAt::Describe(*scene, GuestCrowd::kInstructorIds | 1), "Ski instructor\nTeaches a class");
    }

    // One for as many pupils as the rules give one, and none beside an empty slope.
    TEST(KestrelSkiClass, EveryClassInProgressHasOneInstructor)
    {
        auto scene = World(1, 3);
        const u64 school = S::SchoolsOf(*scene)[0].Id;
        const u32 size = S::DeskOf(*scene, S::Ensure(*scene)).Rules->Group;
        SkiClass::World world;
        SkiClass::Refresh(*scene, world, {}, 1);
        EXPECT_TRUE(world.Instructors.IsEmpty());

        auto& office = S::Ensure(*scene);
        for (const u32 place : { 0u, 1u, size - 1, 2 * size })
            office.Pupils.Add({ .Guest = place + 1, .School = school, .Place = static_cast<u16>(place), .State = S::Lesson::Learning });
        office.Pupils.Add({ .Guest = 500, .School = school, .Place = static_cast<u16>(size), .State = S::Lesson::Learned });
        office.Roster = {}; // derived: counts the pupils again
        SkiClass::Refresh(*scene, world, {}, 1);
        ASSERT_EQ(world.Instructors.Num(), 2) << "the second class has finished";
        EXPECT_EQ(world.Instructors[0], (SkiClass::Teaching{ school, 0 }));
        EXPECT_EQ(world.Instructors[1], (SkiClass::Teaching{ school, 2 * size / SkiClass::kLanes }));
    }

    // A group that gives way to a road does not take the place of a later one.
    TEST(KestrelSkiClass, EveryGroupHasAPlaceOfItsOwn)
    {
        S::School school;
        school.Id = 7;
        school.Center = { 0.0f, 3.5f, 0.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        for (const f32 z : { -19.0f, 0.0f, 19.0f })
        {
            SCOPED_TRACE(z);
            const std::array<LiftBoarding::KeepOut, 1> road{ { { { 12.0f, z }, { 31.0f, z }, 5.0f } } };
            const auto meadow = SkiClass::LayOut(school, 48, { 0.0f, 40.0f }, [](glm::vec2) -> std::optional<f32>
                                                 { return 0.0f; }, road);
            ASSERT_EQ(meadow.Lanes.Num(), 48);
            for (i32 i = 0; i < meadow.Lanes.Num(); ++i)
            {
                EXPECT_FALSE(road[0].Contains({ meadow.Lanes[i][1].x, meadow.Lanes[i][1].z })) << i;
                for (i32 k = 0; k < i; ++k)
                    EXPECT_GT(glm::distance(meadow.Lanes[i][1], meadow.Lanes[k][1]), 1.0f) << i << " and " << k;
            }
        }
    }

    // A piste laid over the meadow moves no ground, but the class moves off it.
    TEST(KestrelSkiClass, TheMeadowMovesOutOfTheWayOfANewPiste)
    {
        auto scene = World(1, 3);
        const u64 school = S::SchoolsOf(*scene)[0].Id;
        GuestCrowd::ProxyWorld world;
        GuestCrowd::Refresh(*scene, world);
        const auto was = world.Classes.Meadows.at(school);
        ASSERT_FALSE(was.Lanes.IsEmpty());
        const glm::ivec2 middle = glm::ivec2(100.0f * glm::vec2(was.Lanes[0][0].x, was.Lanes[0][0].z));
        namespace N = PisteNetwork;
        N::CorridorEdit piste;
        piste.Edge = { 900'003, 900'001, 900'002, 60, 200, 0 };
        piste.SampleCount = 2;
        for (const i32 end : { 0, 1 })
        {
            const N::Point at{ middle.x, middle.y + (end ? 15'000 : -15'000) };
            Apply(*scene, N::kEditNode, N::Node{ 900'001ull + static_cast<u64>(end), at, N::NodeKind::Junction });
            piste.Samples[static_cast<sizet>(end)] = { at, 100'000 - end * 10'000, 1'000 };
        }
        Apply(*scene, N::kEditCorridor, piste);
        const auto crossed = [&](const SkiClass::Meadow& meadow)
        {
            return std::ranges::any_of(meadow.Lanes, [&](const auto& lane)
                                       { return std::ranges::any_of(lane, [&](const glm::vec3& at)
                                                                    { return std::abs(at.x - 0.01f * static_cast<f32>(middle.x)) < 4.0f; }); });
        };
        EXPECT_TRUE(crossed(was)) << "control";
        const u64 ground = world.GroundKey;
        GuestCrowd::Refresh(*scene, world);
        EXPECT_EQ(world.GroundKey, ground) << "control: the ground is as it was";
        EXPECT_FALSE(crossed(world.Classes.Meadows.at(school)));
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    using KestrelSkiSchoolScript = KestrelScriptTest;

    TEST_F(KestrelSkiSchoolScript, ThePanelsWordsAreRight)
    {
        ScriptClass checks("Kestrel", "SkiSchoolChecks");
        auto* method = checks.GetMethod("Words", 0);
        ASSERT_NE(method, nullptr);
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
        EXPECT_FALSE(threw) << "SkiSchoolChecks.Words logs the broken expectation";
    }
#endif
} // namespace Kestrel::Tests
