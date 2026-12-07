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
        EXPECT_EQ(script->GetFieldValue<i64>("SeenLoans"), 0);

        // A loan beyond 32 bits, read back after the next publish.
        ASSERT_TRUE(Posted(DrawLoan(*Find(*m_Scene), kBook, { 1951, 2 }, 5'000'000'000'000'000)));
        RunFrames(2);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenLoans"), 5'000'000'000'000'000);
        EXPECT_EQ(script->GetFieldValue<i64>("SeenCash"), cash + 5'000'000'000'000'000);
    }
#else
    TEST(KestrelLedgerScript, ACSharpScriptReadsSignedSixtyFourBitBalances)
    {
        GTEST_SKIP() << "C# scripting is not part of this build (OLO_ENABLE_CSHARP_SCRIPTING=0); the balances view itself "
                        "is checked natively by KestrelLedgerScene";
    }
#endif
} // namespace Kestrel::Tests
