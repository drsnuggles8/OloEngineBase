// The resort ledger from the C# side (issue #1844): a script reads the balances view
// through the real script runtime, as the finance screen (#1751, #1753) will. Money
// is a signed 64-bit column, so the values here are negative and beyond 32 bits on
// purpose. The script is Kestrel.LedgerSelfTest (Assets/Scripts/Source/Ledger/).
//
// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

#include "KestrelLedgerTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Ledger/KestrelLedgerComponent.h"

#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scripting/C#/ScriptEngine.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using namespace Kestrel::Ledger;

#if OLO_ENABLE_CSHARP_SCRIPTING
    class KestrelLedgerScript : public KestrelScriptTest
    {
    };

    TEST_F(KestrelLedgerScript, ACSharpScriptReadsSignedSixtyFourBitBalances)
    {
        // The book the script watches (LedgerSelfTest's Resort and Owner), overdrawn
        // past what 32 bits hold, with a loan past what 32 bits hold.
        constexpr BookKey kBook{ 7, 1 };
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kBook, { 1951, 1 }, 1'000)));
        ASSERT_TRUE(Posted(RecordExpense(ledger, kBook, { 1951, 1 }, ExpenseCategory::Wages, 3'000'000'000'000)));
        ASSERT_TRUE(Posted(OpenBook(ledger, { 8, 1 }, { 1951, 1 }, 5)));
        const BookRecord& book = *FindBook(ledger, kBook);
        const Money cash = Balance(book, Account::Cash);
        ASSERT_LT(cash, -(Money{ 1 } << 32));

        Entity watcher = m_Scene->CreateEntity("Ledger watcher");
        watcher.AddComponent<ScriptComponent>().ClassName = "Kestrel.LedgerSelfTest";
        ScriptEngine::OnCreateEntity(watcher);
        Ref<ScriptInstance> script = ScriptEngine::GetEntityScriptInstance(watcher.GetUUID());
        ASSERT_TRUE(script) << "Kestrel.LedgerSelfTest was not instantiated";
        EXPECT_EQ(script->GetFieldValue<i32>("AccountCount"), static_cast<i32>(kAccountCount))
            << "LedgerAccount in KestrelLedger.cs no longer mirrors Kestrel::Ledger::Account";

        // Step 1 publishes the views; step 2's script update reads them.
        RunFrames(2);
        EXPECT_EQ(script->GetFieldValue<i32>("SeenRows"), static_cast<i32>(2 * kAccountCount));
        EXPECT_TRUE(script->GetFieldValue<bool>("SeenBook"));
        EXPECT_EQ(script->GetFieldValue<i64>("SeenCash"), cash);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenWages"), 3'000'000'000'000);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenLoans"), 0);

        // A loan beyond 32 bits, read back after the next publish.
        ASSERT_TRUE(Posted(DrawLoan(*Find(*m_Scene), kBook, { 1951, 2 }, 5'000'000'000'000'000)));
        RunFrames(2);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenLoans"), 5'000'000'000'000'000);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenCash"), cash + 5'000'000'000'000'000);
    }

    TEST_F(KestrelLedgerScript, ACSharpScriptReadsNativePeriodSummariesAndAccountMetadataWithoutAccountingInCSharp)
    {
        constexpr BookKey kBook{ 7, 1 };
        KestrelLedgerComponent& ledger = Ensure(*m_Scene);
        ASSERT_TRUE(Posted(OpenBook(ledger, kBook, { 1950, 12 }, 2'000'000)));
        ASSERT_TRUE(Posted(DrawLoan(ledger, kBook, { 1950, 12 }, 500'000)));
        ASSERT_TRUE(Posted(Capitalize(ledger, kBook, { 1950, 12 }, 1, 1'200'000, { DepreciationMethod::StraightLine, 0, 120, 0, 0 })));
        ASSERT_TRUE(Posted(RecordRevenue(ledger, kBook, { 1951, 1 }, RevenueCategory::PassSales, 180'000)));
        ASSERT_TRUE(Posted(RecordExpense(ledger, kBook, { 1951, 1 }, ExpenseCategory::Energy, 45'000)));
        ASSERT_TRUE(Posted(PayInterest(ledger, kBook, { 1951, 1 }, 2'500)));
        ASSERT_TRUE(Posted(RepayLoan(ledger, kBook, { 1951, 1 }, 100'000)));
        ASSERT_TRUE(Posted(DepreciateThrough(ledger, { 1951, 1 })));

        const PeriodSummary fy1950 = YearSummary(ledger, kBook, 1950);
        const PeriodSummary jan1951 = MonthSummary(ledger, kBook, { 1951, 1 });

        Entity watcher = m_Scene->CreateEntity("Finance watcher");
        watcher.AddComponent<ScriptComponent>().ClassName = "Kestrel.LedgerSelfTest";
        ScriptEngine::OnCreateEntity(watcher);
        Ref<ScriptInstance> script = ScriptEngine::GetEntityScriptInstance(watcher.GetUUID());
        ASSERT_TRUE(script);

        RunFrames(2);
        EXPECT_EQ(script->GetFieldValue<i32>("SeenMetadataRows"), static_cast<i32>(kAccountCount));
        EXPECT_TRUE(script->GetFieldValue<bool>("PassSalesIsOperatingRevenue"));
        EXPECT_TRUE(script->GetFieldValue<bool>("InterestIsNonOperatingExpense"));
        EXPECT_TRUE(script->GetFieldValue<bool>("AccumulatedDepreciationIsCreditNormalAsset"));

        EXPECT_TRUE(script->GetFieldValue<bool>("SeenYearSummary"));
        EXPECT_EQ(script->GetFieldValue<u32>("SeenFinancialYearStartMonth"), ledger.FinancialYearStartMonth);
        EXPECT_EQ(script->GetFieldValue<i64>("YearRevenue"), fy1950.Revenue);
        EXPECT_EQ(script->GetFieldValue<i64>("YearOperatingExpenses"), fy1950.OperatingExpenses);
        EXPECT_EQ(script->GetFieldValue<i64>("YearOperatingProfit"), fy1950.OperatingProfit);
        EXPECT_EQ(script->GetFieldValue<i64>("YearInterest"), fy1950.Interest);
        EXPECT_EQ(script->GetFieldValue<i64>("YearDepreciation"), fy1950.Depreciation);
        EXPECT_EQ(script->GetFieldValue<i64>("YearNetProfit"), fy1950.NetProfit);
        EXPECT_EQ(script->GetFieldValue<i64>("YearNetCashFlow"), fy1950.NetCashFlow);
        EXPECT_EQ(script->GetFieldValue<i64>("YearCapex"), fy1950.Capex);
        EXPECT_EQ(script->GetFieldValue<i64>("YearLoanDrawn"), fy1950.LoanDrawn);
        EXPECT_EQ(script->GetFieldValue<i64>("YearLoanRepaid"), fy1950.LoanRepaid);

        EXPECT_TRUE(script->GetFieldValue<bool>("SeenMonthSummary"));
        EXPECT_EQ(script->GetFieldValue<i64>("MonthRevenue"), jan1951.Revenue);
        EXPECT_EQ(script->GetFieldValue<i64>("MonthNetProfit"), jan1951.NetProfit);
        EXPECT_EQ(script->GetFieldValue<i64>("MonthNetCashFlow"), jan1951.NetCashFlow);
    }
#else
    TEST(KestrelLedgerScript, ACSharpScriptReadsSignedSixtyFourBitBalances)
    {
        GTEST_SKIP() << "C# scripting is not part of this build (OLO_ENABLE_CSHARP_SCRIPTING=0); the balances view itself "
                        "is checked natively by KestrelLedgerScene";
    }
#endif

    // Structural boundary check (2026-12-09 review): C# finance readers never read
    // raw Debits/Credits columns to re-derive profit, operating profit or cash flow.
    TEST(KestrelLedgerBoundary, CSharpFinanceReadersPerformZeroAccounting)
    {
        std::ifstream input(ProjectDirectory() / "Assets/Scripts/Source/Ledger/KestrelLedger.cs");
        ASSERT_TRUE(input.is_open());
        const std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        EXPECT_EQ(source.find("\"Debits\""), std::string::npos) << "C# ledger readers must not sum raw Debits";
        EXPECT_EQ(source.find("\"Credits\""), std::string::npos) << "C# ledger readers must not sum raw Credits";
        EXPECT_NE(source.find("Kestrel.LedgerPeriods"), std::string::npos);
        EXPECT_NE(source.find("Kestrel.LedgerAccounts"), std::string::npos);
    }
} // namespace Kestrel::Tests
