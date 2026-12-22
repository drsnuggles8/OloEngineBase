#pragma once

// The vocabulary of KESTREL's resort ledger (issue #1844): money, the chart of
// accounts, the book key, the month a posting lands in, and the depreciation
// policy a fixed asset carries. The ledger's state and its rules are in
// KestrelLedgerComponent.h and KestrelLedger.h; the account model and sign
// conventions are written up in OloEditor/KestrelProject/docs/gameplay/ledger.md.

#include "OloEngine/Core/Base.h"

#include <array>
#include <compare>
#include <limits>
#include <string_view>
#include <type_traits>

namespace Kestrel::Ledger
{
    // An amount of the one game currency (E-13), in minor units (hundredths). An
    // integer, so a posting's lines sum to exactly zero and a season of postings
    // reconciles to the unit on every platform: no float ever holds money.
    using Money = i64;
    inline constexpr Money kMinorUnitsPerWhole = 100;

    [[nodiscard]] constexpr Money ToMinorUnits(u32 whole) noexcept
    {
        return static_cast<Money>(whole) * kMinorUnitsPerWhole;
    }

    // ── The chart of accounts ───────────────────────────────────────────────────
    //
    // A DEFAULT under EXP-07 (the accounting convention is open), not a decision:
    // the categories are what the slice's systems post (#1743, #1750, #1751,
    // #1738, #1859) and what the finance screen (#1751, #1753) needs to say where
    // money went. Any change to the chart, an added account included, changes the
    // save format (bump kSaveFormatVersion in KestrelLedger.cpp). A new revenue
    // or expense account goes inside its block, so ToAccount keeps mapping the
    // category enums onto contiguous accounts.

    enum class AccountClass : u8
    {
        Asset,
        Liability,
        Equity,
        Revenue,
        Expense,
    };

    enum class Account : u8
    {
        // Assets.
        Cash,
        FixedAssets,             // gross cost of everything capitalised and not yet retired
        AccumulatedDepreciation, // contra-asset: depreciation charged against FixedAssets

        // Liabilities.
        Loans, // outstanding loan principal

        // Equity.
        OwnerCapital, // what the owner put in (the opening capital, later contributions)

        // Operating revenue, one account per category.
        PassSales,
        FoodAndBeverage,
        Rental,
        Lodging,
        SkiSchool,
        Concessions, // rent or fees from third-party businesses (E-02), never their turnover
        OtherRevenue,

        // Other income: posted only by RetireAsset.
        GainOnDisposal,

        // Operating expense, one account per category.
        Wages,
        Energy,
        Maintenance,
        Snowmaking,
        Grooming,
        Marketing,
        Administration,
        Research, // technology research (#1752)
        OtherExpense,

        // Non-operating expense: posted only by the rule that owns each.
        Interest,       // PayInterest
        Depreciation,   // DepreciateThrough
        LossOnDisposal, // RetireAsset

        Count,
    };
    inline constexpr sizet kAccountCount = static_cast<sizet>(Account::Count);

    struct AccountInfo
    {
        Account Id;
        // Stable spelling for logs, docs and (later) the finance screen's labels.
        std::string_view Name;
        AccountClass Class;
        // The side that increases it. True for assets and expenses, false for
        // liabilities, equity and revenue, and false for the contra-asset
        // AccumulatedDepreciation.
        bool DebitNormal;
        // Operating revenue or operating expense: what Revenue and
        // OperatingExpenses in a period summary add up.
        bool Operating;
    };

