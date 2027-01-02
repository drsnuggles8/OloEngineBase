// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The resort's reputation and star rating (issue #1860): the model on hand counts,
// the midnight that closes a day, the switch, the save, the digest and the panel.
// Two tests hold the rule that no guest decision reads the stars (G-03):
// NoGuestDecisionReadsTheRating plays two worlds that differ in nothing but their
// rating, and TheCodeThatDecidesForGuestsCannotSeeTheRating reads the includes.

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Serialization/Archive.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    namespace R = Reputation;

    namespace
    {
        using Json = nlohmann::json;
        constexpr f32 kFixedStep = 1.0f / 60.0f;
        constexpr u64 kSeed = 42;

        constexpr sizet At(auto value)
        {
            return static_cast<sizet>(value);
        }

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }

        // The region of the business labs for a few open days in December 1958.
        Json RegionDays(u32 steps, std::optional<u32> reputation, u32 market = 250)
        {
            Json data = { { "groups", 4u }, { "restaurants", 1u }, { "market_percent", market }, { "day_pass_price", 500u }, { "season", 0u } };
            if (reputation)
                data["reputation"] = *reputation;
            return { { "id", "reputation" }, { "engine_steps", steps }, { "stress", false }, { "data", std::move(data) } };
        }

        Ref<Scene> PrepareRegion(const Json& configuration)
        {
            Ref<Scene> scene = PrepareGameFixtureScene(LoadDocument("cp2-region.json"), configuration, kSeed);
            ResetWaterSystems();
            return scene;
        }

        // One step is an hour in this fixture.
        void Step(Scene& scene, u32 count = 1)
        {
            for (u32 i = 0; i < count; ++i)
                scene.OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        }

        // Every part of the state digest but the reputation's own.
        std::map<std::string, u64> EverythingElse(const Scene& scene)
        {
            std::map<std::string, u64> parts;
            for (const GameStateDigestPart& part : StateDigest::ComputeParts(scene))
            {
                if (part.Name != R::kDigestSection)
                    parts.emplace(part.Name, part.Value);
            }
            return parts;
        }

        R::DayCounts Day(u64 guests, u64 runs, std::initializer_list<std::pair<R::Cause, u64>> causes = {})
        {
            R::DayCounts day;
            day.Guests = guests;
            day.Runs = runs;
            for (const auto& [cause, count] : causes)
                day.Causes[At(cause)] = count;
            return day;
        }

        R::Assessment AssessDay(const R::DayCounts& day)
        {
            R::Evidence memory;
            R::Remember(memory, day);
            return R::Assess(memory);
        }
    } // namespace

    // ── The model ───────────────────────────────────────────────────────────

    TEST(KestrelReputationModel, TheStarsMissingAreTheCausesListed)
    {
        // Three runs in ten on ice cost snow 240 of 1000, one guest in five waiting too
        // long costs the lifts 200; nothing else happened.
        const auto day = AssessDay(Day(100, 1'000, { { R::Cause::IcyRuns, 300 }, { R::Cause::LongWaits, 20 } }));
        ASSERT_TRUE(day.Known);
        EXPECT_EQ(day.Scores[At(R::Category::Snow)], 760u);
        EXPECT_EQ(day.Scores[At(R::Category::Lifts)], 800u);
        for (const auto category : { R::Category::Pistes, R::Category::Comfort, R::Category::Value, R::Category::Safety })
            EXPECT_EQ(day.Scores[At(category)], 1'000u) << static_cast<u32>(category);
        EXPECT_EQ(day.Rating, 900u) << "25 % of 760, 20 % of 800 and the rest whole";
        EXPECT_EQ(day.Causes[At(R::Cause::IcyRuns)].SharePerMillion, 300'000u);
        EXPECT_EQ(day.Causes[At(R::Cause::IcyRuns)].RatingHundredths, 6'000u);
        EXPECT_EQ(day.Causes[At(R::Cause::LongWaits)].RatingHundredths, 4'000u);
        u32 listed = 0;
        for (const R::CauseEffect& effect : day.Causes)
            listed += effect.RatingHundredths;
        EXPECT_EQ(listed, (1'000u - day.Rating) * 100) << "nothing lowers the rating that is not listed";
    }

    TEST(KestrelReputationModel, ACategoryCannotLoseMoreThanItHas)
    {
        // Everyone stranded and everyone crashed: 15 times what safety has.
        const auto day = AssessDay(Day(100, 1'000, { { R::Cause::Stranded, 100 }, { R::Cause::Crashes, 100 } }));
        EXPECT_EQ(day.Scores[At(R::Category::Safety)], 0u);
        EXPECT_EQ(day.Rating, 900u) << "safety is a tenth of the rating, however bad";
        const u32 stranded = day.Causes[At(R::Cause::Stranded)].RatingHundredths, crashes = day.Causes[At(R::Cause::Crashes)].RatingHundredths;
        EXPECT_NEAR(static_cast<f64>(stranded + crashes), 10'000.0, 20.0) << "its causes share out what there was";
        EXPECT_NEAR(static_cast<f64>(stranded) / crashes, 2.0, 0.01) << "in proportion";
    }

    TEST(KestrelReputationModel, WhatNobodyExperiencedIsUnknownNotGood)
    {
        EXPECT_FALSE(R::Assess({}).Known);
        // Guests, but the storm kept every lift shut: no run, so nothing to say of the snow.
        const auto closed = AssessDay(Day(100, 0, { { R::Cause::DearPass, 100 } }));
        ASSERT_TRUE(closed.Known);
        EXPECT_EQ(closed.Scores[At(R::Category::Snow)], R::kNoScore);
        EXPECT_EQ(closed.Scores[At(R::Category::Value)], 0u);
        EXPECT_EQ(closed.Rating, 867u) << "65 of the 75 percent that are known";

        R::Evidence memory;
        R::Remember(memory, Day(100, 1'000, { { R::Cause::IcyRuns, 500 } }));
        const R::Evidence before = memory;
        R::Remember(memory, Day(0, 0));
        EXPECT_EQ(memory, before) << "a closed season is not forgotten and not forgiven";
        R::Remember(memory, Day(100, 0));
        EXPECT_EQ(memory.Runs, before.Runs);
        EXPECT_EQ(memory.Causes[At(R::Cause::IcyRuns)], before.Causes[At(R::Cause::IcyRuns)]) << "a day without runs says nothing of the runs";
    }

    TEST(KestrelReputationModel, RecentDaysAndBusyDaysCountMost)
    {
        R::Evidence memory;
        const auto bad = Day(100, 1'000, { { R::Cause::LongWaits, 100 } });
        const auto good = Day(100, 1'000);
        for (int i = 0; i < 200; ++i)
            R::Remember(memory, bad);
        EXPECT_EQ(R::Assess(memory).Scores[At(R::Category::Lifts)], 0u);
        u32 last = 0;
        for (int i = 0; i < 11; ++i)
        {
            R::Remember(memory, good);
            const u32 now = R::Assess(memory).Scores[At(R::Category::Lifts)];
            EXPECT_GT(now, last) << "each good day shows";
            last = now;
        }
        EXPECT_NEAR(last, 508.0, 5.0) << "half of what is remembered is from the last 11 days";

        R::Evidence quiet = memory, busy = memory;
        R::Remember(quiet, Day(10, 100));
        R::Remember(busy, Day(1'000, 10'000));
        EXPECT_GT(R::Assess(busy).Rating, R::Assess(quiet).Rating) << "a thousand guests tell more people than ten";

        // The largest day there can be, for years, stays in range.
        R::DayCounts huge = Day(~0ull, ~0ull);
        huge.Causes.fill(~0ull);
        for (int i = 0; i < 2'000; ++i)
            R::Remember(memory, huge);
        EXPECT_LE(memory.Guests, R::kMaxEvidence);
        EXPECT_LE(memory.Runs, R::kMaxEvidence);
        for (u32 i = 0; i < R::kCauses; ++i)
            EXPECT_LE(memory.Causes[i], R::kRules[i].Share == R::Base::Runs ? memory.Runs : memory.Guests) << i;
        EXPECT_EQ(R::Assess(memory).Rating, 0u);
    }

    // ── The world ───────────────────────────────────────────────────────────

    using KestrelReputation = KestrelSceneTest;

    // CP1's First Descent and CP2's labs name no reputation: nothing is there, nothing
    // is counted and the views have no rows.
    TEST_F(KestrelReputation, IsOffUnlessTheWorldAsksForIt)
    {
        {
            const Json configuration = { { "id", "day" }, { "engine_steps", 1u }, { "stress", false }, { "data", Json::object() } };
            Ref<Scene> descent = PrepareGameFixtureScene(LoadDocument("cp1-first-descent.json"), configuration, kSeed);
            ResetWaterSystems();
            EXPECT_EQ(R::Find(*descent), nullptr);
            EXPECT_EQ(R::FindInputs(*descent), nullptr);
        }
        Ref<Scene> region = PrepareRegion(RegionDays(1, std::nullopt));
        EXPECT_EQ(R::Find(*region), nullptr);
        R::CountRun(R::FindInputs(*region), Snow::Quality::Ice, true, true);
        Step(*region);
        const auto& views = region->GetGameState().Views;
        for (const auto view : { R::kView, R::kCategoriesView, R::kCausesView })
        {
            EXPECT_NE(views.GetVersion(view), 0u) << view;
            EXPECT_EQ(views.GetRowCount(view), 0u) << view;
        }
        EXPECT_EQ(R::Find(*region), nullptr) << "counting does not switch it on";

        // The new-world parameter does.
        for (const u32 asked : { 0u, 1u })
        {
            Ref<Scene> scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            GameNewWorldParams params;
            params.Data = Json{ { "reputation", asked } };
            scene->PrepareNewGameWorld(params);
            EXPECT_EQ(R::Find(*scene) != nullptr, asked == 1) << asked;
        }
    }

    // A December fortnight: days are logged once with their own guests, the causes
    // explain the rating, and the views say what the model says.
    TEST_F(KestrelReputation, ADayIsClosedAtMidnightWithTheGuestsItHad)
    {
        const Json fixture = LoadDocument("cp2-region.json");
        // Enough people for a queue at its lifts.
        const Json configuration = RegionDays(474, 1u, 700);
        Ref<Scene> scene = PrepareRegion(configuration);
        const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
        Json metrics = Json::object(), invariants = Json::object();
        u64 runsSeen = 0;
        for (u32 step = 0; step < 474; ++step)
        {
            const u64 day = Clock::Now(*scene) / 86'400;
            Step(*scene);
            hooks.Observe(*scene, fixture, metrics);
            const auto* reputation = R::Find(*scene);
            ASSERT_NE(reputation, nullptr);
            // The guests count the runs they finish, the reputation those they begin.
            if (Clock::Now(*scene) / 86'400 == day)
            {
                EXPECT_GE(reputation->Today.Runs, Guests::Find(*scene) ? Guests::Find(*scene)->RunsToday : 0) << Clock::Now(*scene);
                runsSeen = std::max(runsSeen, reputation->Today.Runs);
            }
        }
        hooks.Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        SCOPED_TRACE(metrics.at("reputation").dump());
        RecordProperty("reputation", metrics.at("reputation").dump());
        for (const auto& [name, result] : invariants.items())
            EXPECT_EQ(result, Json(true)) << name;
        ASSERT_TRUE(invariants.contains("reputation_days") && invariants.contains("reputation_explained"));
        EXPECT_GT(runsSeen, 0u);

        const auto& reputation = *R::Find(*scene);
        ASSERT_TRUE(R::IsRated(reputation));
        ASSERT_GT(reputation.Days.Num(), 2);
        const auto now = R::Assess(reputation.Memory);
        EXPECT_EQ(reputation.Days.Last().Rating, now.Rating);
        EXPECT_GT(now.Rating, 0u);
        EXPECT_LT(now.Rating, 1'000u) << "a week without one complaint would test nothing";
        // The queues' lengths reach it, not only their number: some wait, and not everybody for hours.
        EXPECT_LT(now.Scores[At(R::Category::Lifts)], 1'000u);
        EXPECT_GT(now.Scores[At(R::Category::Lifts)], 0u);

        const auto& views = scene->GetGameState().Views;
        ASSERT_EQ(views.GetRowCount(R::kView), 1u);
        EXPECT_EQ(views.GetColumn<u32>(R::kView, "Rated")[0], 1u);
        EXPECT_EQ(views.GetColumn<u32>(R::kView, "Rating")[0], now.Rating);
        EXPECT_EQ(views.GetColumn<u64>(R::kView, "GuestsRated")[0], reputation.GuestsRated);
        ASSERT_EQ(views.GetRowCount(R::kCategoriesView), R::kCategories);
        ASSERT_EQ(views.GetRowCount(R::kCausesView), R::kCauses);
        for (u32 i = 0; i < R::kCategories; ++i)
            EXPECT_EQ(views.GetColumn<u32>(R::kCategoriesView, "Score")[i], now.Scores[i]) << i;
        for (u32 i = 0; i < R::kCauses; ++i)
        {
            EXPECT_EQ(views.GetColumn<u32>(R::kCausesView, "RatingHundredths")[i], now.Causes[i].RatingHundredths) << i;
            EXPECT_EQ(views.GetColumn<u32>(R::kCausesView, "Category")[i], static_cast<u32>(R::kRules[i].Of)) << i;
        }

        // The audit is not an identity: a day logged with another day's guests fails it.
        auto& broken = R::Ensure(*scene);
        ++broken.Days.Last().Guests;
        invariants = Json::object();
        hooks.Inspect(*scene, fixture, configuration.at("data"), metrics, invariants);
        EXPECT_NE(invariants.at("reputation_days"), Json(true));
    }

    // What each surface, rescue and stranding counts as.
    TEST_F(KestrelReputation, TheCountsBecomeTheCausesTheyName)
    {
        auto& reputation = R::Ensure(*m_Scene);
        R::Inputs* inputs = R::FindInputs(*m_Scene);
        ASSERT_EQ(inputs, &reputation.Today);
        using enum Snow::Quality;
        for (const auto surface : { Bare, Powder, Packed, Crud, Ice, Slush, Wet })
            R::CountRun(inputs, surface, surface == Powder, surface == Packed);
        // Four queues: none, one as short as costs nothing, one half as long as the worst, one turned away.
        constexpr u64 kShort = R::Tuning::kShortWaitSeconds, kWorst = R::Tuning::kWorstWaitSeconds;
        for (const u64 seconds : { u64{ 0 }, kShort, (kShort + kWorst) / 2 })
            R::CountWait(inputs, seconds);
        R::CountTurnedAway(inputs);
        // The ski patrol's own record of the day: one reached in good time, one by outside help.
        const Patrol::ResponseDay rescues{ .Reached = 2,
                                           .OutsideHelp = 1,
                                           .WaitedSeconds = R::Tuning::kPromptRescueSeconds + R::Tuning::kSlowRescueSeconds,
                                           .WorstSeconds = static_cast<u32>(R::Tuning::kSlowRescueSeconds) };

        KestrelGuestsComponent guests;
        guests.ArrivedToday = 200;
        guests.LeftToday[At(Guests::Departure::NoTerrain)] = 3;
        guests.LeftToday[At(Guests::Departure::Injured)] = 4;
        guests.LeftToday[At(Guests::Departure::Recovered)] = 5;
        guests.LeftToday[At(Guests::Departure::PistesEarly)] = 8;
        for (u32 i = 0; i < Guests::kReasons; ++i)
            guests.Day.Complaints[i] = 10 + i;
        guests.Day.Crashes = 6; // fewer than the guests who complain of a crash: some only saw one
        const auto day = R::CountsOf(&guests, *inputs, rescues, { .StillOut = 3, .Injured = 1 });
        const std::map<R::Cause, u64> expected{
            { R::Cause::BareRuns, 1 },
            { R::Cause::IcyRuns, 1 },
            { R::Cause::CrudRuns, 1 },
            { R::Cause::SoftRuns, 2 },
            { R::Cause::TooHardRuns, 1 },
            { R::Cause::CrowdedRuns, 1 },
            { R::Cause::NothingToSki, 3 },
            { R::Cause::LongWaits, 75 }, // three eighths of the worst on average, whoever complained
            { R::Cause::Hunger, 10 + At(Guests::Reason::Hunger) },
            { R::Cause::Cold, 10 + At(Guests::Reason::Cold) },
            { R::Cause::Fatigue, 10 + At(Guests::Reason::Fatigue) },
            { R::Cause::DearPass, 10 + At(Guests::Reason::Price) },
            { R::Cause::Crashes, 6 },
            { R::Cause::Injuries, 5 },     // the four taken down and the one midnight found on the snow
            { R::Cause::SlowRescue, 100 }, // on average half as slow as the worst
            { R::Cause::Stranded, 7 },
            { R::Cause::PistesEarly, 8 },
        };
        ASSERT_EQ(expected.size(), R::kCauses);
        EXPECT_EQ(day.Guests, 200u);
        EXPECT_EQ(day.Runs, 7u);
        for (const auto& [cause, count] : expected)
            EXPECT_EQ(day.Causes[At(cause)], count) << static_cast<u32>(cause);
        EXPECT_EQ(R::CountsOf(nullptr, *inputs).Guests, 0u);

        const auto slow = [&](u64 average)
        { return R::CountsOf(&guests, *inputs, { .Reached = 1, .WaitedSeconds = average }).Causes[At(R::Cause::SlowRescue)]; };
        EXPECT_EQ(R::CountsOf(&guests, *inputs).Causes[At(R::Cause::SlowRescue)], 0u) << "nobody needed help, or there is no patrol";
        EXPECT_EQ(slow(R::Tuning::kPromptRescueSeconds), 0u);
        EXPECT_EQ(slow(R::Tuning::kSlowRescueSeconds), 200u) << "everybody has heard of it";
        EXPECT_EQ(slow(100'000), 200u) << "and it cannot get worse than that";

        const auto queues = [&](std::initializer_list<u64> waits)
        {
            R::Inputs only;
            for (const u64 seconds : waits)
                R::CountWait(&only, seconds);
            return R::CountsOf(&guests, only).Causes[At(R::Cause::LongWaits)];
        };
        EXPECT_EQ(queues({}), 0u) << "nobody rode";
        EXPECT_EQ(queues({ 60, 120, kShort }), 0u);
        const u64 normal = queues({ 120, 300, 600, 900 });
        EXPECT_GT(normal, 0u) << "a normal queue costs something";
        EXPECT_LT(normal, 40u) << "and not much";
        EXPECT_EQ(queues({ kWorst, 100'000 }), 200u) << "only a really bad one costs everything";

        // An average costs a small resort the same as a large one: an eighth for ten minutes.
        for (const u64 visitors : { 7u, 7'000u })
        {
            guests.ArrivedToday = visitors;
            R::Inputs ten;
            R::CountWait(&ten, 600);
            R::Evidence memory;
            for (u32 i = 0; i < 8; ++i)
                R::Remember(memory, R::CountsOf(&guests, ten));
            EXPECT_NEAR(R::Assess(memory).Scores[At(R::Category::Lifts)], 875.0, 1.0) << visitors << " guests a day";
        }
    }

    // ── No guest decision reads the stars (G-03) ────────────────────────────

    // One world counts its reputation, the other has none: everything else is the same.
    TEST_F(KestrelReputation, CountingItChangesNothingElse)
    {
        Ref<Scene> off = PrepareRegion(RegionDays(420, 0u));
        Ref<Scene> on = PrepareRegion(RegionDays(420, 1u));
        Step(*off, 420);
        Step(*on, 420);
        ASSERT_EQ(R::Find(*off), nullptr);
        ASSERT_NE(R::Find(*on), nullptr);
        ASSERT_GT(R::Find(*on)->GuestsRated, 0u) << "a world nobody visits proves nothing";
        EXPECT_EQ(EverythingElse(*off), EverythingElse(*on));
    }

    // Two copies of one busy resort, one held at five stars and one at none, day after
    // day. Who comes, where they ski, what they buy and every random stream stay equal.
    TEST_F(KestrelReputation, NoGuestDecisionReadsTheRating)
    {
        Ref<Scene> best = PrepareRegion(RegionDays(474, 1u));
        Ref<Scene> worst = PrepareRegion(RegionDays(474, 1u));
        const auto hold = [](Scene& scene, bool good)
        {
            auto& reputation = R::Ensure(scene);
            reputation.GuestsRated = 100'000;
            reputation.Memory.Guests = reputation.Memory.Runs = 1'000 * R::kEvidenceScale;
            reputation.Memory.Causes.fill(good ? 0 : 1'000 * R::kEvidenceScale);
            for (R::RatedDay& day : reputation.Days)
            {
                day.Rating = day.DayRating = good ? 1'000 : 0;
                day.Scores.fill(day.Rating);
            }
            ++reputation.Revision;
        };
        u64 visitors = 0;
        for (u32 step = 0; step < 474; ++step)
        {
            hold(*best, true);
            hold(*worst, false);
            ASSERT_EQ(R::Assess(R::Find(*best)->Memory).Rating, 1'000u);
            ASSERT_EQ(R::Assess(R::Find(*worst)->Memory).Rating, 0u);
            Step(*best);
            Step(*worst);
            if (const auto* guests = Guests::Find(*worst))
                visitors = std::max(visitors, guests->ArrivedToday);
        }
        ASSERT_GT(visitors, 50u) << "a resort nobody visits proves nothing";
        // What the player and any script could read differed all along.
        EXPECT_GT(best->GetGameState().Views.GetColumn<u32>(R::kView, "Rating")[0], 900u);
        EXPECT_LT(worst->GetGameState().Views.GetColumn<u32>(R::kView, "Rating")[0], 100u);
        EXPECT_EQ(EverythingElse(*best), EverythingElse(*worst));
    }

    // The same rule in the code: outside Reputation/, only the places that register,
    // digest, create and audit it, and the list of problems (#2177), the season's end (#2179) and the play log, which only
    // people read, may include a header that holds a rating.
    TEST(KestrelReputationBoundary, TheCodeThatDecidesForGuestsCannotSeeTheRating)
    {
        namespace fs = std::filesystem;
        const std::vector<std::string> allowed{ "KestrelFixture.cpp", "KestrelModule.cpp", "KestrelSeasonEnd.cpp", "KestrelStateDigest.cpp", "KestrelWorld.cpp", "PlayLog.cpp", "Problems.cpp" };
        const auto root = ProjectDirectory() / "Source/Kestrel";
        std::vector<std::string> includers;
        u32 inputs = 0, files = 0;
        for (const auto& entry : fs::recursive_directory_iterator(root))
        {
            const auto extension = entry.path().extension();
            if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h") || entry.path().parent_path().filename() == "Reputation")
                continue;
            ++files;
            std::ifstream in(entry.path(), std::ios::binary);
            std::ostringstream contents;
            contents << in.rdbuf();
            const std::string text = contents.str();
            if (text.find("Reputation/KestrelReputation.h") != std::string::npos || text.find("Reputation/KestrelReputationComponent.h") != std::string::npos ||
                text.find("Kestrel.Reputation\"") != std::string::npos)
                includers.push_back(entry.path().filename().string());
            inputs += text.find("Reputation/KestrelReputationInputs.h") != std::string::npos ? 1 : 0;
        }
        std::ranges::sort(includers);
        EXPECT_GT(files, 80u) << "the scan found almost nothing";
        EXPECT_EQ(includers, allowed) << "a new includer: it can read the rating, so it must not decide anything for a guest";
        EXPECT_GE(inputs, 1u) << "the guests report through the inputs header";

        // And that header holds no rating.
        std::ifstream in(root / "Reputation/KestrelReputationInputs.h");
        std::string line;
        while (std::getline(in, line))
            EXPECT_EQ(line.find("#include \"Kestrel/Reputation/"), std::string::npos) << line;
    }

    // ── Save and digest ─────────────────────────────────────────────────────

    namespace
    {
        KestrelReputationComponent Sample()
        {
            KestrelReputationComponent reputation;
            reputation.Today = { .Runs = 100, .BareRuns = 1, .IcyRuns = 2, .CrudRuns = 3, .SoftRuns = 4, .TooHardRuns = 5, .CrowdedRuns = 6, .Waits = 7, .LongWaitSeconds = 800 };
            reputation.Memory.Guests = 5'000;
            reputation.Memory.Runs = 60'000;
            for (u32 i = 0; i < R::kCauses; ++i)
                reputation.Memory.Causes[i] = 10 + i;
            reputation.GuestsRated = 900;
            R::RatedDay day{ 86'400, 300, 700, 650, { 600, 700, 800, 900, 1'000, R::kNoScore } };
            reputation.Days.Add(day);
            day.DayStart *= 3;
            reputation.Days.Add(day);
            return reputation;
        }

        bool Same(const KestrelReputationComponent& a, const KestrelReputationComponent& b)
        {
            return a.Today == b.Today && a.Memory == b.Memory && a.GuestsRated == b.GuestsRated && a.Days == b.Days;
        }

        std::vector<u8> Write(KestrelReputationComponent reputation)
        {
            std::vector<u8> bytes;
            FMemoryWriter writer(bytes);
            GameModuleHost::FindActiveComponent("KestrelReputationComponent")->SerializeSaveGame(writer, &reputation);
            EXPECT_FALSE(writer.IsError());
            return bytes;
        }

        // True when the block loads; `loaded` holds what it left.
        bool Read(const std::vector<u8>& bytes, KestrelReputationComponent& loaded)
        {
            FMemoryReader reader(bytes);
            GameModuleHost::FindActiveComponent("KestrelReputationComponent")->SerializeSaveGame(reader, &loaded);
            return !reader.IsError();
        }
    } // namespace

    TEST_F(KestrelReputation, TheSaveRoundTripsAndRefusesWhatNoResortEarned)
    {
        const auto sample = Sample();
        const auto bytes = Write(sample);
        KestrelReputationComponent loaded;
        ASSERT_TRUE(Read(bytes, loaded));
        EXPECT_TRUE(Same(loaded, sample));

        for (const u32 other : { 0u, 3u })
        {
            auto foreign = bytes;
            std::memcpy(foreign.data(), &other, sizeof(other));
            EXPECT_FALSE(Read(foreign, loaded)) << "format " << other;
            EXPECT_TRUE(Same(loaded, {})) << "and leaves nothing behind";
        }
        // Format 1 had every cause but the last (#2294): saves 27 and 28.
        auto older = bytes;
        constexpr sizet kLastCause = sizeof(u32) + (9 + 2 + R::kCauses - 1) * sizeof(u64);
        older.erase(older.begin() + static_cast<std::ptrdiff_t>(kLastCause), older.begin() + static_cast<std::ptrdiff_t>(kLastCause + sizeof(u64)));
        older[0] = 1;
        ASSERT_TRUE(Read(older, loaded));
        auto expected = sample;
        expected.Memory.Causes.back() = 0;
        EXPECT_TRUE(Same(loaded, expected));
        loaded = {};
        for (const sizet cut : { sizet{ 1 }, bytes.size() / 2 })
            EXPECT_FALSE(Read({ bytes.begin(), bytes.end() - static_cast<std::ptrdiff_t>(cut) }, loaded)) << "truncated by " << cut;

        const std::vector<std::pair<const char*, void (*)(KestrelReputationComponent&)>> breaks{
            { "more icy runs than runs", [](auto& r)
              { r.Today.IcyRuns = 101; } },
            { "more hard runs than runs", [](auto& r)
              { r.Today.TooHardRuns = 101; } },
            { "queues longer than any", [](auto& r)
              { r.Today.LongWaitSeconds = r.Today.Waits * R::Tuning::kWorstWaitSeconds + 1; } },
            { "queues beyond any day", [](auto& r)
              { r.Today.Waits = R::kMaxDailyCount + 1; } },
            { "runs beyond any day", [](auto& r)
              { r.Today.Runs = R::kMaxDailyCount + 1; } },
            { "evidence beyond any resort", [](auto& r)
              { r.Memory.Runs = R::kMaxEvidence + 1; } },
            { "more waiting guests than guests", [](auto& r)
              { r.Memory.Causes[At(R::Cause::LongWaits)] = r.Memory.Guests + 1; } },
            { "evidence without guests", [](auto& r)
              { r.GuestsRated = 0; r.Days.Empty(); } },
            { "more guests logged than rated", [](auto& r)
              { r.GuestsRated = 599; } },
            { "days out of order", [](auto& r)
              { r.Days[1].DayStart = r.Days[0].DayStart; } },
            { "a day that starts at noon", [](auto& r)
              { r.Days[1].DayStart += 43'200; } },
            { "a day without guests", [](auto& r)
              { r.Days[1].Guests = 0; } },
            { "six stars", [](auto& r)
              { r.Days[1].Rating = 1'200; } },
            { "a category past full marks", [](auto& r)
              { r.Days[1].Scores[0] = 1'001; } },
        };
        for (const auto& [name, edit] : breaks)
        {
            auto broken = sample;
            edit(broken);
            EXPECT_FALSE(Read(Write(broken), loaded)) << name;
        }
        auto longLog = sample;
        longLog.GuestsRated = 1'000'000;
        while (longLog.Days.Num() <= R::kMaxRatedDays)
        {
            auto day = longLog.Days.Last();
            day.DayStart += 86'400;
            longLog.Days.Add(day);
        }
        EXPECT_FALSE(Read(Write(longLog), loaded)) << "a longer log than this module keeps";
    }

    TEST_F(KestrelReputation, EveryFieldOfTheStateChangesTheDigest)
    {
        const auto without = StateDigest::Compute(*m_Scene);
        auto& reputation = R::Ensure(*m_Scene);
        EXPECT_NE(StateDigest::Compute(*m_Scene), without) << "switched on and empty is not switched off";
        reputation = Sample();
        const auto before = StateDigest::Compute(*m_Scene);
        const auto changes = [&](const char* name, auto edit)
        {
            const auto kept = reputation;
            edit(reputation);
            EXPECT_NE(StateDigest::Compute(*m_Scene), before) << name;
            reputation = kept;
            EXPECT_EQ(StateDigest::Compute(*m_Scene), before) << name;
        };
        const std::vector<std::pair<const char*, u64 R::Inputs::*>> counts{
            { "Runs", &R::Inputs::Runs }, { "BareRuns", &R::Inputs::BareRuns }, { "IcyRuns", &R::Inputs::IcyRuns }, { "CrudRuns", &R::Inputs::CrudRuns }, { "SoftRuns", &R::Inputs::SoftRuns }, { "TooHardRuns", &R::Inputs::TooHardRuns }, { "CrowdedRuns", &R::Inputs::CrowdedRuns }, { "Waits", &R::Inputs::Waits }, { "LongWaitSeconds", &R::Inputs::LongWaitSeconds }
        };
        static_assert(sizeof(R::Inputs) == 9 * sizeof(u64), "a new count: add it above, to the digest and to the save");
        for (const auto& [name, field] : counts)
            changes(name, [field](auto& r)
                    { ++(r.Today.*field); });
        changes("Memory.Guests", [](auto& r)
                { ++r.Memory.Guests; });
        changes("Memory.Runs", [](auto& r)
                { ++r.Memory.Runs; });
        for (u32 i = 0; i < R::kCauses; ++i)
            changes("Memory.Causes", [i](auto& r)
                    { ++r.Memory.Causes[i]; });
        changes("GuestsRated", [](auto& r)
                { ++r.GuestsRated; });
        changes("Days", [](auto& r)
                { r.Days.RemoveAt(0); });
        changes("DayStart", [](auto& r)
                { ++r.Days[0].DayStart; });
        changes("Guests", [](auto& r)
                { ++r.Days[0].Guests; });
        changes("Rating", [](auto& r)
                { ++r.Days[0].Rating; });
        changes("DayRating", [](auto& r)
                { ++r.Days[0].DayRating; });
        for (u32 i = 0; i < R::kCategories; ++i)
            changes("Scores", [i](auto& r)
                    { --r.Days[0].Scores[i]; });
        changes("nothing the state leaves out", [](auto& r)
                { ++r.Today.Runs; ++r.Revision; });
        ++reputation.Revision;
        reputation.Published = {};
        EXPECT_EQ(StateDigest::Compute(*m_Scene), before) << "the publisher's bookkeeping is not state";
    }

    // ── The panel ───────────────────────────────────────────────────────────

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelReputationScript : public ::testing::Test
    {
      protected:
        void SetUp() override
        {
            ASSERT_TRUE(StartScriptRuntimeOnce());
        }

        // The start scene with its real HUD, stopped so no midnight moves the figures.
        void Open(bool reputation)
        {
            const Json configuration = { { "id", "valley" }, { "engine_steps", 1u }, { "stress", false }, { "data", { { "day_pass_price", 500u }, { "season", 0u }, { "restaurant_day", 0u }, { "market_percent", 100u }, { "reputation", reputation ? 1u : 0u } } } };
            m_World = PrepareGameFixtureScene(LoadDocument("cp2-first-business.json"), configuration, kSeed);
            ResetWaterSystems();
            m_Session.emplace(*m_World);
            Step(*m_World, 3);
            const auto receipt = m_World->GetGameState().Commands.Submit(*m_World, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            Step(*m_World, 3);
        }

        void TearDown() override
        {
            m_Session.reset();
            m_World.Reset();
        }

        Entity Widget(std::string_view name)
        {
            Entity found = m_World->FindEntityByName(name);
            EXPECT_TRUE(static_cast<bool>(found)) << name;
            return found;
        }

        std::string Text(std::string_view name)
        {
            Entity widget = Widget(name);
            return widget ? widget.GetComponent<UITextComponent>().m_Text : std::string{};
        }

        bool Shown(std::string_view name)
        {
            Entity widget = Widget(name);
            // WidgetVisibility parks what it hides 100 000 units to the right.
            return widget && widget.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f;
        }

        void Click(std::string_view name)
        {
            for (const auto state : { UIButtonState::Pressed, UIButtonState::Hovered, UIButtonState::Normal })
            {
                Widget(name).GetComponent<UIButtonComponent>().m_State = state;
                Step(*m_World);
            }
            Step(*m_World);
        }

        Ref<Scene> m_World;
        std::optional<SceneSession> m_Session;
    };

    TEST_F(KestrelReputationScript, TheWordsAreRight)
    {
        ScriptClass checks("Kestrel", "ReputationChecks");
        MonoMethod* method = checks.GetMethod("Text", 0);
        ASSERT_NE(method, nullptr);
        bool threw = false;
        (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
        EXPECT_FALSE(threw) << "the log names the broken expectation";
    }

    TEST_F(KestrelReputationScript, WithoutReputationTheReadoutIsAsItWas)
    {
        Open(false);
        EXPECT_EQ(Text("HUD Rating"), "unavailable");
        EXPECT_FALSE(Shown("Reputation Button"));
        EXPECT_FALSE(Shown("Reputation Panel"));
    }

    TEST_F(KestrelReputationScript, ThePanelShowsTheStarsAndWhatCostsThem)
    {
        Open(true);
        EXPECT_EQ(Text("HUD Rating"), "not rated yet");
        ASSERT_TRUE(Shown("Reputation Button"));
        EXPECT_FALSE(Shown("Reputation Panel"));

        // A resort known for ice and queues: 3.0 of 5 stars.
        auto& reputation = R::Ensure(*m_World);
        reputation.Memory = {};
        R::Remember(reputation.Memory, Day(1'000, 10'000, { { R::Cause::IcyRuns, 10'000 }, { R::Cause::LongWaits, 1'000 } }));
        reputation.GuestsRated = 1'000;
        ++reputation.Revision;
        ASSERT_EQ(R::Assess(reputation.Memory).Rating, 600u);
        Step(*m_World, 3);
        EXPECT_EQ(Text("HUD Rating"), "3.0 / 5");
        Click("Reputation Button");
        ASSERT_TRUE(Shown("Reputation Panel"));
        EXPECT_EQ(Text("Reputation Score"), "3.0 / 5 stars");
        EXPECT_EQ(Text("Reputation Name 0"), "Snow");
        EXPECT_EQ(Text("Reputation Score 0"), "1.0");
        EXPECT_EQ(Text("Reputation Score 2"), "0.0");
        EXPECT_EQ(Text("Reputation Driver Text 0"), "Icy runs: 100 % of runs");
        EXPECT_EQ(Text("Reputation Driver Cost 0"), "-1.0");
        EXPECT_EQ(Text("Reputation Driver Text 1"), "Long waits at the lifts");
        EXPECT_FALSE(Shown("Reputation Driver 2")) << "nothing else costs a star";
        EXPECT_NE(Text("Reputation Praise").find("safety"), std::string::npos) << Text("Reputation Praise");

        // The snow map, or its reason where this process cannot draw one: either has the legend up.
        EXPECT_FALSE(Shown("Overlay Legend"));
        Click("Reputation Driver 0");
        EXPECT_TRUE(Shown("Overlay Legend")) << "the ice is shown where it lies";

        Click("Finance Button");
        EXPECT_FALSE(Shown("Reputation Panel")) << "one contextual panel at a time";
        Click("Reputation Button");
        EXPECT_FALSE(Shown("Finance Panel"));
        Click("Reputation Close");
        EXPECT_FALSE(Shown("Reputation Panel"));

        // The average queue took three quarters of the worst, a score of 850: 4.25 stars read the same in both places.
        const auto become = [&](std::initializer_list<std::pair<R::Cause, u64>> causes, u32 rating)
        {
            reputation.Memory = {};
            R::Remember(reputation.Memory, Day(1'000, 10'000, causes));
            ++reputation.Revision;
            ASSERT_EQ(R::Assess(reputation.Memory).Rating, rating);
            Step(*m_World, 3);
        };
        Click("Reputation Button");
        become({ { R::Cause::LongWaits, 750 } }, 850);
        EXPECT_EQ(Text("HUD Rating"), "4.3 / 5");
        EXPECT_EQ(Text("Reputation Score"), "4.3 / 5 stars");
        // Two causes, each too small for a tenth of a star, take one together: both are named.
        become({ { R::Cause::IcyRuns, 400 }, { R::Cause::LongWaits, 40 } }, 984);
        EXPECT_EQ(Text("Reputation Score"), "4.9 / 5 stars");
        EXPECT_EQ(Text("Reputation Drivers Caption"), "WHAT COSTS THE MOST STARS");
        ASSERT_TRUE(Shown("Reputation Driver 1"));
        EXPECT_FALSE(Shown("Reputation Driver 2"));
        EXPECT_EQ(Text("Reputation Driver Text 0"), "Icy runs: 4 % of runs");
        EXPECT_EQ(Text("Reputation Driver Cost 0"), "<0.1");
        EXPECT_EQ(Text("Reputation Driver Text 1"), "Long waits at the lifts");
    }
#endif
} // namespace Kestrel::Tests
