// The resort ledger's rules (issue #1844), one accounting rule per test: what each
// money movement posts, what it does to profit and what it does to cash. Run on a
// bare ledger component: the rules are plain functions of the books.
//
// OLO_TEST_LAYER: unit

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <iterator>
#include <limits>
#include <utility>
#include <string>

namespace Kestrel::Tests
{
    using namespace Kestrel::Ledger;

    namespace
    {
        constexpr BookKey kBook{ 1, 100 };
        constexpr LedgerMonth kJan1951{ 1951, 1 };
        constexpr LedgerMonth kFeb1951{ 1951, 2 };

        // A policy that never depreciates: isolates capex from depreciation.
        constexpr DepreciationPolicy kNoDepreciation{ DepreciationMethod::None, 0, 0, 0, 0 };

        class KestrelLedgerRules : public ::testing::Test
        {
          protected:
            void SetUp() override
            {
                ASSERT_TRUE(Posted(OpenBook(m_Ledger, kBook, kJan1951, 1'000'000)));
            }

            [[nodiscard]] const BookRecord& Book() const
            {
                return *FindBook(m_Ledger, kBook);
            }

            void ExpectConsistent() const
            {
                EXPECT_EQ(CheckInvariants(m_Ledger), "");
                const BalanceSheet sheet = GetBalanceSheet(Book());
                EXPECT_EQ(sheet.TotalAssets, sheet.TotalLiabilities + sheet.TotalEquity) << "assets = liabilities + equity";
            }

            KestrelLedgerComponent m_Ledger;
        };
    } // namespace