    inline constexpr std::array<AccountInfo, kAccountCount> kAccounts = { {
        { Account::Cash, "Cash", AccountClass::Asset, true, false },
        { Account::FixedAssets, "FixedAssets", AccountClass::Asset, true, false },
        { Account::AccumulatedDepreciation, "AccumulatedDepreciation", AccountClass::Asset, false, false },
        { Account::Loans, "Loans", AccountClass::Liability, false, false },
        { Account::OwnerCapital, "OwnerCapital", AccountClass::Equity, false, false },
        { Account::PassSales, "PassSales", AccountClass::Revenue, false, true },
        { Account::FoodAndBeverage, "FoodAndBeverage", AccountClass::Revenue, false, true },
        { Account::Rental, "Rental", AccountClass::Revenue, false, true },
        { Account::Lodging, "Lodging", AccountClass::Revenue, false, true },
        { Account::SkiSchool, "SkiSchool", AccountClass::Revenue, false, true },
        { Account::Concessions, "Concessions", AccountClass::Revenue, false, true },
        { Account::OtherRevenue, "OtherRevenue", AccountClass::Revenue, false, true },
        { Account::GainOnDisposal, "GainOnDisposal", AccountClass::Revenue, false, false },
        { Account::Wages, "Wages", AccountClass::Expense, true, true },
        { Account::Energy, "Energy", AccountClass::Expense, true, true },
        { Account::Maintenance, "Maintenance", AccountClass::Expense, true, true },
        { Account::Snowmaking, "Snowmaking", AccountClass::Expense, true, true },
        { Account::Grooming, "Grooming", AccountClass::Expense, true, true },
        { Account::Marketing, "Marketing", AccountClass::Expense, true, true },
        { Account::Administration, "Administration", AccountClass::Expense, true, true },
        { Account::Research, "Research", AccountClass::Expense, true, true },
        { Account::OtherExpense, "OtherExpense", AccountClass::Expense, true, true },
        { Account::Interest, "Interest", AccountClass::Expense, true, false },
        { Account::Depreciation, "Depreciation", AccountClass::Expense, true, false },
        { Account::LossOnDisposal, "LossOnDisposal", AccountClass::Expense, true, false },
    } };

    [[nodiscard]] constexpr const AccountInfo& GetAccountInfo(Account account)
    {
        return kAccounts[static_cast<sizet>(account)];
    }

    [[nodiscard]] constexpr bool TableIsInEnumOrder()
    {
        for (sizet i = 0; i < kAccountCount; ++i)
        {
            if (static_cast<sizet>(kAccounts[i].Id) != i)
                return false;
        }
        return true;
    }
    static_assert(TableIsInEnumOrder(), "kAccounts lists every Account once, in enum order");

    // What a simulation rule may record as operating revenue or expense. Separate
    // enums so a caller cannot record interest, depreciation or a disposal as an
    // ordinary expense: each of those has its own rule.
    enum class RevenueCategory : u8
    {
        PassSales,
        FoodAndBeverage,
        Rental,
        Lodging,
        SkiSchool,
        Concessions,
        OtherRevenue,
        Count,
    };

    enum class ExpenseCategory : u8
    {
        Wages,
        Energy,
        Maintenance,
        Snowmaking,
        Grooming,
        Marketing,
        Administration,
        Research,
        OtherExpense,
        Count,
    };

    [[nodiscard]] constexpr Account ToAccount(RevenueCategory category)
    {
        return static_cast<Account>(static_cast<u8>(Account::PassSales) + static_cast<u8>(category));
    }

    [[nodiscard]] constexpr Account ToAccount(ExpenseCategory category)
    {
        return static_cast<Account>(static_cast<u8>(Account::Wages) + static_cast<u8>(category));
    }

    static_assert(ToAccount(RevenueCategory::OtherRevenue) == Account::OtherRevenue, "revenue categories map onto their accounts");
    static_assert(ToAccount(ExpenseCategory::OtherExpense) == Account::OtherExpense, "expense categories map onto their accounts");

