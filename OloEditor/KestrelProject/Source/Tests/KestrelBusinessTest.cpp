// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// The First Business checkpoint (#1866, CP2): the two lab loads OloServer runs at
// full scale (Fixtures/cp2-*.json), here on the playable valley's season and on a
// small region, and the finance panel over them. The audit (KestrelBusinessAudit)
// compares the ledger with counts it never saw; these tests also check that the
// audit can fail.

#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"

#include "OloEngine/Project/GameModule/GameFixture.h"
#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        constexpr u64 kSeed = 42;
        constexpr f32 kFixedStep = 1.0f / 60.0f;

        Json LoadDocument(const char* name)
        {
            std::ifstream input(ProjectDirectory() / "Fixtures" / name);
            return Json::parse(input);
        }

        struct LabRun
        {
            Ref<Scene> World;
            Json Fixture;
            Json Config;
            Json Metrics = Json::object();
            Json Invariants = Json::object();

            [[nodiscard]] const Json& Business() const
            {
                return Metrics.at("business");
            }

            void Inspect()
            {
                Invariants = Json::object();
                GameModuleHost::GetActive()->GetFixtureHooks().Inspect(*World, Fixture, Config, Metrics, Invariants);
            }

            void ExpectAllHold() const
            {
                ASSERT_FALSE(Invariants.empty());
                for (const auto& [name, result] : Invariants.items())
                    EXPECT_EQ(result, Json(true)) << name;
            }
        };

        // Steps a lab configuration as OloServer does, the Observe hook included.
        LabRun RunLab(const char* fixture, const Json& configuration, u64 seed = kSeed)
        {
            LabRun run;
            run.Fixture = LoadDocument(fixture);
            run.Config = configuration.at("data");
            run.World = PrepareGameFixtureScene(run.Fixture, configuration, seed);
            ResetWaterSystems();
            const auto& hooks = GameModuleHost::GetActive()->GetFixtureHooks();
            const u32 steps = configuration.at("engine_steps").get<u32>();
            for (u32 step = 0; step < steps; ++step)
            {
                run.World->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
                hooks.Observe(*run.World, run.Fixture, run.Metrics);
            }
            run.Inspect();
            return run;
        }

        Json RegionDay(u32 price, u32 marketPercent)
        {
            // 1 December to the evening of Saturday 20 December: the first open week.
            return { { "id", std::format("price-{}", price) }, { "engine_steps", 474 }, { "stress", false }, { "data", { { "groups", 4u }, { "restaurants", 4u }, { "market_percent", marketPercent }, { "day_pass_price", price }, { "season", 0u } } } };
        }
    } // namespace

    // The playable valley from its first morning to 1 May: every pass and meal sold is
    // in the ledger once, the days add up to its months, wages and running costs
    // post, April closes, and the restaurant bought on day 30 shows in the days after it,
    // against the same days of the same season without one.
    TEST(KestrelFirstBusiness, AValleySeasonReconcilesAndItsRestaurantShowsInTheDaysAfter)
    {
        const Json configurations = LoadDocument("cp2-first-business-season.json").at("configurations");
        const Json& configuration = configurations.at(1);
        ASSERT_EQ(configuration.at("id"), "valley-season-restaurant");
        const auto start = std::chrono::steady_clock::now();
        const LabRun run = RunLab("cp2-first-business.json", configuration);
        RecordProperty("wall_seconds", std::format("{:.2f}", std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count()));
        RecordProperty("business", run.Business().dump());
        SCOPED_TRACE(run.Business().dump());
        run.ExpectAllHold();
        for (const char* name : { "business_days_complete", "visits_conserved", "pass_sales_reconcile", "food_sales_reconcile", "days_match_ledger",
                                  "cash_explained", "running_costs_post", "running_costs_once", "season_closed", "native_demand", "paid_operators", "ledger_balanced" })
            EXPECT_TRUE(run.Invariants.contains(name)) << name;

        const Json& business = run.Business();
        EXPECT_GT(business.at("stayed_home").get<u64>(), 0u) << "staying at home is always an option (G-03)";
        EXPECT_GT(business.at("open_days").get<u64>(), 100u);
        const LabRun control = RunLab("cp2-first-business.json", configurations.at(0));
        SCOPED_TRACE(control.Business().dump());
        control.ExpectAllHold();
        const Json& bought = business.at("investment");
        const Json& without = control.Business().at("investment");
        ASSERT_EQ(bought.at("after").at("days"), 14);
        EXPECT_EQ(bought.at("before"), without.at("before")) << "one season until the restaurant opens";
        EXPECT_EQ(control.Business().at("meals"), 0);
        EXPECT_GT(bought.at("after").at("meals").get<f64>(), 0.0) << "guests eat at the restaurant the player built";
        // Not the visitors: over 12 seeds the restaurant moved them by less than 0.5% either way.
        for (const char* figure : { "satisfaction", "result_minor" })
            EXPECT_GT(bought.at("after").at(figure).get<f64>(), without.at("after").at(figure).get<f64>()) << figure;
    }

    // Price to demand on one region, one week and one seed: only the price differs.
    TEST(KestrelFirstBusiness, FewerPeopleVisitAsTheDayPassGetsDearer)
    {
        constexpr std::array<u32, 5> kPrices{ 250, 500, 1'000, 1'500, 2'500 };
        std::vector<LabRun> runs;
        for (const u32 price : kPrices)
        {
            runs.push_back(RunLab("cp2-region.json", RegionDay(price, 250)));
            SCOPED_TRACE(std::format("price {}: {}", price, runs.back().Business().dump()));
            runs.back().ExpectAllHold();
        }
        for (sizet i = 1; i < runs.size(); ++i)
        {
            SCOPED_TRACE(std::format("{} to {}", kPrices[i - 1], kPrices[i]));
            const Json& cheaper = runs[i - 1].Business();
            const Json& dearer = runs[i].Business();
            EXPECT_LT(dearer.at("day_passes_sold").get<u64>(), cheaper.at("day_passes_sold").get<u64>());
            EXPECT_GT(dearer.at("stayed_home").get<u64>(), cheaper.at("stayed_home").get<u64>());
        }
        // Neither giving passes away nor the dearest price earns most: there is a price to find.
        const auto takings = [&](sizet i)
        { return runs[i].Business().at("flows_minor").at("passes").get<i64>(); };
        EXPECT_GT(std::max({ takings(1), takings(2), takings(3) }), takings(0));
        EXPECT_GT(std::max({ takings(1), takings(2), takings(3) }), takings(4));

        const LabRun again = RunLab("cp2-region.json", RegionDay(kPrices[1], 250));
        EXPECT_EQ(StateDigest::Compute(*again.World), StateDigest::Compute(*runs[1].World)) << "one seed, one outcome";
        const LabRun larger = RunLab("cp2-region.json", RegionDay(kPrices[1], 500));
        EXPECT_GT(larger.Business().at("candidates").get<u64>(), runs[1].Business().at("candidates").get<u64>() * 19 / 10)
            << "the map's market decides how many consider a visit";
    }

    // The audit is not an identity: money or guests that only one side saw fail it.
    TEST(KestrelFirstBusiness, TheAuditCatchesMoneyAndGuestsOnlyOneSideSaw)
    {
        LabRun run = RunLab("cp2-region.json", RegionDay(500, 250));
        run.ExpectAllHold();
        auto& ledger = *Ledger::Find(*run.World);
        auto& economy = *Economy::Find(*run.World);
        const KestrelLedgerComponent books = ledger;
        const KestrelEconomyComponent log = economy;
        const auto fails = [&](std::string_view name)
        {
            run.Inspect();
            const bool failed = run.Invariants.at(std::string(name)) != Json(true);
            ledger = books;
            economy = log;
            return failed;
        };
        const Ledger::LedgerMonth december{ 1958, 12 };
        ASSERT_EQ(Ledger::RecordRevenue(ledger, Construction::kBook, december, Ledger::RevenueCategory::PassSales, 500), Ledger::PostingError::None);
        EXPECT_TRUE(fails("pass_sales_reconcile")) << "a pass posted twice";
        ASSERT_EQ(Ledger::RecordRevenue(ledger, Construction::kBook, december, Ledger::RevenueCategory::FoodAndBeverage, 100), Ledger::PostingError::None);
        EXPECT_TRUE(fails("food_sales_reconcile")) << "a meal nobody ate";
        // A running cost posted twice before midnight is in the day, the month and the
        // cash alike: only the seconds the lifts counted say otherwise.
        for (const auto category : { Ledger::ExpenseCategory::Wages, Ledger::ExpenseCategory::Energy, Ledger::ExpenseCategory::Maintenance })
        {
            ASSERT_EQ(Ledger::RecordExpense(ledger, Construction::kBook, december, category, 1), Ledger::PostingError::None);
            EXPECT_TRUE(fails("running_costs_once")) << static_cast<u32>(category);
            for (const char* blind : { "days_match_ledger", "cash_explained", "running_costs_post" })
                EXPECT_EQ(run.Invariants.at(blind), Json(true)) << blind;
        }
        // Energy posted twice and as much maintenance never: the lifts' total is right.
        ledger.Books[0].Balances[static_cast<sizet>(Ledger::Account::Energy)] += 1;
        ledger.Books[0].Balances[static_cast<sizet>(Ledger::Account::Maintenance)] -= 1;
        EXPECT_TRUE(fails("running_costs_once")) << "two errors that cancel out";
        ASSERT_FALSE(economy.Days.IsEmpty());
        economy.Days.Last().Flows.Wages -= 100;
        EXPECT_TRUE(fails("days_match_ledger")) << "a wage missing from its day";
        ++economy.Days.Last().Visitors;
        EXPECT_TRUE(fails("visits_conserved")) << "a visitor without a pass";
        economy.Days.RemoveAt(3);
        EXPECT_TRUE(fails("business_days_complete")) << "a lost day";
        run.Inspect();
        run.ExpectAllHold();
    }

    // The finance view's cash bridge and lines, on a book with every kind of movement.
    TEST(KestrelFirstBusiness, APeriodsLinesAndCashBridgeAddUp)
    {
        using namespace Ledger;
        KestrelLedgerComponent ledger;
        const LedgerMonth month{ 1950, 1 };
        const BookKey book = Construction::kBook;
        ASSERT_EQ(OpenBook(ledger, book, month, 1'000'000), PostingError::None);
        ASSERT_EQ(RecordRevenue(ledger, book, month, RevenueCategory::PassSales, 50'000), PostingError::None);
        ASSERT_EQ(RecordRevenue(ledger, book, month, RevenueCategory::FoodAndBeverage, 7'000), PostingError::None);
        ASSERT_EQ(RecordRevenue(ledger, book, month, RevenueCategory::Rental, 300), PostingError::None);
        ASSERT_EQ(RecordExpense(ledger, book, month, ExpenseCategory::Wages, 4'000), PostingError::None);
        ASSERT_EQ(RecordExpense(ledger, book, month, ExpenseCategory::Energy, 1'100), PostingError::None);
        ASSERT_EQ(RecordExpense(ledger, book, month, ExpenseCategory::Maintenance, 900), PostingError::None);
        ASSERT_EQ(RecordExpense(ledger, book, month, ExpenseCategory::Grooming, 600), PostingError::None);
        ASSERT_EQ(RecordExpense(ledger, book, month, ExpenseCategory::Research, 5'000), PostingError::None);
        ASSERT_EQ(DrawLoan(ledger, book, month, 200'000), PostingError::None);
        ASSERT_EQ(RepayLoan(ledger, book, month, 50'000), PostingError::None);
        ASSERT_EQ(PayInterest(ledger, book, month, 700), PostingError::None);
        ASSERT_EQ(Capitalize(ledger, book, month, 1, 160'000, Tunables::kDefaultDepreciation, AssetService::AwaitingOpening), PostingError::None);
        ASSERT_EQ(Capitalize(ledger, book, month, 2, 25'000, Tunables::kDefaultDepreciation, AssetService::AwaitingOpening), PostingError::None);
        ASSERT_EQ(ReverseCapitalization(ledger, book, month, 2, 25'000), PostingError::None);

        const PeriodSummary summary = MonthSummary(ledger, book, month);
        const OperatingLines expected{ .Passes = 50'000, .Food = 7'000, .OtherIncome = 300, .Wages = 4'000, .Lifts = 2'000, .Snow = 600, .OtherCosts = 5'000 };
        EXPECT_EQ(summary.Lines, expected);
        EXPECT_EQ(summary.Lines.Income(), summary.Revenue);
        EXPECT_EQ(summary.Lines.Costs(), summary.OperatingExpenses);
        EXPECT_EQ(summary.Lines.Result(), summary.OperatingProfit);
        EXPECT_EQ(summary.NetBorrowing, 150'000);
        EXPECT_EQ(summary.BuildingCash, -160'000) << "an undone building costs nothing, though its capex was posted";
        EXPECT_EQ(summary.Disposals, 0);
        EXPECT_EQ(summary.NetCashFlow, summary.OperatingProfit - summary.Interest + summary.BuildingCash + summary.NetBorrowing + summary.OwnerContributions);
    }

    // A restaurant serves the nearest open station or piste end within the walk, and
    // the player's tools read the same answer the guests' routing uses.
    TEST(KestrelFirstBusiness, ARestaurantOutOfWalkingDistanceIsKnownBeforeItIsBuilt)
    {
        auto scene = PrepareGameFixtureScene(LoadDocument("cp2-first-business.json"),
                                             LoadDocument("cp2-first-business-season.json").at("configurations").at(0), kSeed);
        ResetWaterSystems();
        // The opening money no longer pays for a tow and a restaurant (#2293).
        const auto today = Calendar::DateOf(Clock::Now(*scene), Clock::ConfigOf(*Clock::Find(*scene)));
        ASSERT_EQ(Ledger::ContributeCapital(Ledger::Ensure(*scene), Construction::kBook, { today.Year, today.Month }, 1'000'000), Ledger::PostingError::None);
        const auto place = FirstDescent::Restaurant(*scene);
        const auto reachable = Guests::FindFoodStop(*scene, place.Points[0].x, place.Points[0].y);
        EXPECT_NE(reachable.Node, 0u);
        EXPECT_EQ(reachable.State, Guests::FoodStopState::Open);
        EXPECT_GT(reachable.Metres, 0.0f);
        EXPECT_LE(reachable.Metres, static_cast<f32>(Guests::Tuning::kWalkMetres));
        const auto beyond = Guests::FindFoodStop(*scene, place.Points[0].x + 1'000.0f, place.Points[0].y);
        EXPECT_EQ(beyond.State, Guests::FoodStopState::None);

        // Close the lift and the piste: the stop is still there, and closed.
        auto& queue = scene->GetGameState().Commands;
        for (const auto& record : Construction::Find(*scene)->Records)
        {
            const auto receipt = queue.Submit(*scene, Construction::kClose, Construction::ObjectCommand{ record.Id });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
        }
        scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        const auto closed = Guests::FindFoodStop(*scene, place.Points[0].x, place.Points[0].y);
        EXPECT_EQ(closed.Node, reachable.Node);
        EXPECT_EQ(closed.State, Guests::FoodStopState::Closed);
    }

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelFinanceScript : public ::testing::Test
    {
      protected:
        // The start scene with its real HUD, a few business days in.
        void SetUp() override
        {
            ASSERT_TRUE(StartScriptRuntimeOnce());
            Json configuration = LoadDocument("cp2-first-business-season.json").at("configurations").at(0);
            m_Scene = PrepareGameFixtureScene(LoadDocument("cp2-first-business.json"), configuration, kSeed);
            ResetWaterSystems();
            m_Session.emplace(*m_Scene);
            Steps(3 * 24 + 4); // the fourth day, about half past twelve
        }

        void TearDown() override
        {
            m_Session.reset();
            m_Scene.Reset();
        }

        void Steps(u32 count)
        {
            for (u32 i = 0; i < count; ++i)
                m_Scene->OnUpdateRuntimeFixed(Timestep{ kFixedStep }, kFixedStep);
        }

        // Commands and layout settle with the clock stopped, so figures compared
        // afterwards belong to one instant.
        void Pause()
        {
            const auto receipt = m_Scene->GetGameState().Commands.Submit(*m_Scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 });
            ASSERT_TRUE(receipt.Accepted) << receipt.Reason;
            Steps(3);
        }

        [[nodiscard]] Entity Widget(std::string_view name)
        {
            Entity found = m_Scene->FindEntityByName(name);
            EXPECT_TRUE(static_cast<bool>(found)) << name;
            return found;
        }

        [[nodiscard]] std::string Text(std::string_view name)
        {
            Entity widget = Widget(name);
            return widget ? widget.GetComponent<UITextComponent>().m_Text : std::string{};
        }

        [[nodiscard]] bool Shown(std::string_view name)
        {
            Entity widget = Widget(name);
            // WidgetVisibility parks what it hides 100 000 units to the right.
            return widget && widget.GetComponent<UIRectTransformComponent>().m_AnchoredPosition.x < 50'000.0f;
        }

        // A press and a release over the button, one script tick each.
        void Click(std::string_view name)
        {
            Entity widget = Widget(name);
            ASSERT_TRUE(static_cast<bool>(widget));
            auto& button = widget.GetComponent<UIButtonComponent>();
            ASSERT_TRUE(button.m_Interactable) << name << " is disabled";
            button.m_State = UIButtonState::Pressed;
            Steps(1);
            widget.GetComponent<UIButtonComponent>().m_State = UIButtonState::Hovered;
            Steps(1);
            widget.GetComponent<UIButtonComponent>().m_State = UIButtonState::Normal;
            Steps(2);
        }

        [[nodiscard]] static std::string Money(Ledger::Money minor)
        {
            // KestrelMoney.FormatMoney: whole units, half away from zero, grouped by commas.
            const bool negative = minor < 0;
            std::string digits = std::to_string((std::abs(minor) + 50) / 100);
            for (i32 at = static_cast<i32>(digits.size()) - 3; at > 0; at -= 3)
                digits.insert(static_cast<sizet>(at), ",");
            return negative && digits != "0" ? "-" + digits : digits;
        }

        Ref<Scene> m_Scene;
        std::optional<SceneSession> m_Session;
    };

    TEST_F(KestrelFinanceScript, TheWordsAreRight)
    {
        ScriptClass checks("Kestrel", "FinanceChecks");
        for (const char* name : { "Text", "BuildingWords" })
        {
            MonoMethod* method = checks.GetMethod(name, 0);
            ASSERT_NE(method, nullptr) << name;
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, method, nullptr, &threw);
            EXPECT_FALSE(threw) << name << " logs the broken expectation";
        }
    }

    // What the player reads is what the ledger holds, and each control reaches the module.
    TEST_F(KestrelFinanceScript, ThePanelShowsTheLedgerAndItsButtonsSetPricesAndLoans)
    {
        Pause();
        EXPECT_FALSE(Shown("Finance Panel"));
        Click("Finance Button");
        ASSERT_TRUE(Shown("Finance Panel"));

        const auto month = Ledger::MonthSummary(*Ledger::Find(*m_Scene), Construction::kBook, { 1950, 1 });
        ASSERT_GT(month.Lines.Passes, 0);
        ASSERT_GT(month.Lines.Wages, 0);
        EXPECT_NE(Text("Finance Headline").find("January 1950 so far: running the resort made " + Money(month.OperatingProfit)), std::string::npos)
            << Text("Finance Headline");
        EXPECT_EQ(Text("Finance Cell 0 1"), "January 1950");
        EXPECT_EQ(Text("Finance Cell 0 3"), "Season 1949/50");
        EXPECT_EQ(Text("Finance Cell 1 0"), "Ski passes");
        EXPECT_EQ(Text("Finance Cell 1 1"), Money(month.Lines.Passes));
        EXPECT_EQ(Text("Finance Cell 1 2"), "-") << "December has no postings: a dash, not a zero";
        EXPECT_EQ(Text("Finance Cell 1 3"), Money(month.Lines.Passes)) << "the season so far is January";
        EXPECT_EQ(Text("Finance Cell 5 1"), Money(-month.Lines.Wages));
        EXPECT_EQ(Text("Finance Cell 9 1"), Money(month.OperatingProfit));
        EXPECT_EQ(Text("Finance Cell 13 1"), Money(month.NetProfit));
        EXPECT_EQ(Text("Finance Cell 14 1"), Money(month.BuildingCash));
        EXPECT_EQ(Text("Finance Cell 17 1"), Money(month.NetCashFlow));

        Click("Finance Tab 1");
        const auto* economy = Economy::Find(*m_Scene);
        ASSERT_EQ(economy->Days.Num(), 3);
        const auto today = Economy::CurrentBusinessDay(*m_Scene);
        ASSERT_TRUE(today);
        const auto& yesterday = economy->Days.Last();
        EXPECT_NE(Text("Finance Headline").find(std::format("{} stayed at home", economy->ChoseNotToVisitToday)), std::string::npos) << Text("Finance Headline");
        EXPECT_EQ(Text("Finance Cell 1 0"), "Today");
        EXPECT_EQ(Text("Finance Cell 1 6"), Money(today->Flows.Result()));
        EXPECT_EQ(Text("Finance Cell 2 0"), "Tue 3 Jan");
        EXPECT_EQ(Text("Finance Cell 2 1"), std::to_string(yesterday.Visitors));
        EXPECT_EQ(Text("Finance Cell 2 6"), Money(yesterday.Flows.Result()));
        EXPECT_NE(Text("Finance Cell 4 7").find("+ "), std::string::npos) << "the first day names what was built: " << Text("Finance Cell 4 7");
        EXPECT_EQ(Text("Finance Cell 5 0"), "") << "no rows before the first day";

        ASSERT_EQ(Economy::EffectivePassPrice(*m_Scene, "kestrel.pass.day_pass"), 500);
        Click("Finance Pass More 0");
        Click("Finance Pass More 0");
        EXPECT_EQ(Economy::EffectivePassPrice(*m_Scene, "kestrel.pass.day_pass"), 700);
        EXPECT_EQ(Text("Finance Pass Value 0"), "7");
        EXPECT_EQ(Text("Finance Cell 1 3"), "5") << "today's visitors came before noon and paid 5";
        EXPECT_EQ(Text("Finance Headline").find("usual price"), std::string::npos)
            << "the new price kept nobody at home today: " << Text("Finance Headline");
        // Had only season-pass holders decided today, no day pass price would be a reason.
        {
            auto& holders = Economy::Ensure(*m_Scene);
            const u64 asked = std::exchange(holders.DayPassAskedToday, 0);
            const Ledger::Money sum = std::exchange(holders.DayPassAskedSum, 0);
            ++holders.Revision;
            Steps(2);
            EXPECT_EQ(Text("Finance Cell 1 3"), "7") << "nobody was asked: the price in force";
            EXPECT_EQ(Text("Finance Headline").find("usual price"), std::string::npos) << Text("Finance Headline");
            holders.DayPassAskedToday = asked;
            holders.DayPassAskedSum = sum;
            ++holders.Revision;
            Steps(2);
        }
        EXPECT_NE(Text("Finance Pass Note 0").find("Above the usual 5"), std::string::npos) << Text("Finance Pass Note 0");
        EXPECT_NE(Text("Finance Note").find("Day pass costs 7 from now on"), std::string::npos) << Text("Finance Note");
        Click("Finance Pass Less 1");
        EXPECT_EQ(Economy::EffectivePassPrice(*m_Scene, "kestrel.pass.season_pass"), 5'500);

        Click("Finance Tab 2");
        const auto owed = [&]
        { return Ledger::Balance(*Ledger::FindBook(*Ledger::Find(*m_Scene), Construction::kBook), Ledger::Account::Loans); };
        ASSERT_EQ(owed(), 0);
        EXPECT_FALSE(Shown("Finance Loan 3")) << "nothing is owed yet";
        const std::string offer = Text("Finance Loan Text 0");
        Click("Finance Loan Button 0");
        EXPECT_GT(owed(), 0) << offer << ": " << Text("Finance Note");
        EXPECT_TRUE(Shown("Finance Loan 3"));
        Click("Finance Loan Button 3");
        EXPECT_EQ(owed(), 0) << Text("Finance Note");
        EXPECT_FALSE(Shown("Finance Loan 3"));

        Click("Finance Close");
        EXPECT_FALSE(Shown("Finance Panel"));
    }

    // Every loan can be read and repaid, however many there are, and a click repays the
    // loan its button showed when it went down.
    TEST_F(KestrelFinanceScript, EveryLoanIsWithinReachAndAClickNeverMovesToAnother)
    {
        Pause();
        auto& queue = m_Scene->GetGameState().Commands;
        const auto submit = [&](std::string_view name, const auto& command)
        {
            const auto receipt = queue.Submit(*m_Scene, name, command);
            ASSERT_TRUE(receipt.Accepted) << name << ": " << receipt.Reason;
            Steps(2);
            ASSERT_EQ(queue.GetOutcome(receipt.Id).Status, GameCommandStatus::Applied) << name;
        };
        const auto draw = [&](std::string_view product, Ledger::Money principal)
        { submit(Economy::kDrawLoanCommand, Economy::DrawLoanCommand{ ContentRef::FromId(product), principal }); };
        for (i32 i = 0; i < 4; ++i)
            draw("kestrel.loan.mountain_development", 1'200'000);
        draw("kestrel.loan.bank_credit", 500'000);
        const auto& loans = Economy::Find(*m_Scene)->Loans;
        ASSERT_EQ(loans.Num(), 5);
        const auto principal = [&](u64 id)
        {
            const auto found = std::ranges::find(loans, id, &Economy::LoanRecord::LoanId);
            return found != loans.end() ? found->Principal : 0;
        };
        const u64 first = loans[0].LoanId, second = loans[1].LoanId, fifth = loans[4].LoanId;

        Click("Finance Button");
        Click("Finance Tab 2");
        EXPECT_EQ(Text("Finance Loans Page"), "Loans 1 to 4 of 5");
        EXPECT_EQ(Text("Finance Loan Text 3").find("Alpine development loan"), 0u);
        EXPECT_FALSE(Widget("Finance Loans Previous").GetComponent<UIButtonComponent>().m_Interactable);
        ASSERT_TRUE(Shown("Finance Loans Page"));
        ASSERT_TRUE(Shown("Finance Loans Previous"));
        ASSERT_TRUE(Shown("Finance Loans Next"));
        Click("Finance Loans Next");
        EXPECT_EQ(Text("Finance Loans Page"), "Loan 5 of 5");
        ASSERT_TRUE(Shown("Finance Loan 3"));
        EXPECT_EQ(Text("Finance Loan Text 3").find("Local bank credit line"), 0u) << Text("Finance Loan Text 3");
        EXPECT_FALSE(Shown("Finance Loan 4"));
        Click("Finance Loan Button 3");
        EXPECT_EQ(principal(fifth), 0) << Text("Finance Note");
        EXPECT_EQ(principal(first), 1'200'000);
        EXPECT_FALSE(Shown("Finance Loans Next")) << "four loans fit one page";
        EXPECT_TRUE(Shown("Finance Loan 6"));

        // The button goes down on the first loan; that loan is paid off, as a month end
        // does, and the second moves into its row; then the button comes up.
        const auto press = [&](UIButtonState state)
        {
            Widget("Finance Loan Button 3").GetComponent<UIButtonComponent>().m_State = state;
            Steps(1);
        };
        press(UIButtonState::Pressed);
        ASSERT_NO_FATAL_FAILURE(submit(Economy::kRepayLoanCommand, Economy::RepayLoanCommand{ first, 1'200'000 }));
        ASSERT_EQ(principal(first), 0);
        press(UIButtonState::Hovered);
        press(UIButtonState::Normal);
        Steps(2);
        EXPECT_EQ(principal(second), 1'200'000) << "the loan that moved up was not clicked";
        EXPECT_EQ(Text("Finance Note"), "That loan is already paid back.");
        // The next click is meant for the loan the row shows now.
        Click("Finance Loan Button 3");
        EXPECT_EQ(principal(second), 0) << Text("Finance Note");
    }

    // The one investment, from the panel: a placed restaurant says what to do next,
    // is tested and opened with the on-screen buttons, and then sells lunch.
    TEST_F(KestrelFinanceScript, ARestaurantIsTestedAndOpenedFromItsPanelAndSellsLunch)
    {
        Pause();
        auto& queue = m_Scene->GetGameState().Commands;
        const auto placed = queue.Submit(*m_Scene, Construction::kPlace, FirstDescent::Restaurant(*m_Scene));
        ASSERT_TRUE(placed.Accepted) << placed.Reason;
        Steps(3);
        const u64 id = Construction::Find(*m_Scene)->Records.Last().Id;
        const auto status = [&]
        { return Construction::QueryAvailability(*m_Scene, id)->Status; };
        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        u64 idArg = id;
        i32 theme = 0, stage = 8;
        void* args[] = { &idArg, &theme, &stage };
        bool threw = false;
        (void)themeChecks.InvokeMethod(nullptr, themeChecks.GetMethod("PrepareVisualStage", 3), args, &threw);
        ASSERT_FALSE(threw);
        Steps(2);

        EXPECT_EQ(Text("Lift Eyebrow"), "FOOD AND SHELTER");
        EXPECT_EQ(Text("Lift Summary").find("Test"), std::string::npos) << Text("Lift Summary");
        EXPECT_EQ(status(), Construction::Lifecycle::Green) << "a building opens by itself when built";
        EXPECT_NE(Text("Lift Summary").find("m from an open stop"), std::string::npos) << Text("Lift Summary");
        ASSERT_FALSE(Shown("Route Test"));
        ASSERT_TRUE(Shown("Route Close"));
        // Close and re-open from its panel to verify both buttons work.
        Click("Route Close");
        EXPECT_EQ(status(), Construction::Lifecycle::Red);
        EXPECT_NE(Text("Lift Summary").find("Closed"), std::string::npos) << Text("Lift Summary");
        Click("Route Open");
        EXPECT_EQ(status(), Construction::Lifecycle::Green);

        const auto lunch = queue.Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ (Clock::Now(*m_Scene) / kSecondsPerDay + 1) * kSecondsPerDay + 15 * 3'600, 0, 0 });
        ASSERT_TRUE(lunch.Accepted) << lunch.Reason;
        for (u32 i = 0; i < 5'000 && (i < 2 || Clock::Find(*m_Scene)->Pacing.Advancing); ++i)
            Steps(1);
        const u64 meals = Guests::Find(*m_Scene)->Day.Meals;
        EXPECT_GT(meals, 0u);
        EXPECT_NE(Text("Lift Summary").find(std::format("Meals in the resort today {}", meals)), std::string::npos) << Text("Lift Summary");
        EXPECT_NE(Text("Lift Summary").find("m from an open stop"), std::string::npos) << Text("Lift Summary");
        EXPECT_NE(Text("Lift Summary").find("of 120 seats taken"), std::string::npos) << Text("Lift Summary");
    }

    // The ski school (#1859) from its panel on the start scene: researched, placed, tested and
    // opened, its price and instructors set with the two buttons, and a day later it has taught.
    TEST_F(KestrelFinanceScript, ASkiSchoolIsPricedAndStaffedFromItsPanelAndTeaches)
    {
        Pause();
        ASSERT_EQ(Ledger::ContributeCapital(*Ledger::Find(*m_Scene), Construction::kBook, { 1950, 1 }, 1'000'000), Ledger::PostingError::None);
        auto& queue = m_Scene->GetGameState().Commands;
        const auto cost = GameModuleHost::GetActiveContent()->Database->Find("kestrel.tech.ski_school")->GetInteger("ResearchCost").value();
        const auto research = queue.Submit(*m_Scene, Research::kResearchCommand, Research::ResearchCommand{ ContentRef::FromId("kestrel.tech.ski_school"), cost });
        ASSERT_TRUE(research.Accepted) << research.Reason;
        Steps(2);
        auto place = FirstDescent::Restaurant(*m_Scene); // ground that takes the larger restaurant takes the school
        place.Definition = ContentRef::FromId(SkiSchool::kBuilding);
        place.QuotedCost = Construction::QuotePlacement(*m_Scene, place).Cost;
        const auto placed = queue.Submit(*m_Scene, Construction::kPlace, place);
        ASSERT_TRUE(placed.Accepted) << placed.Reason;
        Steps(3);
        const u64 id = Construction::Find(*m_Scene)->Records.Last().Id;
        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        u64 idArg = id;
        i32 theme = 0, stage = 8;
        void* args[] = { &idArg, &theme, &stage };
        bool threw = false;
        (void)themeChecks.InvokeMethod(nullptr, themeChecks.GetMethod("PrepareVisualStage", 3), args, &threw);
        ASSERT_FALSE(threw);
        Steps(2);
        EXPECT_EQ(Text("Lift Eyebrow"), "SKI SCHOOL");
        EXPECT_EQ(Text("Lift Summary").find("Test"), std::string::npos) << Text("Lift Summary");
        ASSERT_FALSE(Shown("Route Test"));
        ASSERT_TRUE(Shown("Route Close"));
        Click("Route Close");
        EXPECT_NE(Text("Lift Summary").find("Closed"), std::string::npos) << Text("Lift Summary");
        ASSERT_TRUE(Shown("Route Open"));
        EXPECT_EQ(Text("Route Open Label"), "Open");

        const auto school = [&]() -> const SkiSchool::School&
        { return SkiSchool::SchoolsOf(*m_Scene)[0]; };
        ASSERT_TRUE(Shown("Route Return"));
        ASSERT_TRUE(Shown("Route Edit"));
        EXPECT_EQ(Text("Route Return Label"), "Lesson 3   /   Set 4");
        EXPECT_EQ(Text("Route Edit Label"), "2 instructors   /   Hire one");
        Click("Route Return");
        Steps(2); // the clock stands still: the new value comes through the views alone, a frame each
        EXPECT_EQ(SkiSchool::Find(*m_Scene)->LessonPrice, 400);
        EXPECT_EQ(Text("Route Return Label"), "Lesson 4   /   Set 5");
        Click("Route Edit");
        Steps(2);
        EXPECT_EQ(school().Instructors, 3u);
        EXPECT_EQ(Text("Route Edit Label"), "3 instructors   /   Hire one");

        Click("Route Open");
        ASSERT_TRUE(school().Open);
        const auto noon = queue.Submit(*m_Scene, Clock::kAdvanceToCommand, AdvanceToCommand{ (Clock::Now(*m_Scene) / kSecondsPerDay + 1) * kSecondsPerDay + 12 * 3'600, 0, 0 });
        ASSERT_TRUE(noon.Accepted) << noon.Reason;
        for (u32 i = 0; i < 5'000 && (i < 2 || Clock::Find(*m_Scene)->Pacing.Advancing); ++i)
            Steps(1);
        Steps(2);
        const auto& today = school().Today;
        EXPECT_GT(today.Learned, 0u) << "guests learn without being told to";
        EXPECT_NE(Text("Lift Summary").find(std::format("Lessons today {}, income {}", today.Lessons, Money(today.Income))), std::string::npos) << Text("Lift Summary");
    }

    // Issue #2287 item 2: a lift test started while paused says that the test waits for the
    // clock and offers a button that starts it.
    TEST_F(KestrelFinanceScript, APausedLiftTestSaysItWaitsForTheClockAndOffersToStartIt)
    {
        Pause();
        const auto* site = Construction::Find(*m_Scene);
        ASSERT_NE(site, nullptr);
        u64 liftId = 0;
        for (const auto& record : site->Records)
        {
            if (record.Present && record.Kind == Construction::Kind::Lift)
            {
                liftId = record.Id;
                break;
            }
        }
        ASSERT_NE(liftId, 0u);
        auto& queue = m_Scene->GetGameState().Commands;
        const auto closed = queue.Submit(*m_Scene, Construction::kClose, Construction::ObjectCommand{ liftId });
        ASSERT_TRUE(closed.Accepted) << closed.Reason;
        Steps(3);

        ScriptClass themeChecks("Kestrel.UI", "ThemeChecks");
        u64 idArg = liftId;
        i32 theme = 0, stage = 8;
        void* args[] = { &idArg, &theme, &stage };
        bool threw = false;
        (void)themeChecks.InvokeMethod(nullptr, themeChecks.GetMethod("PrepareVisualStage", 3), args, &threw);
        ASSERT_FALSE(threw);
        Steps(2);

        ASSERT_TRUE(Shown("Route Test"));
        Click("Route Test");
        Steps(2);
        ASSERT_EQ(Construction::QueryAvailability(*m_Scene, liftId)->Status, Construction::Lifecycle::Yellow);
        ASSERT_EQ(Clock::Find(*m_Scene)->Pacing.Speed, 0u);

        EXPECT_NE(Text("Lift Summary").find("waits for the clock"), std::string::npos) << Text("Lift Summary");
        ASSERT_TRUE(Shown("Route Edit"));
        EXPECT_EQ(Text("Route Edit Label"), "Start the clock");

        Click("Route Edit");
        Steps(2);
        EXPECT_GT(Clock::Find(*m_Scene)->Pacing.Speed, 0u) << "clicking the button starts the clock";
        EXPECT_FALSE(Shown("Route Edit"));
        EXPECT_EQ(Text("Lift Summary").find("waits for the clock"), std::string::npos) << Text("Lift Summary");
    }
#endif
} // namespace Kestrel::Tests