    TEST_F(KestrelLedgerRules, OpeningCapitalIsTheOwnersEquityNotRevenue)
    {
        const BalanceSheet sheet = GetBalanceSheet(Book());
        EXPECT_EQ(sheet.Cash, 1'000'000);
        EXPECT_EQ(sheet.OwnerCapital, 1'000'000);
        EXPECT_EQ(sheet.RetainedEarnings, 0);

        const PeriodSummary jan = MonthSummary(m_Ledger, kBook, kJan1951);
        EXPECT_EQ(jan.Revenue, 0);
        EXPECT_EQ(jan.NetProfit, 0);
        EXPECT_EQ(jan.OwnerContributions, 1'000'000);
        EXPECT_EQ(jan.NetCashFlow, 1'000'000);
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, LoanPrincipalIsNeitherIncomeNorExpense)
    {
        ASSERT_TRUE(Posted(DrawLoan(m_Ledger, kBook, kJan1951, 500'000)));
        const PeriodSummary jan = MonthSummary(m_Ledger, kBook, kJan1951);
        EXPECT_EQ(jan.LoanDrawn, 500'000);
        EXPECT_EQ(jan.Revenue, 0);
        EXPECT_EQ(jan.OtherIncome, 0);
        EXPECT_EQ(jan.NetProfit, 0) << "borrowing is not income";
        EXPECT_EQ(jan.NetCashFlow, 1'500'000) << "but it is cash";
        EXPECT_EQ(Balance(Book(), Account::Loans), 500'000);

        ASSERT_TRUE(Posted(RepayLoan(m_Ledger, kBook, kFeb1951, 200'000)));
        const PeriodSummary feb = MonthSummary(m_Ledger, kBook, kFeb1951);
        EXPECT_EQ(feb.LoanRepaid, 200'000);
        EXPECT_EQ(feb.OperatingExpenses, 0);
        EXPECT_EQ(feb.NetProfit, 0) << "repaying principal is not an expense";
        EXPECT_EQ(feb.NetCashFlow, -200'000);
        EXPECT_EQ(Balance(Book(), Account::Loans), 300'000);

        // More than is owed is refused, and changes nothing.
        const u64 postings = m_Ledger.PostingCount;
        EXPECT_EQ(RepayLoan(m_Ledger, kBook, kFeb1951, 300'001), PostingError::ExceedsOutstanding);
        EXPECT_EQ(m_Ledger.PostingCount, postings);
        EXPECT_EQ(Balance(Book(), Account::Loans), 300'000);
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, InterestIsAnExpense)
    {
        ASSERT_TRUE(Posted(DrawLoan(m_Ledger, kBook, kJan1951, 500'000)));
        ASSERT_TRUE(Posted(PayInterest(m_Ledger, kBook, kFeb1951, 4'000)));
        const PeriodSummary feb = MonthSummary(m_Ledger, kBook, kFeb1951);
        EXPECT_EQ(feb.Interest, 4'000);
        EXPECT_EQ(feb.NetProfit, -4'000) << "interest reduces profit";
        EXPECT_EQ(feb.OperatingProfit, 0) << "but is not an operating cost";
        EXPECT_EQ(feb.NetCashFlow, -4'000);
        EXPECT_EQ(Balance(Book(), Account::Loans), 500'000) << "interest does not repay principal";
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, CapexCreatesAnAssetAndIsNotAnOperatingCost)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 7001, 400'000, kNoDepreciation)));

        const PeriodSummary jan = MonthSummary(m_Ledger, kBook, kJan1951);
        EXPECT_EQ(jan.Capex, 400'000);
        EXPECT_EQ(jan.OperatingExpenses, 0) << "capex is not an operating cost";
        EXPECT_EQ(jan.NetProfit, 0);
        EXPECT_EQ(jan.NetCashFlow, 1'000'000 - 400'000) << "it is a cash outflow";

        const BalanceSheet sheet = GetBalanceSheet(Book());
        EXPECT_EQ(sheet.FixedAssetsAtCost, 400'000);
        EXPECT_EQ(sheet.Cash, 600'000);
        EXPECT_EQ(sheet.TotalAssets, 1'000'000) << "cash became an asset; the owner is no poorer";
        ASSERT_NE(FindAsset(m_Ledger, kBook, 7001), nullptr);

        // An asset that does not depreciate never reaches profit, however long it is held.
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1980, 12 })));
        EXPECT_EQ(YearSummary(m_Ledger, kBook, 1960).NetProfit, 0);
        EXPECT_EQ(Balance(Book(), Account::Depreciation), 0);

        // The same asset cannot be bought twice.
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kFeb1951, 7001, 1, kNoDepreciation), PostingError::DuplicateAsset);
        ExpectConsistent();
    }

    // Depreciation moves capex into expense month by month, without touching cash,
    // and charges exactly cost minus residual over the useful life.
    TEST_F(KestrelLedgerRules, StraightLineDepreciationChargesCostLessResidualEvenlyAndExactly)
    {
        // 1 000 003 over 12 months with a 10 % residual: does not divide evenly.
        const DepreciationPolicy policy{ DepreciationMethod::StraightLine, 0, 12, 1000, 0 };
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 1'000'003, policy)));
        const Money residual = 100'000; // floor(1 000 003 * 10 %)
        const Money depreciable = 1'000'003 - residual;

        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1952, 6 })));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kJan1951).Depreciation, 0) << "nothing in the month of purchase";

        Money total = 0;
        Money lowest = std::numeric_limits<Money>::max();
        Money highest = 0;
        for (i32 index = LedgerMonth{ 1951, 2 }.ToIndex(); index <= LedgerMonth{ 1952, 1 }.ToIndex(); ++index)
        {
            const PeriodSummary month = MonthSummary(m_Ledger, kBook, LedgerMonth::FromIndex(index));
            EXPECT_EQ(month.NetCashFlow, 0) << "depreciation is not cash";
            EXPECT_EQ(month.NetProfit, -month.Depreciation);
            total += month.Depreciation;
            lowest = std::min(lowest, month.Depreciation);
            highest = std::max(highest, month.Depreciation);
        }
        EXPECT_EQ(total, depreciable) << "exactly cost minus residual";
        EXPECT_LE(highest - lowest, 1) << "rounding is spread over the months";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1952, 2 }).Depreciation, 0) << "nothing after the useful life";

        const FixedAssetRecord* asset = FindAsset(m_Ledger, kBook, 1);
        ASSERT_NE(asset, nullptr);
        EXPECT_EQ(asset->Accumulated, depreciable);
        EXPECT_EQ(GetBalanceSheet(Book()).NetFixedAssets, residual);

        // Running the month end again charges nothing twice.
        const u64 postings = m_Ledger.PostingCount;
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1952, 6 })));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1951, 8 })));
        EXPECT_EQ(m_Ledger.PostingCount, postings);
        ExpectConsistent();
    }

    // An advance over several months (#1842) posts each month's charge in its own
    // month, so the monthly figures are the same as if every month end had run.
    TEST_F(KestrelLedgerRules, ACatchUpChargesEachMonthInItsOwnMonth)
    {
        const DepreciationPolicy policy{ DepreciationMethod::StraightLine, 0, 24, 0, 0 };
        KestrelLedgerComponent stepped = m_Ledger;
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 240'000, policy)));
        ASSERT_TRUE(Posted(Capitalize(stepped, kBook, kJan1951, 1, 240'000, policy)));

        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1951, 7 })));
        for (u32 month = 1; month <= 7; ++month)
            ASSERT_TRUE(Posted(DepreciateThrough(stepped, { 1951, month })));

        EXPECT_TRUE(SameBooks(m_Ledger, stepped)) << "one catch-up and six month ends must leave identical books";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1951, 4 }).Depreciation, 10'000);
    }

    TEST_F(KestrelLedgerRules, DecliningBalanceChargesARateOfBookValueAndEndsAtResidual)
    {
        // 24 % a year (2 % a month), five years, 5 % residual.
        const DepreciationPolicy policy{ DepreciationMethod::DecliningBalance, 0, 60, 500, 2400 };
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 1'000'000, policy)));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1960, 1 })));

        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).Depreciation, 20'000) << "2 % of the full cost in the first month";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1951, 3 }).Depreciation, 19'600) << "2 % of what is left in the second";
        EXPECT_LT(MonthSummary(m_Ledger, kBook, { 1953, 1 }).Depreciation, 19'600) << "charges fall with book value";

        const FixedAssetRecord* asset = FindAsset(m_Ledger, kBook, 1);
        ASSERT_NE(asset, nullptr);
        EXPECT_EQ(asset->Cost - asset->Accumulated, 50'000) << "the last month writes down to the residual exactly";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1956, 2 }).Depreciation, 0) << "nothing after the useful life";
        ExpectConsistent();
    }

    // The method is data the caller passes with the capex (EXP-07), not a rule
    // of the ledger: two assets of equal cost under two policies depreciate
    // differently, and the default is the named tunable.
    TEST_F(KestrelLedgerRules, TheDepreciationMethodIsDataAndTheDefaultIsTheNamedTunable)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 240'000)));
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 2, 240'000, { DepreciationMethod::DecliningBalance, 0, 240, 0, 1200 })));
        EXPECT_EQ(FindAsset(m_Ledger, kBook, 1)->Policy, Tunables::kDefaultDepreciation);

        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, kFeb1951)));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).Depreciation, 1'000 + 2'400)
            << "240 000 / 240 months, plus 1 % of 240 000";

        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 3, 1, { DepreciationMethod::StraightLine, 0, 0, 0, 0 }), PostingError::InvalidPolicy);
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 3, 1, { DepreciationMethod::StraightLine, 0, 12, 10001, 0 }),
                  PostingError::InvalidPolicy);
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 3, 1, { DepreciationMethod::DecliningBalance, 0, 12, 0, 0 }),
                  PostingError::InvalidPolicy);
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 3, 1, { static_cast<DepreciationMethod>(7), 0, 12, 0, 0 }),
                  PostingError::InvalidPolicy);
        // A residual above the cost is refused whatever the method: accepted, it
        // would write a save the invariant check then refuses to load.
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 3, 1'000, { DepreciationMethod::None, 0, 0, 20000, 0 }), PostingError::InvalidPolicy);
        ExpectConsistent();
    }

    // A refund (#1850's pre-opening correction), a sale and a demolition all
    // retire the asset once: a second retirement is refused, so nothing is
    // credited twice, and proceeds beyond book value are a gain, short of it a loss.
    TEST_F(KestrelLedgerRules, RetiringAnAssetCreditsItsProceedsOnceWithAGainOrALoss)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 500'000, kNoDepreciation)));
        ASSERT_TRUE(Posted(RetireAsset(m_Ledger, kBook, kJan1951, 1, 500'000)));
        EXPECT_EQ(GetBalanceSheet(Book()).Cash, 1'000'000) << "a full refund puts the money back";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kJan1951).NetProfit, 0) << "and is neither gain nor loss";
        EXPECT_EQ(FindAsset(m_Ledger, kBook, 1), nullptr);

        const u64 postings = m_Ledger.PostingCount;
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, kJan1951, 1, 500'000), PostingError::UnknownAsset) << "no duplicate credit";
        EXPECT_EQ(m_Ledger.PostingCount, postings);
        EXPECT_EQ(GetBalanceSheet(Book()).Cash, 1'000'000);

        // An 80 % refund: the rest is a loss.
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 2, 500'000, kNoDepreciation)));
        ASSERT_TRUE(Posted(RetireAsset(m_Ledger, kBook, kFeb1951, 2, 400'000)));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).LossOnDisposal, 100'000);
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).NetProfit, -100'000);

        // A sale above book value after depreciation: a gain.
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 3, 120'000, { DepreciationMethod::StraightLine, 0, 12, 0, 0 })));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1951, 7 }))); // six months: 60 000 charged
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, { 1951, 6 }, 3, 0), PostingError::InvalidMonth) << "not before a month already charged";
        ASSERT_TRUE(Posted(RetireAsset(m_Ledger, kBook, { 1951, 7 }, 3, 70'000)));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1951, 7 }).OtherIncome, 10'000);
        EXPECT_EQ(Balance(Book(), Account::FixedAssets), 0);
        EXPECT_EQ(Balance(Book(), Account::AccumulatedDepreciation), 0);
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, ARefusedRuleChangesNothing)
    {
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::PassSales, 10'000)));
        const KestrelLedgerComponent before = m_Ledger;

        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, { 1951, 13 }, RevenueCategory::PassSales, 1), PostingError::InvalidMonth);
        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, { 10000, 1 }, RevenueCategory::PassSales, 1), PostingError::InvalidMonth);
        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::PassSales, 0), PostingError::InvalidAmount);
        EXPECT_EQ(RecordExpense(m_Ledger, kBook, kJan1951, ExpenseCategory::Wages, -5), PostingError::InvalidAmount);
        EXPECT_EQ(RecordRevenue(m_Ledger, { 9, 9 }, kJan1951, RevenueCategory::PassSales, 1), PostingError::UnknownBook);
        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::Count, 1), PostingError::InvalidCategory);
        EXPECT_EQ(RecordExpense(m_Ledger, kBook, kJan1951, static_cast<ExpenseCategory>(200), 1), PostingError::InvalidCategory);
        EXPECT_EQ(OpenBook(m_Ledger, kBook, kJan1951, 0), PostingError::BookExists);
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, kJan1951, 42, 0), PostingError::UnknownAsset);

        // Overflow: the second sale would carry the revenue balance past the range of Money.
        const Money huge = std::numeric_limits<Money>::max() - 1'000'000;
        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::Lodging, huge), PostingError::Overflow)
            << "cash already holds 1 010 000, so it cannot take this much more";

        EXPECT_TRUE(SameBooks(m_Ledger, before)) << "a refused rule must leave the books exactly as they were";
        ExpectConsistent();
    }

    // A retirement charges the asset's months up to and including the retirement
    // month that the month end has not reached yet, so the books do not depend on
    // whether the month end ran first.
    TEST_F(KestrelLedgerRules, RetiringBeforeTheMonthEndChargesTheMissedMonthsFirst)
    {
        // A 120 asset over 12 months, bought January 1951: charged February 1951 to
        // January 1952, 10 a month. Retired in January 1952 after month ends that
        // reached November, December and January.
        const DepreciationPolicy policy{ DepreciationMethod::StraightLine, 0, 12, 0, 0 };
        KestrelLedgerComponent december = m_Ledger;
        KestrelLedgerComponent january = m_Ledger;
        for (KestrelLedgerComponent* ledger : { &m_Ledger, &december, &january })
            ASSERT_TRUE(Posted(Capitalize(*ledger, kBook, kJan1951, 1, 120, policy)));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1951, 11 })));
        ASSERT_TRUE(Posted(DepreciateThrough(december, { 1951, 12 })));
        ASSERT_TRUE(Posted(DepreciateThrough(january, { 1952, 1 })));
        for (KestrelLedgerComponent* ledger : { &m_Ledger, &december, &january })
            ASSERT_TRUE(Posted(RetireAsset(*ledger, kBook, { 1952, 1 }, 1, 0)));

        EXPECT_TRUE(SameBooks(m_Ledger, december)) << "a retirement after the November month end differs from one after December's";
        EXPECT_TRUE(SameBooks(m_Ledger, january)) << "a retirement after the November month end differs from one after January's";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1951, 12 }).Depreciation, 10) << "December is charged before the asset leaves";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1952, 1 }).Depreciation, 10) << "the month of retirement carries its charge";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1952, 1 }).LossOnDisposal, 0) << "fully depreciated, nothing is left to lose";
        ExpectConsistent();
    }

    // Months that can carry no charge do not block an earlier retirement: land,
    // and an asset past its useful life.
    TEST_F(KestrelLedgerRules, MonthsWithoutAChargeDoNotBlockARetirement)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 50'000, kNoDepreciation)));
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 2, 2'000, { DepreciationMethod::StraightLine, 0, 2, 0, 0 })));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1951, 6 })));
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, { 1950, 12 }, 1, 0), PostingError::InvalidMonth) << "not before the purchase";
        EXPECT_TRUE(Posted(RetireAsset(m_Ledger, kBook, { 1951, 3 }, 1, 50'000))) << "land carries no charge in April to June";
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, kFeb1951, 2, 0), PostingError::InvalidMonth) << "March carries the asset's last charge";
        EXPECT_TRUE(Posted(RetireAsset(m_Ledger, kBook, { 1951, 4 }, 2, 0))) << "April to June are past its two-month life";
        ExpectConsistent();
    }

    // An undepreciated asset is never charged, whatever useful life its policy
    // also carries, and its books still pass the load check.
    TEST_F(KestrelLedgerRules, AnUndepreciatedAssetWithAUsefulLifeIsNeverCharged)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 12'000, { DepreciationMethod::None, 0, 12, 0, 0 })));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, { 1953, 1 })));
        EXPECT_EQ(FindAsset(m_Ledger, kBook, 1)->Accumulated, 0);
        EXPECT_EQ(Balance(Book(), Account::Depreciation), 0);
        ExpectConsistent();
    }

    // A disposal whose proceeds and accumulated depreciation together exceed the
    // range of Money still balances, and posts.
    TEST_F(KestrelLedgerRules, ADisposalOfHugeAmountsPosts)
    {
        constexpr Money kCost = 6'000'000'000'000'000'000;
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, kCost, { DepreciationMethod::StraightLine, 0, 1, 0, 0 })));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, kFeb1951)));
        ASSERT_EQ(FindAsset(m_Ledger, kBook, 1)->Accumulated, kCost);
        ASSERT_TRUE(Posted(RetireAsset(m_Ledger, kBook, kFeb1951, 1, 5'000'000'000'000'000'000)));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).OtherIncome, 5'000'000'000'000'000'000);
        ExpectConsistent();
    }

    // Each category posts to the account named for it, written out here rather
    // than derived from ToAccount, so a swap in the mapping or the chart fails.
    TEST_F(KestrelLedgerRules, EveryCategoryPostsToTheAccountNamedForIt)
    {
        const std::pair<RevenueCategory, Account> revenue[] = {
            { RevenueCategory::PassSales, Account::PassSales },
            { RevenueCategory::FoodAndBeverage, Account::FoodAndBeverage },
            { RevenueCategory::Rental, Account::Rental },
            { RevenueCategory::Lodging, Account::Lodging },
            { RevenueCategory::SkiSchool, Account::SkiSchool },
            { RevenueCategory::Concessions, Account::Concessions },
            { RevenueCategory::OtherRevenue, Account::OtherRevenue },
        };
        const std::pair<ExpenseCategory, Account> expense[] = {
            { ExpenseCategory::Wages, Account::Wages },
            { ExpenseCategory::Energy, Account::Energy },
            { ExpenseCategory::Maintenance, Account::Maintenance },
            { ExpenseCategory::Snowmaking, Account::Snowmaking },
            { ExpenseCategory::Grooming, Account::Grooming },
            { ExpenseCategory::Marketing, Account::Marketing },
            { ExpenseCategory::Administration, Account::Administration },
            { ExpenseCategory::Research, Account::Research },
            { ExpenseCategory::OtherExpense, Account::OtherExpense },
        };
        static_assert(std::size(revenue) == static_cast<sizet>(RevenueCategory::Count));
        static_assert(std::size(expense) == static_cast<sizet>(ExpenseCategory::Count));
        Money amount = 101;
        for (const auto& [category, account] : revenue)
        {
            ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kJan1951, category, amount)));
            EXPECT_EQ(Balance(Book(), account), amount) << kAccounts[static_cast<sizet>(account)].Name;
            ++amount;
        }
        for (const auto& [category, account] : expense)
        {
            ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kJan1951, category, amount)));
            EXPECT_EQ(Balance(Book(), account), amount) << kAccounts[static_cast<sizet>(account)].Name;
            ++amount;
        }
        ExpectConsistent();
    }

    // Depreciation over many assets is one rule: when one month's charge is refused,
    // the charges already made in the same call are undone too.
    TEST_F(KestrelLedgerRules, ARefusedDepreciationRunChangesNothing)
    {
        constexpr Money kHalf = 5'000'000'000'000'000'000;
        const DepreciationPolicy oneMonth{ DepreciationMethod::StraightLine, 0, 1, 0, 0 };
        // A huge asset written off in February and retired: its charge stays in the
        // Depreciation balance.
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, kHalf, oneMonth)));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, kFeb1951)));
        ASSERT_TRUE(Posted(RetireAsset(m_Ledger, kBook, kFeb1951, 1, 0)));
        ASSERT_TRUE(Posted(ContributeCapital(m_Ledger, kBook, kFeb1951, kHalf)));
        // A small asset charged first, then a second huge one whose charge cannot fit.
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kFeb1951, 2, 12'000, { DepreciationMethod::StraightLine, 0, 12, 0, 0 })));
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kFeb1951, 3, kHalf, oneMonth)));
        const KestrelLedgerComponent before = m_Ledger;

        EXPECT_EQ(CloseThrough(m_Ledger, { 1951, 3 }), PostingError::Overflow);
        EXPECT_TRUE(SameBooks(m_Ledger, before)) << "asset 2's March charge must be undone with the refused run";
        EXPECT_EQ(FindAsset(m_Ledger, kBook, 2)->DepreciatedThrough, before.Assets[0].DepreciatedThrough);
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, ClosedMonthsRefusePostingsAndOpeningWhileTheNextMonthStaysWritable)
    {
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 12'000, Tunables::kDefaultDepreciation, AssetService::AwaitingOpening)));
        ASSERT_TRUE(Posted(CloseThrough(m_Ledger, kJan1951)));
        const auto closed = m_Ledger;
        EXPECT_EQ(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::PassSales, 1), PostingError::ClosedMonth);
        EXPECT_EQ(Capitalize(m_Ledger, kBook, kJan1951, 2, 1), PostingError::ClosedMonth);
        EXPECT_EQ(RetireAsset(m_Ledger, kBook, kJan1951, 1, 0), PostingError::ClosedMonth);
        EXPECT_EQ(ReverseCapitalization(m_Ledger, kBook, kJan1951, 1, 12'000), PostingError::ClosedMonth);
        EXPECT_EQ(PlaceInService(m_Ledger, kBook, kJan1951, 1), PostingError::ClosedMonth);
        EXPECT_TRUE(Posted(CloseThrough(m_Ledger, kJan1951)));
        EXPECT_TRUE(SameBooks(m_Ledger, closed));

        EXPECT_TRUE(Posted(PlaceInService(m_Ledger, kBook, kFeb1951, 1)));
        EXPECT_EQ(ReverseCapitalization(m_Ledger, kBook, kFeb1951, 1, 12'000), PostingError::AssetInService);
        EXPECT_TRUE(Posted(CloseThrough(m_Ledger, kFeb1951)));
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kJan1951).Depreciation, 0);
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, kFeb1951).Depreciation, 50);
        EXPECT_EQ(Book().ClosedThrough, kFeb1951.ToIndex());
        ExpectConsistent();
    }

    TEST_F(KestrelLedgerRules, AFinancialYearStartsInMayAndKeepsTheSkiSeasonTogether)
    {
        constexpr LedgerMonth december{ 1950, 12 };
        constexpr LedgerMonth april{ 1951, 4 };
        constexpr LedgerMonth may{ 1951, 5 };
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, december, RevenueCategory::PassSales, 100)));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::PassSales, 200)));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, april, RevenueCategory::PassSales, 300)));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, may, RevenueCategory::PassSales, 400)));
        EXPECT_EQ(YearSummary(m_Ledger, kBook, 1950).Revenue, 600);
        EXPECT_EQ(YearSummary(m_Ledger, kBook, 1951).Revenue, 400);
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, april).Revenue, 300);
        EXPECT_FALSE(SetFinancialYearStartMonth(m_Ledger, 1));
        ExpectConsistent();
    }

    // The ledger's range is symmetric, so every balance can be shown in its natural
    // sign: a posting that would leave a balance at the one value that cannot be
    // negated is refused.
    TEST_F(KestrelLedgerRules, NoBalanceCanReachTheValueThatCannotBeNegated)
    {
        constexpr Money kMax = std::numeric_limits<Money>::max();
        ASSERT_TRUE(Posted(ContributeCapital(m_Ledger, kBook, kJan1951, kMax - 1'000'000)));
        ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kJan1951, ExpenseCategory::Wages, kMax)));
        EXPECT_EQ(Balance(Book(), Account::OwnerCapital), kMax);
        EXPECT_EQ(ContributeCapital(m_Ledger, kBook, kJan1951, 1), PostingError::Overflow);
        EXPECT_EQ(Balance(Book(), Account::OwnerCapital), kMax);
        ExpectConsistent();
        EXPECT_FALSE(GetBalanceSheet(Book()).Saturated) << "every total here fits";

        // Two months whose revenue each fills the range cannot be summed into one
        // year exactly: the year summary clamps and says so; each month does not.
        EXPECT_FALSE(YearSummary(m_Ledger, kBook, 1950).Saturated);
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kFeb1951, RevenueCategory::PassSales, kMax)));
        ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kFeb1951, ExpenseCategory::Energy, kMax)));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, { 1951, 3 }, RevenueCategory::Lodging, kMax)));
        EXPECT_FALSE(MonthSummary(m_Ledger, kBook, { 1951, 3 }).Saturated);
        const PeriodSummary year = YearSummary(m_Ledger, kBook, 1950);
        EXPECT_TRUE(year.Saturated) << "two revenues of the full range cannot add up exactly";
        EXPECT_EQ(year.Revenue, kMax);
    }

    // The finance screen's data, against figures worked out by hand.
    TEST_F(KestrelLedgerRules, MonthlyAndYearlyAggregatesMatchAConstructedPostingSet)
    {
        // January: opening capital 1 000 000 (SetUp), a loan, a building, a month of trade.
        ASSERT_TRUE(Posted(DrawLoan(m_Ledger, kBook, kJan1951, 200'000)));
        ASSERT_TRUE(Posted(Capitalize(m_Ledger, kBook, kJan1951, 1, 360'000, { DepreciationMethod::StraightLine, 0, 120, 0, 0 })));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::PassSales, 300'000)));
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kJan1951, RevenueCategory::FoodAndBeverage, 50'000)));
        ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kJan1951, ExpenseCategory::Wages, 120'000)));
        ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kJan1951, ExpenseCategory::Energy, 30'000)));
        // February: trade, interest, a repayment, the first depreciation.
        ASSERT_TRUE(Posted(RecordRevenue(m_Ledger, kBook, kFeb1951, RevenueCategory::PassSales, 250'000)));
        ASSERT_TRUE(Posted(RecordExpense(m_Ledger, kBook, kFeb1951, ExpenseCategory::Wages, 120'000)));
        ASSERT_TRUE(Posted(PayInterest(m_Ledger, kBook, kFeb1951, 2'000)));
        ASSERT_TRUE(Posted(RepayLoan(m_Ledger, kBook, kFeb1951, 50'000)));
        ASSERT_TRUE(Posted(DepreciateThrough(m_Ledger, kFeb1951))); // 360 000 / 120 = 3 000

        const PeriodSummary jan = MonthSummary(m_Ledger, kBook, kJan1951);
        EXPECT_EQ(jan.PostingCount, 7u);
        EXPECT_EQ(jan.Flow(Account::PassSales), 300'000);
        EXPECT_EQ(jan.Flow(Account::FoodAndBeverage), 50'000);
        EXPECT_EQ(jan.Revenue, 350'000);
        EXPECT_EQ(jan.OperatingExpenses, 150'000);
        EXPECT_EQ(jan.OperatingProfit, 200'000);
        EXPECT_EQ(jan.NetProfit, 200'000);
        EXPECT_EQ(jan.Capex, 360'000);
        EXPECT_EQ(jan.LoanDrawn, 200'000);
        EXPECT_EQ(jan.OwnerContributions, 1'000'000);
        EXPECT_EQ(jan.CashIn, 1'000'000 + 200'000 + 350'000);
        EXPECT_EQ(jan.CashOut, 360'000 + 150'000);
        EXPECT_EQ(jan.NetCashFlow, 1'040'000);

        const PeriodSummary feb = MonthSummary(m_Ledger, kBook, kFeb1951);
        EXPECT_EQ(feb.PostingCount, 5u);
        EXPECT_EQ(feb.Revenue, 250'000);
        EXPECT_EQ(feb.OperatingExpenses, 120'000);
        EXPECT_EQ(feb.OperatingProfit, 130'000);
        EXPECT_EQ(feb.Interest, 2'000);
        EXPECT_EQ(feb.Depreciation, 3'000);
        EXPECT_EQ(feb.NetProfit, 125'000);
        EXPECT_EQ(feb.LoanRepaid, 50'000);
        EXPECT_EQ(feb.NetCashFlow, 250'000 - 120'000 - 2'000 - 50'000) << "profit 125 000, cash 78 000: depreciation and principal";

        const PeriodSummary year = YearSummary(m_Ledger, kBook, 1950);
        EXPECT_EQ(year.PostingCount, 12u);
        EXPECT_EQ(year.Revenue, 600'000);
        EXPECT_EQ(year.OperatingExpenses, 270'000);
        EXPECT_EQ(year.NetProfit, 325'000);
        EXPECT_EQ(year.NetCashFlow, jan.NetCashFlow + feb.NetCashFlow);
        for (sizet a = 0; a < kAccountCount; ++a)
        {
            EXPECT_EQ(year.Debits[a], jan.Debits[a] + feb.Debits[a]) << kAccounts[a].Name;
            EXPECT_EQ(year.Credits[a], jan.Credits[a] + feb.Credits[a]) << kAccounts[a].Name;
        }

        const BalanceSheet sheet = GetBalanceSheet(Book());
        EXPECT_EQ(sheet.Cash, jan.NetCashFlow + feb.NetCashFlow);
        EXPECT_EQ(sheet.RetainedEarnings, year.NetProfit);
        EXPECT_EQ(sheet.Loans, 150'000);
        EXPECT_EQ(sheet.NetFixedAssets, 357'000);

        EXPECT_EQ(YearSummary(m_Ledger, kBook, 1952).PostingCount, 0u) << "a year with no postings is empty";
        EXPECT_EQ(MonthSummary(m_Ledger, kBook, { 1951, 3 }).NetProfit, 0);
        EXPECT_EQ(MonthSummary(m_Ledger, { 2, 2 }, kJan1951).PostingCount, 0u) << "an unknown book is empty";
        ExpectConsistent();
    }

    // Books are keyed by resort AND owner: one owner's two resorts, and one resort
    // under two owners, are four separate books that never share a balance.
    TEST(KestrelLedgerKeys, BooksAreKeyedByResortAndOwner)
    {
        KestrelLedgerComponent ledger;
        const BookKey aliceValley{ 10, 1 };
        const BookKey aliceGlacier{ 20, 1 };
        const BookKey bobValley{ 10, 2 };
        const BookKey bobGlacier{ 20, 2 };
        // Opened out of key order: the ledger keeps them sorted.
        for (const BookKey key : { bobGlacier, aliceValley, bobValley, aliceGlacier })
            ASSERT_TRUE(Posted(OpenBook(ledger, key, kJan1951, 100'000)));
        ASSERT_EQ(ledger.Books.Num(), 4);
        EXPECT_EQ(ledger.Books[0].Key, aliceValley);
        EXPECT_EQ(ledger.Books[1].Key, bobValley);
        EXPECT_EQ(ledger.Books[2].Key, aliceGlacier);
        EXPECT_EQ(ledger.Books[3].Key, bobGlacier);

        ASSERT_TRUE(Posted(RecordRevenue(ledger, aliceValley, kJan1951, RevenueCategory::PassSales, 1'000)));
        ASSERT_TRUE(Posted(RecordExpense(ledger, bobValley, kJan1951, ExpenseCategory::Wages, 2'000)));
        ASSERT_TRUE(Posted(DrawLoan(ledger, aliceGlacier, kJan1951, 3'000)));
        ASSERT_TRUE(Posted(Capitalize(ledger, bobGlacier, kJan1951, 1, 4'000)));
        // The same asset id in another book is another asset.
        ASSERT_TRUE(Posted(Capitalize(ledger, aliceValley, kJan1951, 1, 5'000)));

        EXPECT_EQ(Balance(*FindBook(ledger, aliceValley), Account::Cash), 100'000 + 1'000 - 5'000);
        EXPECT_EQ(Balance(*FindBook(ledger, bobValley), Account::Cash), 100'000 - 2'000);
        EXPECT_EQ(Balance(*FindBook(ledger, aliceGlacier), Account::Cash), 100'000 + 3'000);
        EXPECT_EQ(Balance(*FindBook(ledger, bobGlacier), Account::Cash), 100'000 - 4'000);
        EXPECT_EQ(MonthSummary(ledger, aliceValley, kJan1951).Revenue, 1'000);
        EXPECT_EQ(MonthSummary(ledger, bobValley, kJan1951).Revenue, 0);
        EXPECT_EQ(Balance(*FindBook(ledger, aliceGlacier), Account::Loans), 3'000);
        EXPECT_EQ(Balance(*FindBook(ledger, bobGlacier), Account::Loans), 0);
        EXPECT_EQ(FindAsset(ledger, bobGlacier, 1)->Cost, 4'000);
        EXPECT_EQ(FindAsset(ledger, aliceValley, 1)->Cost, 5'000);
        EXPECT_EQ(CheckInvariants(ledger), "");
    }

    // The checker is only evidence if it catches a broken book.
    TEST(KestrelLedgerKeys, TheInvariantCheckCatchesABookThatDoesNotBalance)
    {
        KestrelLedgerComponent ledger;
        ASSERT_TRUE(Posted(OpenBook(ledger, kBook, kJan1951, 100'000)));
        ASSERT_EQ(CheckInvariants(ledger), "");

        KestrelLedgerComponent unbalanced = ledger;
        unbalanced.Books[0].Balances[static_cast<sizet>(Account::Cash)] += 1;
        EXPECT_NE(CheckInvariants(unbalanced).find("do not sum to zero"), std::string::npos) << CheckInvariants(unbalanced);

        KestrelLedgerComponent drifted = ledger;
        drifted.Months[0].Debits[static_cast<sizet>(Account::Cash)] += 1;
        drifted.Months[0].Credits[static_cast<sizet>(Account::OwnerCapital)] += 1;
        EXPECT_NE(CheckInvariants(drifted).find("monthly totals"), std::string::npos) << CheckInvariants(drifted);

        KestrelLedgerComponent outOfRange = ledger;
        outOfRange.Books[0].Balances[static_cast<sizet>(Account::Cash)] = std::numeric_limits<Money>::min();
        outOfRange.Books[0].Balances[static_cast<sizet>(Account::OwnerCapital)] = 0;
        EXPECT_NE(CheckInvariants(outOfRange), "") << "a balance that cannot be negated must be refused";

        KestrelLedgerComponent farFuture = ledger;
        ASSERT_TRUE(Posted(Capitalize(farFuture, kBook, kJan1951, 1, 1'000)));
        farFuture.Assets[0].DepreciatedThrough = std::numeric_limits<i32>::max();
        EXPECT_NE(CheckInvariants(farFuture).find("inconsistent months"), std::string::npos) << CheckInvariants(farFuture);

        // A month whose debits and credits differ, though the book's lifetime
        // balances still reconcile: one cash debit moved between months.
        KestrelLedgerComponent shifted = ledger;
        ASSERT_TRUE(Posted(ContributeCapital(shifted, kBook, kFeb1951, 20)));
        shifted.Months[0].Debits[static_cast<sizet>(Account::Cash)] += 1;
        shifted.Months[1].Debits[static_cast<sizet>(Account::Cash)] -= 1;
        EXPECT_NE(CheckInvariants(shifted).find("does not balance"), std::string::npos) << CheckInvariants(shifted);

        // A month record no posting made.
        KestrelLedgerComponent empty = ledger;
        MonthRecord phantom;
        phantom.Key = kBook;
        phantom.MonthIndex = LedgerMonth{ 1953, 1 }.ToIndex();
        empty.Months.Add(phantom);
        EXPECT_NE(CheckInvariants(empty).find("holds no posting"), std::string::npos) << CheckInvariants(empty);

        // Totals whose sums wrap a u64 to the stored balances: three balanced months
        // of contributions totalling 2^64, against balances of zero.
        KestrelLedgerComponent wrapped;
        wrapped.Books.Add(BookRecord{ kBook, 3, {} });
        constexpr Money kMax = std::numeric_limits<Money>::max();
        for (const auto& [index, amount] : { std::pair{ 0, kMax }, std::pair{ 1, kMax }, std::pair{ 2, Money{ 2 } } })
        {
            MonthRecord month;
            month.Key = kBook;
            month.MonthIndex = LedgerMonth{ 1951, 1 }.ToIndex() + index;
            month.PostingCount = 1;
            month.Debits[static_cast<sizet>(Account::Cash)] = amount;
            month.Credits[static_cast<sizet>(Account::OwnerCapital)] = amount;
            wrapped.Months.Add(month);
        }
        wrapped.PostingCount = 3;
        EXPECT_NE(CheckInvariants(wrapped).find("monthly totals"), std::string::npos) << CheckInvariants(wrapped);

        // A cursor moved past months its schedule never charged.
        KestrelLedgerComponent skipped = ledger;
        ASSERT_TRUE(Posted(Capitalize(skipped, kBook, kJan1951, 1, 1'000, { DepreciationMethod::StraightLine, 0, 1, 0, 0 })));
        skipped.Assets[0].DepreciatedThrough = LedgerMonth{ 1951, 2 }.ToIndex();
        EXPECT_NE(CheckInvariants(skipped).find("schedule"), std::string::npos) << CheckInvariants(skipped);

        KestrelLedgerComponent orphanAsset = ledger;
        ASSERT_TRUE(Posted(Capitalize(orphanAsset, kBook, kJan1951, 1, 1'000)));
        orphanAsset.Assets[0].Cost = 999;
        EXPECT_NE(CheckInvariants(orphanAsset).find("FixedAssets"), std::string::npos) << CheckInvariants(orphanAsset);
    }
} // namespace Kestrel::Tests