    // Adds without leaving Money's range: a summary at its end stays there.
    [[nodiscard]] constexpr Money ClampedAdd(Money a, Money b) noexcept
    {
        constexpr Money kMax = std::numeric_limits<Money>::max();
        constexpr Money kMin = std::numeric_limits<Money>::min();
        if (b > 0 && a > kMax - b)
            return kMax;
        if (b < 0 && a < kMin - b)
            return kMin;
        return a + b;
    }
    [[nodiscard]] constexpr Money ClampedSubtract(Money a, Money b) noexcept
    {
        // Not ClampedAdd(a, -b): the least Money has no negation.
        constexpr Money kMax = std::numeric_limits<Money>::max();
        constexpr Money kMin = std::numeric_limits<Money>::min();
        if (b > 0 && a < kMin + b)
            return kMin;
        if (b < 0 && a > kMax + b)
            return kMax;
        return a - b;
    }
    static_assert(ClampedSubtract(-1, std::numeric_limits<Money>::min()) == std::numeric_limits<Money>::max());
    static_assert(ClampedSubtract(std::numeric_limits<Money>::min(), std::numeric_limits<Money>::min()) == 0);

    // Operating revenue and expense as a player reads them: the one grouping of the
    // operating accounts that the finance views, the business day log (#1866) and
    // its audit share. Costs are positive.
    struct OperatingLines
    {
        Money Passes = 0;
        Money Food = 0;
        Money OtherIncome = 0; // every other operating revenue
        Money Wages = 0;
        Money Lifts = 0;      // energy and maintenance
        Money Snow = 0;       // snowmaking and grooming
        Money OtherCosts = 0; // research, test runs, demolition fees and the rest

        [[nodiscard]] constexpr Money Income() const noexcept
        {
            return ClampedAdd(ClampedAdd(Passes, Food), OtherIncome);
        }
        [[nodiscard]] constexpr Money Costs() const noexcept
        {
            return ClampedAdd(ClampedAdd(Wages, Lifts), ClampedAdd(Snow, OtherCosts));
        }
        [[nodiscard]] constexpr Money Result() const noexcept
        {
            return ClampedSubtract(Income(), Costs());
        }
        [[nodiscard]] constexpr OperatingLines operator-(const OperatingLines& other) const noexcept
        {
            return { ClampedSubtract(Passes, other.Passes), ClampedSubtract(Food, other.Food), ClampedSubtract(OtherIncome, other.OtherIncome),
                     ClampedSubtract(Wages, other.Wages), ClampedSubtract(Lifts, other.Lifts), ClampedSubtract(Snow, other.Snow),
                     ClampedSubtract(OtherCosts, other.OtherCosts) };
        }
        [[nodiscard]] auto operator==(const OperatingLines&) const -> bool = default;
    };

    // `amount(account)` is an account's figure in its natural sign: a running
    // balance or a period's flow.
    template<typename Amount>
    [[nodiscard]] constexpr OperatingLines GroupOperating(Amount&& amount)
    {
        OperatingLines lines;
        for (const AccountInfo& info : kAccounts)
        {
            if (!info.Operating)
                continue;
            // An account added to the chart falls into one of the two "other" lines,
            // so the lines always add up to the operating result.
            Money* line = info.Class == AccountClass::Revenue ? &lines.OtherIncome : &lines.OtherCosts;
            if (info.Id == Account::PassSales)
                line = &lines.Passes;
            else if (info.Id == Account::FoodAndBeverage)
                line = &lines.Food;
            else if (info.Id == Account::Wages)
                line = &lines.Wages;
            else if (info.Id == Account::Energy || info.Id == Account::Maintenance)
                line = &lines.Lifts;
            else if (info.Id == Account::Snowmaking || info.Id == Account::Grooming)
                line = &lines.Snow;
            *line = ClampedAdd(*line, amount(info.Id));
        }
        return lines;
    }

    // ── Books ───────────────────────────────────────────────────────────────────

    // One set of accounts: one resort as run by one owner. Both ids are opaque to
    // the ledger (the resort's and the owner's stable ids, once those exist), so
    // two resorts of one owner, or one resort changing hands, are separate books
    // and nothing here assumes there is only one. Empire consolidation and
    // transfers between books are not built (E-14).
    struct BookKey
    {
        u64 Resort = 0;
        u64 Owner = 0;

