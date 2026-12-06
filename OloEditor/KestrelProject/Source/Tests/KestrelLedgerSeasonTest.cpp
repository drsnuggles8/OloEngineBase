// The double-entry invariant over a seeded season of synthetic postings (issue
// #1844): every kind of money movement, in two resorts under two owners, from
// November to April, with month-end depreciation. After every batch the books
// must balance and reconcile, and at the end they must agree with a shadow model
// the test keeps on its own, so the ledger is checked against arithmetic it did
// not do itself.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <format>
#include <random>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace Kestrel::Ledger;

    namespace
    {
        // What the test expects each book to hold, kept without the ledger.
        struct Shadow
        {
            BookKey Key;
            Money Cash = 0;
            Money Loans = 0;
            Money OwnerCapital = 0;
            Money FixedAssets = 0;
            std::array<Money, static_cast<sizet>(RevenueCategory::Count)> Revenue{};
            std::array<Money, static_cast<sizet>(ExpenseCategory::Count)> Expense{};
            Money Interest = 0;
            std::vector<std::pair<u64, Money>> Assets; // id, cost; never depreciated, see below
            u64 NextAssetId = 1;
        };

        // The season's months, November 1951 to April 1952.
        constexpr std::array<LedgerMonth, 6> kSeason{ { { 1951, 11 }, { 1951, 12 }, { 1952, 1 }, { 1952, 2 }, { 1952, 3 }, { 1952, 4 } } };
        constexpr u32 kPostingsPerMonth = 4000;
        constexpr u64 kSeed = 0x4B45535452454C31ull;

        // The account each category must land on, in category order.
        constexpr std::array<Account, static_cast<sizet>(RevenueCategory::Count)> kRevenueAccounts{
            Account::PassSales,
            Account::FoodAndBeverage,
            Account::Rental,
            Account::Lodging,
            Account::SkiSchool,
            Account::Concessions,
            Account::OtherRevenue,
        };
        constexpr std::array<Account, static_cast<sizet>(ExpenseCategory::Count)> kExpenseAccounts{
            Account::Wages,
            Account::Energy,
            Account::Maintenance,
            Account::Snowmaking,
            Account::Grooming,
            Account::Marketing,
            Account::Administration,
            Account::OtherExpense,
        };

        // Uniform in [lo, hi] from the raw generator output: std:: distributions are
        // not the same across standard libraries, and this season must be.
        Money Draw(std::mt19937_64& random, Money lo, Money hi)
        {
            return lo + static_cast<Money>(random() % static_cast<u64>(hi - lo + 1));
        }

        struct SeasonResult
        {
            KestrelLedgerComponent Ledger;
            std::vector<Shadow> Shadows;
            u32 Refused = 0;
            std::string FirstBroken;
        };

        // Plays the season. Assets bought here never depreciate (policy None), so
        // the shadow's cash and fixed-asset figures stay exact; depreciation runs
        // on assets the test capitalises with a straight-line policy and checks
        // through the register instead.
        SeasonResult PlaySeason()
        {
            SeasonResult result;
            KestrelLedgerComponent& ledger = result.Ledger;
            std::mt19937_64 random(kSeed);

            for (const BookKey key : { BookKey{ 1, 1 }, BookKey{ 2, 1 }, BookKey{ 1, 2 } })
            {
                Shadow shadow;
                shadow.Key = key;
                const Money capital = Draw(random, 5'000'000, 20'000'000);
                if (OpenBook(ledger, key, kSeason.front(), capital) != PostingError::None)
                    result.FirstBroken = "OpenBook refused";
                shadow.Cash = capital;
                shadow.OwnerCapital = capital;
                result.Shadows.push_back(shadow);
            }

            // One depreciating lift per book, bought before the season.
            for (Shadow& shadow : result.Shadows)
            {
                if (Capitalize(ledger, shadow.Key, kSeason.front(), 1'000'000 + shadow.Key.Resort, 1'200'000,
                               { DepreciationMethod::StraightLine, 0, 120, 0, 0 }) != PostingError::None)
                    result.FirstBroken = "the lift purchase was refused";
                shadow.Cash -= 1'200'000;
            }

            for (const LedgerMonth month : kSeason)
            {
                for (u32 i = 0; i < kPostingsPerMonth; ++i)
                {
                    Shadow& shadow = result.Shadows[random() % result.Shadows.size()];
                    const u64 kind = random() % 100;
                    PostingError error = PostingError::None;
                    if (kind < 55)
                    {
                        const auto category = static_cast<RevenueCategory>(random() % static_cast<u64>(RevenueCategory::Count));
                        const Money amount = Draw(random, 100, 50'000);
                        error = RecordRevenue(ledger, shadow.Key, month, category, amount);
                        if (error == PostingError::None)
                        {
                            shadow.Cash += amount;
                            shadow.Revenue[static_cast<sizet>(category)] += amount;
                        }
                    }
                    else if (kind < 85)
                    {
                        const auto category = static_cast<ExpenseCategory>(random() % static_cast<u64>(ExpenseCategory::Count));
                        const Money amount = Draw(random, 100, 60'000);
                        error = RecordExpense(ledger, shadow.Key, month, category, amount);
                        if (error == PostingError::None)
                        {
                            shadow.Cash -= amount;
                            shadow.Expense[static_cast<sizet>(category)] += amount;
                        }
                    }
                    else if (kind < 88)
                    {
                        const Money amount = Draw(random, 10'000, 500'000);
                        error = DrawLoan(ledger, shadow.Key, month, amount);
                        if (error == PostingError::None)
                        {
                            shadow.Cash += amount;
                            shadow.Loans += amount;
                        }
                    }
                    else if (kind < 92)
                    {
                        // Sometimes more than is owed: that must be refused, and is
                        // counted, never applied.
                        const Money amount = Draw(random, 1'000, 300'000);
                        error = RepayLoan(ledger, shadow.Key, month, amount);
                        if (error == PostingError::None)
                        {
                            shadow.Cash -= amount;
                            shadow.Loans -= amount;
                        }
                        else if (error == PostingError::ExceedsOutstanding && amount > shadow.Loans)
                        {
                            ++result.Refused;
                            continue;
                        }
                    }
                    else if (kind < 95)
                    {
                        const Money amount = Draw(random, 100, 20'000);
                        error = PayInterest(ledger, shadow.Key, month, amount);
                        if (error == PostingError::None)
                        {
                            shadow.Cash -= amount;
                            shadow.Interest += amount;
                        }
                    }
                    else if (kind < 98)
                    {
                        const u64 id = shadow.NextAssetId++;
                        const Money cost = Draw(random, 10'000, 800'000);
                        error = Capitalize(ledger, shadow.Key, month, id, cost, { DepreciationMethod::None, 0, 0, 0, 0 });
                        if (error == PostingError::None)
                        {
                            shadow.Cash -= cost;
                            shadow.FixedAssets += cost;
                            shadow.Assets.emplace_back(id, cost);
                        }
                    }
                    else if (!shadow.Assets.empty())
                    {
                        // Refund or sell one of this season's assets for up to its cost.
                        const sizet pick = static_cast<sizet>(random() % shadow.Assets.size());
                        const auto [id, cost] = shadow.Assets[pick];
                        const Money proceeds = Draw(random, 0, cost);
                        error = RetireAsset(ledger, shadow.Key, month, id, proceeds);
                        if (error == PostingError::None)
                        {
                            shadow.Cash += proceeds;
                            shadow.FixedAssets -= cost;
                            shadow.Assets.erase(shadow.Assets.begin() + static_cast<std::ptrdiff_t>(pick));
                        }
                    }
                    if (error != PostingError::None && result.FirstBroken.empty())
                        result.FirstBroken = std::format("posting {} in {}-{} refused: {}", i, month.Year, month.Month, Describe(error));

                    if (i % 997 == 0 && result.FirstBroken.empty())
                    {
                        if (std::string broken = CheckInvariants(ledger); !broken.empty())
                            result.FirstBroken = std::format("after posting {} in {}-{}: {}", i, month.Year, month.Month, broken);
                    }
                }
                if (const PostingError error = DepreciateThrough(ledger, month); error != PostingError::None && result.FirstBroken.empty())
                    result.FirstBroken = std::format("month-end depreciation refused: {}", Describe(error));
            }
            return result;
        }
    } // namespace

    TEST(KestrelLedgerSeason, ASeededSeasonOfEveryPostingKindKeepsTheBooksBalancedAndReconciled)
    {
        const SeasonResult season = PlaySeason();
        ASSERT_EQ(season.FirstBroken, "");
        const KestrelLedgerComponent& ledger = season.Ledger;
        EXPECT_EQ(CheckInvariants(ledger), "");
        EXPECT_GT(season.Refused, 0u) << "the season should include repayments the ledger had to refuse";
        EXPECT_GT(ledger.PostingCount, static_cast<u64>(kSeason.size()) * kPostingsPerMonth * 9 / 10);

        for (const Shadow& shadow : season.Shadows)
        {
            SCOPED_TRACE(std::format("book (resort {}, owner {})", shadow.Key.Resort, shadow.Key.Owner));
            const BookRecord* book = FindBook(ledger, shadow.Key);
            ASSERT_NE(book, nullptr);

            // Every revenue and expense category, against the shadow, on the account
            // named for it (written out, not derived from ToAccount).
            for (sizet c = 0; c < kRevenueAccounts.size(); ++c)
                EXPECT_EQ(Balance(*book, kRevenueAccounts[c]), shadow.Revenue[c]) << kAccounts[static_cast<sizet>(kRevenueAccounts[c])].Name;
            for (sizet c = 0; c < kExpenseAccounts.size(); ++c)
                EXPECT_EQ(Balance(*book, kExpenseAccounts[c]), shadow.Expense[c]) << kAccounts[static_cast<sizet>(kExpenseAccounts[c])].Name;
            EXPECT_EQ(Balance(*book, Account::Interest), shadow.Interest);
            EXPECT_EQ(Balance(*book, Account::Loans), shadow.Loans);
            EXPECT_EQ(Balance(*book, Account::OwnerCapital), shadow.OwnerCapital);

            // Cash: everything above, plus what retirements brought in. The lift's
            // depreciation never touches cash.
            EXPECT_EQ(Balance(*book, Account::Cash), shadow.Cash);
            EXPECT_EQ(Balance(*book, Account::FixedAssets), shadow.FixedAssets + 1'200'000);

            // Five month ends after the lift's purchase month: 1 200 000 / 120 = 10 000 each.
            EXPECT_EQ(Balance(*book, Account::Depreciation), 5 * 10'000);
            EXPECT_EQ(Balance(*book, Account::AccumulatedDepreciation), 5 * 10'000);

            // The balance sheet balances.
            const BalanceSheet sheet = GetBalanceSheet(*book);
            EXPECT_EQ(sheet.TotalAssets, sheet.TotalLiabilities + sheet.TotalEquity);

            // The monthly summaries add up to the balances: the aggregates lose nothing.
            PeriodSummary total;
            for (const LedgerMonth month : kSeason)
            {
                const PeriodSummary m = MonthSummary(ledger, shadow.Key, month);
                total.NetProfit += m.NetProfit;
                total.NetCashFlow += m.NetCashFlow;
                total.PostingCount += m.PostingCount;
            }
            EXPECT_EQ(total.NetCashFlow, sheet.Cash);
            EXPECT_EQ(total.NetProfit, sheet.RetainedEarnings);
            EXPECT_EQ(total.PostingCount, book->PostingCount);
            EXPECT_EQ(YearSummary(ledger, shadow.Key, 1951).NetProfit + YearSummary(ledger, shadow.Key, 1952).NetProfit,
                      sheet.RetainedEarnings);
        }
    }

    // No randomness inside the ledger, no clock, no float: the same season gives
    // the same books, byte for byte.
    TEST(KestrelLedgerSeason, TheSameSeasonGivesIdenticalBooks)
    {
        const SeasonResult first = PlaySeason();
        const SeasonResult second = PlaySeason();
        ASSERT_EQ(first.FirstBroken, "");
        EXPECT_TRUE(SameBooks(first.Ledger, second.Ledger));
    }
} // namespace Kestrel::Tests
