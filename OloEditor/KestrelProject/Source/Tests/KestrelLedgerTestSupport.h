#pragma once

// Shared pieces of the resort ledger's tests (issue #1844).

#include "Kestrel/Ledger/KestrelLedger.h"

#include <gtest/gtest.h>

#include <cstring>

namespace Kestrel::Tests
{
    // EXPECT_TRUE(Posted(rule(...))): a refusal fails with the rule's reason.
    inline ::testing::AssertionResult Posted(Ledger::PostingError error)
    {
        if (error == Ledger::PostingError::None)
            return ::testing::AssertionSuccess();
        return ::testing::AssertionFailure() << "refused: " << Ledger::Describe(error);
    }

    // Whole-state equality of two ledgers. The records are plain data with no
    // padding, so equal bytes are equal books.
    inline bool SameBooks(const KestrelLedgerComponent& a, const KestrelLedgerComponent& b)
    {
        const auto sameArray = [](const auto& l, const auto& r)
        {
            if (l.Num() != r.Num())
                return false;
            for (int i = 0; i < l.Num(); ++i)
            {
                if (std::memcmp(&l[i], &r[i], sizeof(l[i])) != 0)
                    return false;
            }
            return true;
        };
        return a.PostingCount == b.PostingCount && a.FinancialYearStartMonth == b.FinancialYearStartMonth &&
               sameArray(a.Books, b.Books) && sameArray(a.Months, b.Months) &&
               sameArray(a.Assets, b.Assets);
    }
} // namespace Kestrel::Tests