        [[nodiscard]] auto operator<=>(const BookKey&) const = default;
    };

    // ── Time ────────────────────────────────────────────────────────────────────

    // The month a posting belongs to: the ledger's time resolution, because the
    // finance data it feeds is monthly and yearly. The calendar (#1842) says which
    // month it is; the ledger never reads a clock, so it is the same at every time
    // speed and frame rate (G-17).
    struct LedgerMonth
    {
        i32 Year = 0;
        u32 Month = 1; // 1 to 12

        [[nodiscard]] constexpr bool IsValid() const
        {
            return Year >= kMinYear && Year <= kMaxYear && Month >= 1 && Month <= 12;
        }
        // Months since January of year 0; consecutive months are consecutive integers.
        [[nodiscard]] constexpr i32 ToIndex() const
        {
            return Year * 12 + static_cast<i32>(Month) - 1;
        }
        [[nodiscard]] static constexpr LedgerMonth FromIndex(i32 index)
        {
            return { index / 12, static_cast<u32>(index % 12) + 1 };
        }

        static constexpr i32 kMinYear = 0;
        static constexpr i32 kMaxYear = 9999;
    };

    // ── Depreciation ────────────────────────────────────────────────────────────

    enum class DepreciationMethod : u8
    {
        None,             // not depreciated (land, for example)
        StraightLine,     // the same charge every month over the useful life
        DecliningBalance, // a fixed annual rate of the remaining book value
    };

    // How one fixed asset is depreciated: data the caller passes with the capex
    // (the building definition's, once the construction lifecycle, #1850, adds
    // these fields to KESTREL's Building content type), not a rule the ledger
    // decides. Each month from the asset's first charge is charged, up to
    // UsefulLifeMonths; the last month writes the asset down to its residual value
    // exactly, so the total charged never drifts from cost minus residual.
    struct DepreciationPolicy
    {
        DepreciationMethod Method = DepreciationMethod::StraightLine;
        u8 Reserved = 0;
        u16 UsefulLifeMonths = 0;      // 1 to kMaxUsefulLifeMonths for a depreciating method
        u16 ResidualBasisPoints = 0;   // residual value as a share of cost, 0 to 10 000
        u16 AnnualRateBasisPoints = 0; // DecliningBalance only: 1 to 10 000 per year

        [[nodiscard]] auto operator<=>(const DepreciationPolicy&) const = default;

        static constexpr u16 kMaxUsefulLifeMonths = 1200;
    };

    // Tunables (EXP-07: depreciation and the accounting convention are open). The
    // defaults below are placeholders the playtests are expected to move; nothing
    // in the ledger depends on their values.
    namespace Tunables
    {
        // Twenty years straight line, nothing left at the end.
        inline constexpr DepreciationPolicy kDefaultDepreciation{ DepreciationMethod::StraightLine, 0, 240, 0, 0 };
        inline constexpr u32 kFinancialYearStartMonth = 5;
    } // namespace Tunables

    enum class AssetService : u8
    {
        InService,
        AwaitingOpening,
    };

    inline constexpr i32 kNoMonth = -1;

    // ── Results ─────────────────────────────────────────────────────────────────

    // Why a rule refused to post. A refused rule changes nothing.
    enum class PostingError : u8
    {
        None,
        InvalidMonth,       // month outside 1-12 or year outside the supported range
        InvalidAmount,      // an amount a rule needs to be positive is zero or negative
        InvalidCategory,    // a revenue or expense category outside its enum
        UnknownBook,        // no book was opened for that resort and owner
        BookExists,         // OpenBook for a book that is already open
        UnknownAsset,       // RetireAsset for an asset id the book does not hold
        DuplicateAsset,     // Capitalize with an asset id the book already holds
        InvalidPolicy,      // a depreciation policy outside its documented ranges
        ExceedsOutstanding, // RepayLoan for more principal than is outstanding
        Overflow,           // a balance or a period total would leave the range of Money
        Unbalanced,         // internal: a posting whose lines do not sum to zero
        ClosedMonth,
        AssetInService,
        InvalidAsset, // an asset id of zero, or the last id, which would leave nothing to allocate
    };

