// Posting throughput at slice load (issue #1844): the transactions of 20 000 guests
// in one simulated day, posted one by one through the ledger's rules, and the cost
// of publishing the views of a ledger twenty years old.
//
// The test checks that every posting lands and the books still balance. It prints
// its timings and records them as test properties, but asserts none: a timing is
// only evidence from a Release build on a quiet machine, which this test cannot
// know it has. The overnight measurement for the PR sets KESTREL_LEDGER_BENCH_DAYS
// (default 2) to time a whole season.
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"

#include "OloEngine/Project/GameModule/GameSceneState.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace Kestrel::Ledger;

    namespace
    {
        constexpr BookKey kResort{ 1, 1 };
        constexpr u32 kGuestsPerDay = 20'000;
        constexpr u32 kDaysPerMonth = 30;

        // What one guest spends in a day: a pass, two meals, a rental, and a lesson
        // for every fourth guest. 4.25 postings a guest, 85 000 a day, plus the
        // day's five running-cost postings. The mix is a load model for this
        // measurement, not a design figure: demand and prices are #1751's.
        struct DayTotals
        {
            u64 Postings = 0;
            Money Revenue = 0;
            Money Expenses = 0;
        };

        DayTotals PostOneDay(KestrelLedgerComponent& ledger, LedgerMonth month, u32 day)
        {
            DayTotals totals;
            const auto post = [&](PostingError error, Money amount, bool revenue)
            {
                if (error != PostingError::None)
                    return false;
                ++totals.Postings;
                (revenue ? totals.Revenue : totals.Expenses) += amount;
                return true;
            };
            for (u32 guest = 0; guest < kGuestsPerDay; ++guest)
            {
                const Money pass = 300 + static_cast<Money>((guest * 7u + day) % 900u);
                const Money meal = 80 + static_cast<Money>((guest * 13u + day) % 400u);
                const Money rental = 150 + static_cast<Money>((guest * 3u) % 200u);
                if (!post(RecordRevenue(ledger, kResort, month, RevenueCategory::PassSales, pass), pass, true) ||
                    !post(RecordRevenue(ledger, kResort, month, RevenueCategory::FoodAndBeverage, meal), meal, true) ||
                    !post(RecordRevenue(ledger, kResort, month, RevenueCategory::FoodAndBeverage, meal + 20), meal + 20, true) ||
                    !post(RecordRevenue(ledger, kResort, month, RevenueCategory::Rental, rental), rental, true))
                    return totals;
                if (guest % 4 == 0 && !post(RecordRevenue(ledger, kResort, month, RevenueCategory::SkiSchool, 900), 900, true))
                    return totals;
            }
            for (const ExpenseCategory category :
                 { ExpenseCategory::Wages, ExpenseCategory::Energy, ExpenseCategory::Snowmaking, ExpenseCategory::Grooming, ExpenseCategory::Maintenance })
            {
                if (!post(RecordExpense(ledger, kResort, month, category, 250'000), 250'000, false))
                    return totals;
            }
            return totals;
        }

        u32 BenchDays()
        {
            // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any test thread exists
            if (const char* value = std::getenv("KESTREL_LEDGER_BENCH_DAYS"))
            {
                const long days = std::strtol(value, nullptr, 10);
                if (days >= 1 && days <= 365)
                    return static_cast<u32>(days);
            }
            return 2;
        }

        using Clock = std::chrono::steady_clock;

        f64 Milliseconds(Clock::duration elapsed)
        {
            return std::chrono::duration<f64, std::milli>(elapsed).count();
        }
    } // namespace

    class KestrelLedgerThroughput : public KestrelSceneTest
    {
    };

    TEST_F(KestrelLedgerThroughput, TwentyThousandGuestsADayPostAndBalance)
    {
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kResort, { 1951, 11 }, 10'000'000)));
        const u32 days = BenchDays();

        std::vector<f64> dayMs;
        dayMs.reserve(days);
        DayTotals season;
        for (u32 day = 0; day < days; ++day)
        {
            const LedgerMonth month = LedgerMonth::FromIndex(LedgerMonth{ 1951, 11 }.ToIndex() + static_cast<i32>(day / kDaysPerMonth));
            const auto start = Clock::now();
            const DayTotals totals = PostOneDay(ledger, month, day);
            dayMs.push_back(Milliseconds(Clock::now() - start));
            ASSERT_EQ(totals.Postings, 85'005u) << "day " << day << " stopped early: a posting was refused";
            season.Postings += totals.Postings;
            season.Revenue += totals.Revenue;
            season.Expenses += totals.Expenses;
        }

        // Every posting landed, and the books still balance and reconcile.
        EXPECT_EQ(CheckInvariants(ledger), "");
        const BookRecord& book = *FindBook(ledger, kResort);
        EXPECT_EQ(book.PostingCount, season.Postings + 1);
        EXPECT_EQ(Balance(book, Account::Cash), 10'000'000 + season.Revenue - season.Expenses);
        EXPECT_EQ(GetBalanceSheet(book).RetainedEarnings, season.Revenue - season.Expenses);

        std::vector<f64> sorted = dayMs;
        std::ranges::sort(sorted);
        const f64 median = sorted[sorted.size() / 2];
        const f64 worst = sorted.back();
        const f64 nsPerPosting = median * 1.0e6 / 85'005.0;

        // Publishing after one more posting: the views of everything above.
        ASSERT_TRUE(Posted(RecordRevenue(ledger, kResort, { 1951, 11 }, RevenueCategory::OtherRevenue, 1)));
        const auto publishStart = Clock::now();
        RunFrames(1);
        const f64 publishMs = Milliseconds(Clock::now() - publishStart);

        const std::string report = std::format("[KestrelLedgerThroughput] {} day(s) of {} guests: {} postings a day; median {:.3f} ms "
                                               "a day ({:.1f} ns a posting), worst {:.3f} ms; one simulation step with a republish "
                                               "{:.3f} ms",
                                               days, kGuestsPerDay, 85'005, median, nsPerPosting, worst, publishMs);
        std::printf("%s\n", report.c_str());
        RecordProperty("days", static_cast<int>(days));
        RecordProperty("median_ms_per_day", std::format("{:.3f}", median));
        RecordProperty("ns_per_posting", std::format("{:.1f}", nsPerPosting));
        RecordProperty("worst_ms_per_day", std::format("{:.3f}", worst));
        RecordProperty("step_with_republish_ms", std::format("{:.3f}", publishMs));
    }

    // The views republish when anything changes. A ledger twenty years old, with
    // every account active every month in two books, is the size that cost has
    // to stay small at: the months view is a window, the years view the whole game.
    TEST_F(KestrelLedgerThroughput, PublishingTwentyYearsOfBooksIsOneSimulationStep)
    {
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        const BookKey books[] = { { 1, 1 }, { 2, 1 } };
        for (const BookKey key : books)
            ASSERT_TRUE(Posted(OpenBook(ledger, key, { 1950, 1 }, 1'000'000)));
        for (i32 index = LedgerMonth{ 1950, 1 }.ToIndex(); index < LedgerMonth{ 1970, 1 }.ToIndex(); ++index)
        {
            const LedgerMonth month = LedgerMonth::FromIndex(index);
            for (const BookKey key : books)
            {
                for (sizet c = 0; c < static_cast<sizet>(RevenueCategory::Count); ++c)
                    ASSERT_TRUE(Posted(RecordRevenue(ledger, key, month, static_cast<RevenueCategory>(c), 1'000)));
                for (sizet c = 0; c < static_cast<sizet>(ExpenseCategory::Count); ++c)
                    ASSERT_TRUE(Posted(RecordExpense(ledger, key, month, static_cast<ExpenseCategory>(c), 500)));
            }
        }
        RunFrames(1);
        const u32 monthRows = m_Scene->GetGameState().Views.GetRowCount(kMonthsView);
        // Cash and every revenue and expense category are active each month.
        constexpr u32 kActiveAccounts = 1u + static_cast<u32>(RevenueCategory::Count) + static_cast<u32>(ExpenseCategory::Count);
        EXPECT_EQ(monthRows, 2u * static_cast<u32>(kMonthsViewWindow) * kActiveAccounts)
            << "two books, the latest 24 months each, cash and every category active";
        const auto years = m_Scene->GetGameState().Views.GetColumn<i32>(kMonthsView, kColumnYear);
        const auto months = m_Scene->GetGameState().Views.GetColumn<u32>(kMonthsView, kColumnMonth);
        ASSERT_EQ(years.size(), monthRows);
        EXPECT_EQ(years.front(), 1968);
        EXPECT_EQ(months.front(), 1u) << "the window starts 24 months before the latest";
        EXPECT_EQ(years.back(), 1969);
        EXPECT_EQ(months.back(), 12u);
        EXPECT_EQ(m_Scene->GetGameState().Views.GetRowCount(kYearsView), 2u * 21u * kActiveAccounts + 2u)
            << "twenty calendar years touch 21 May–April years, plus each book's opening capital account";

        ASSERT_TRUE(Posted(RecordRevenue(ledger, books[0], { 1969, 12 }, RevenueCategory::OtherRevenue, 1)));
        const auto start = Clock::now();
        RunFrames(1);
        const f64 stepMs = Milliseconds(Clock::now() - start);
        const std::string report =
            std::format("[KestrelLedgerThroughput] twenty years, two books: {} month rows; one simulation step with a republish {:.3f} ms",
                        monthRows, stepMs);
        std::printf("%s\n", report.c_str());
        RecordProperty("twenty_year_step_with_republish_ms", std::format("{:.3f}", stepMs));
    }
} // namespace Kestrel::Tests