    [[nodiscard]] constexpr std::string_view Describe(PostingError error)
    {
        switch (error)
        {
            case PostingError::None:
                return "posted";
            case PostingError::InvalidMonth:
                return "the month is not a valid ledger month";
            case PostingError::InvalidAmount:
                return "the amount must be greater than zero";
            case PostingError::InvalidCategory:
                return "the revenue or expense category is not one the ledger knows";
            case PostingError::UnknownBook:
                return "no book is open for that resort and owner";
            case PostingError::BookExists:
                return "a book is already open for that resort and owner";
            case PostingError::UnknownAsset:
                return "the book holds no fixed asset with that id";
            case PostingError::DuplicateAsset:
                return "the book already holds a fixed asset with that id";
            case PostingError::InvalidPolicy:
                return "the depreciation policy is outside its allowed ranges";
            case PostingError::ExceedsOutstanding:
                return "the repayment is larger than the outstanding loan principal";
            case PostingError::Overflow:
                return "the posting would overflow a balance";
            case PostingError::Unbalanced:
                return "the posting's debits and credits do not balance";
            case PostingError::ClosedMonth:
                return "the ledger month is closed";
            case PostingError::AssetInService:
                return "the fixed asset has already been placed into service";
            case PostingError::InvalidAsset:
                return "the fixed-asset id is zero or outside the ledger's id space";
        }
        return "unknown posting error";
    }

    // KestrelLedgerComponent::PublishedRevision of a ledger that has never been
    // published (whether the views show a ledger is decided by its publish serial).
    inline constexpr u64 kNeverPublished = ~0ull;

    // ── Stored records ──────────────────────────────────────────────────────────
    //
    // Trivially copyable on purpose: they live in TArrays, which relocate their
    // elements bitwise (docs/agent-rules/engine-owned-containers.md).

    // One book's running balances, debit-positive: a debit adds, a credit
    // subtracts, so the balances of a book always sum to zero. Balance() turns one
    // into its natural sign.
    struct BookRecord
    {
        BookKey Key;
        u64 PostingCount = 0;
        std::array<Money, kAccountCount> Balances{};
        i32 ClosedThrough = kNoMonth; // inclusive month index
        u32 Reserved = 0;
    };

    // One book's activity in one month: the debits and the credits each account
    // received, both as positive sums. The monthly and yearly aggregates are built
    // from these; the individual postings are not kept (20 000 guests a day would
    // make that journal the largest thing in a save).
    struct MonthRecord
    {
        BookKey Key;
        i32 MonthIndex = 0;
        u32 Reserved = 0;
        u64 PostingCount = 0;
        std::array<Money, kAccountCount> Debits{};
        std::array<Money, kAccountCount> Credits{};
    };

    // One capitalised asset in a book's fixed-asset register.
    struct FixedAssetRecord
    {
        BookKey Key;
        u64 AssetId = 0;
        Money Cost = 0;
        Money Accumulated = 0; // depreciation charged so far
        DepreciationPolicy Policy;
        i32 AcquiredMonth = 0;
        i32 FirstDepreciationMonth = kNoMonth;
        i32 DepreciatedThrough = kNoMonth;
        u32 Reserved = 0;
    };

    // No padding anywhere: a record's bytes are its value, so whole-state
    // comparisons (and a state digest) can read them directly.
    static_assert(std::has_unique_object_representations_v<BookRecord>, "BookRecord has no padding");
    static_assert(std::has_unique_object_representations_v<MonthRecord>, "MonthRecord has no padding");
    static_assert(std::has_unique_object_representations_v<FixedAssetRecord>, "FixedAssetRecord has no padding");
} // namespace Kestrel::Ledger
