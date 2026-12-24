#pragma once

// KESTREL's resort ledger (issue #1844): the rules that move money, the queries
// that read it back, and the registration that saves it and publishes it.
//
// Every posting a rule makes is a balanced double-entry posting into one book,
// and a rule either completes or refuses with a reason and changes nothing.
// Most rules make exactly one posting; OpenBook without capital makes none,
// DepreciateThrough makes one per charged month, and RetireAsset first charges
// the asset's uncharged months. There is no generic "post these lines"
// entry point: each money movement the game knows has its own rule, so a caller
// cannot book a loan as income, count capex as an operating cost, or touch the
// fixed-asset accounts without the register that backs them. Rules are module
// code, called by module commands and simulation systems; nothing outside the
// module reaches them (docs/guides/native-game-module.md).
//
// The account model, the sign conventions and what each rule posts are written
// up in OloEditor/KestrelProject/docs/gameplay/ledger.md.

#include "Kestrel/Ledger/KestrelLedgerComponent.h"
#include "Kestrel/Ledger/KestrelLedgerTypes.h"

#include "OloEngine/Core/Base.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Ledger
{
    // ── Names ───────────────────────────────────────────────────────────────────

    inline constexpr std::string_view kPublishSystem = "Kestrel.LedgerView";
    // Scheduler channels: the ledger's state (written by whatever system or
    // command posts), and the published views.
    inline constexpr std::string_view kStateChannel = "Kestrel.LedgerState";
    inline constexpr std::string_view kViewChannel = "Kestrel.LedgerView";
    [[nodiscard]] Clock::SceneListener ClockListener();

    // One row per book and account, books by key, accounts in chart order.
    inline constexpr std::string_view kBalancesView = "Kestrel.LedgerBalances";
    // One row per book, month and account with activity in that month, in that
    // order, for the kMonthsViewWindow calendar months of each book that end with
    // its latest month with a posting. Older months stay in the books and in
    // MonthSummary; the window keeps the rows a publish writes from growing with
    // the length of the game.
    inline constexpr std::string_view kMonthsView = "Kestrel.LedgerMonths";
    // One row per book, year and account with activity in that year, in that order.
    inline constexpr std::string_view kYearsView = "Kestrel.LedgerYears";
    // One row per book and period with activity (the 24-month window as PeriodKind 0
    // and financial years as PeriodKind 1), carrying native PeriodSummary totals so
    // C# finance readers perform zero accounting (#1751, #1753).
    inline constexpr std::string_view kPeriodsView = "Kestrel.LedgerPeriods";
    // One row per chart-of-accounts entry in enum order: Account, Class, DebitNormal, Operating (#1751).
    inline constexpr std::string_view kAccountsView = "Kestrel.LedgerAccounts";
    // One row: the serial of the publish the views above came from. The
    // publisher's bookkeeping; a reader may use it to tell two publishes apart.
    inline constexpr std::string_view kPublishView = "Kestrel.LedgerPublish";

    enum class PeriodKind : u32
    {
        Month = 0,
        FinancialYear = 1,
    };

    inline constexpr i32 kMonthsViewWindow = 24;

    inline constexpr std::string_view kColumnResort = "ResortId"; // u64
    inline constexpr std::string_view kColumnOwner = "OwnerId";   // u64
    inline constexpr std::string_view kColumnYear = "Year";       // i32
    inline constexpr std::string_view kColumnMonth = "Month";     // u32, 1-12 (0 for a financial year row)
    inline constexpr std::string_view kColumnAccount = "Account"; // u32, the Account enum value
    inline constexpr std::string_view kColumnBalance = "Balance"; // i64, natural sign
    inline constexpr std::string_view kColumnDebits = "Debits";   // i64, positive sum
    inline constexpr std::string_view kColumnCredits = "Credits"; // i64, positive sum
    inline constexpr std::string_view kColumnSerial = "Serial";   // u64, Kestrel.LedgerPublish
    inline constexpr std::string_view kColumnClamped = "Clamped"; // u32: 1 when a total reached the end of the i64 range

    inline constexpr std::string_view kColumnPeriodKind = "PeriodKind";                           // u32, PeriodKind
    inline constexpr std::string_view kColumnFinancialYearStartMonth = "FinancialYearStartMonth"; // u32, 1-12
    inline constexpr std::string_view kColumnPostingCount = "PostingCount";                       // u64
    inline constexpr std::string_view kColumnRevenue = "Revenue";                                 // i64
    inline constexpr std::string_view kColumnOtherIncome = "OtherIncome";                         // i64
    inline constexpr std::string_view kColumnOperatingExpenses = "OperatingExpenses";             // i64
    inline constexpr std::string_view kColumnInterest = "Interest";                               // i64
    inline constexpr std::string_view kColumnDepreciation = "Depreciation";                       // i64
    inline constexpr std::string_view kColumnLossOnDisposal = "LossOnDisposal";                   // i64
    inline constexpr std::string_view kColumnOperatingProfit = "OperatingProfit";                 // i64
    inline constexpr std::string_view kColumnNetProfit = "NetProfit";                             // i64
    inline constexpr std::string_view kColumnCashIn = "CashIn";                                   // i64
    inline constexpr std::string_view kColumnCashOut = "CashOut";                                 // i64
    inline constexpr std::string_view kColumnNetCashFlow = "NetCashFlow";                         // i64
    inline constexpr std::string_view kColumnCapex = "Capex";                                     // i64
    inline constexpr std::string_view kColumnLoanDrawn = "LoanDrawn";                             // i64
    inline constexpr std::string_view kColumnLoanRepaid = "LoanRepaid";                           // i64
    inline constexpr std::string_view kColumnOwnerContributions = "OwnerContributions";           // i64
    // The period's operating lines and cash bridge (#1866).
    inline constexpr std::string_view kColumnPasses = "Passes";             // i64
    inline constexpr std::string_view kColumnFood = "Food";                 // i64
    inline constexpr std::string_view kColumnOtherRevenue = "OtherRevenue"; // i64
    inline constexpr std::string_view kColumnWages = "Wages";               // i64
    inline constexpr std::string_view kColumnLiftCosts = "LiftCosts";       // i64
    inline constexpr std::string_view kColumnSnowCosts = "SnowCosts";       // i64
    inline constexpr std::string_view kColumnOtherCosts = "OtherCosts";     // i64
    inline constexpr std::string_view kColumnDisposals = "Disposals";       // i64
    inline constexpr std::string_view kColumnNetBorrowing = "NetBorrowing"; // i64
    inline constexpr std::string_view kColumnBuildingCash = "BuildingCash"; // i64
    inline constexpr std::string_view kColumnClass = "Class";               // u32, AccountClass
    inline constexpr std::string_view kColumnDebitNormal = "DebitNormal";   // u32, 0 or 1
    inline constexpr std::string_view kColumnOperating = "Operating";       // u32, 0 or 1

    // ── Finding the ledger ──────────────────────────────────────────────────────

    // The scene's ledger, or null when it has none yet.
    [[nodiscard]] KestrelLedgerComponent* Find(OloEngine::Scene& scene);
    [[nodiscard]] const KestrelLedgerComponent* Find(const OloEngine::Scene& scene);
    // The scene's ledger, created on an entity of its own when it has none.
    KestrelLedgerComponent& Ensure(OloEngine::Scene& scene);

    // ── Rules ───────────────────────────────────────────────────────────────────
    //
    // Amounts are positive; the rule decides which side each account is on.
    // `month` is the ledger month the movement belongs to.

    // Opens the book of one resort under one owner. A positive opening capital is
    // posted as the owner's contribution: Dr Cash, Cr OwnerCapital.
    [[nodiscard]] PostingError OpenBook(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money openingCapital);

    // Configure the calendar month that starts each financial year before any
    // book is opened. The year is labelled by the calendar year in which it starts.
    [[nodiscard]] bool SetFinancialYearStartMonth(KestrelLedgerComponent& ledger, u32 startMonth);

    // The owner puts more money in. Dr Cash, Cr OwnerCapital.
    [[nodiscard]] PostingError ContributeCapital(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money amount);

    // Income from operating the resort. Dr Cash, Cr the category's revenue account.
    [[nodiscard]] PostingError RecordRevenue(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, RevenueCategory category,
                                             Money amount);

    // A cost of operating the resort. Dr the category's expense account, Cr Cash.
    [[nodiscard]] PostingError RecordExpense(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, ExpenseCategory category,
                                             Money amount);

    // What `seconds` at `perHour` come to. The part below one minor unit stays in
    // `remainder` (minor units x seconds), so no fraction is ever lost.
    [[nodiscard]] Money AccrueHourly(Money perHour, u64 seconds, u64& remainder);

    // Posts everything `owed` and clears it. A refusal keeps it owed and is logged once
    // per spell of refusals, naming `whose` money it is ("the ski patrol's"): the owner
    // retries every tick, and in the old month before that closes (CloseMonth), so nothing
    // is posted twice or lost. Returns whether money moved. Income also refreshes the
    // economy's recovery from distress.
    bool PostOwed(OloEngine::Scene& scene, BookKey book, LedgerMonth month, ExpenseCategory category, Money& owed, bool& reported, std::string_view whose);
    bool PostOwed(OloEngine::Scene& scene, BookKey book, LedgerMonth month, RevenueCategory category, Money& owed, bool& reported, std::string_view whose);

    // Loan principal received: neither income nor expense. Dr Cash, Cr Loans.
    [[nodiscard]] PostingError DrawLoan(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money principal);

    // Loan principal paid back: neither income nor expense. Dr Loans, Cr Cash.
    // Refused for more than is outstanding.
    [[nodiscard]] PostingError RepayLoan(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money principal);

    // Interest paid on borrowing: an expense. Dr Interest, Cr Cash.
    [[nodiscard]] PostingError PayInterest(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, Money interest);

    // Capital expenditure: buys an asset, not an operating cost. Dr FixedAssets,
    // Cr Cash, and the asset joins the book's register with its depreciation
    // policy; depreciation later moves its cost into expense month by month.
    [[nodiscard]] PostingError Capitalize(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money cost,
                                          DepreciationPolicy policy = Tunables::kDefaultDepreciation,
                                          AssetService service = AssetService::InService);

    // A fixed-asset id no asset of this ledger has had, or empty when the id space
    // is exhausted. The next Capitalize with it registers the asset; an id that is
    // allocated and then not capitalized is simply skipped. Every system that
    // capitalizes assets takes its ids from here (#1990), so ids never collide
    // across systems and roll back with the ledger they were drawn from.
    [[nodiscard]] std::optional<u64> AllocateAssetId(KestrelLedgerComponent& ledger);

    // An asset awaiting its first opening begins monthly depreciation in the
    // opening month. A later reopening leaves its original schedule in place.
    [[nodiscard]] PostingError PlaceInService(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId);

    // Reverses the capex of an asset that has never been in service. A full
    // refund affects only Cash and FixedAssets. Any retained amount is a loss.
    [[nodiscard]] PostingError ReverseCapitalization(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money refund);

    // Takes an asset out of the register: sold or demolished, for
    // `proceeds` (zero for a demolition). Dr Cash (the proceeds), Dr
    // AccumulatedDepreciation (what was charged), Cr FixedAssets (the cost), and
    // the difference between proceeds and book value to GainOnDisposal or
    // LossOnDisposal. An asset is retired once; a second retirement is refused, so
    // a refund can never be credited twice. The asset's months up to and including
    // `month` that are not charged yet are charged first, each in its own month, so
    // the retirement month carries its charge and profit per month does not depend
    // on whether the month end ran first. Refused before the purchase month and
    // before a month that may already carry a charge.
    [[nodiscard]] PostingError RetireAsset(KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month, u64 assetId, Money proceeds);

    // Charges depreciation on every asset of every book for every month up to and
    // including `through` that has not been charged yet, each month's charge in
    // that month: Dr Depreciation, Cr AccumulatedDepreciation. Calling it again
    // for a month already charged posts nothing, so the calendar may call it at
    // every month end and an advance over several months catches up exactly.
    [[nodiscard]] PostingError DepreciateThrough(KestrelLedgerComponent& ledger, LedgerMonth through);

    // Charges depreciation and closes every current book through this month,
    // inclusively. Both steps succeed together. Closed months refuse postings.
    [[nodiscard]] PostingError CloseThrough(KestrelLedgerComponent& ledger, LedgerMonth through);

    // ── Queries ─────────────────────────────────────────────────────────────────

    [[nodiscard]] const BookRecord* FindBook(const KestrelLedgerComponent& ledger, BookKey book);
    [[nodiscard]] const FixedAssetRecord* FindAsset(const KestrelLedgerComponent& ledger, BookKey book, u64 assetId);

    // An account's balance in its natural sign: positive when it holds what the
    // account is for (cash in hand, a loan owed, revenue earned, cost incurred).
    [[nodiscard]] Money Balance(const BookRecord& book, Account account);

    // A book's position now.
    struct BalanceSheet
    {
        Money Cash = 0;
        Money FixedAssetsAtCost = 0;
        Money AccumulatedDepreciation = 0;
        Money NetFixedAssets = 0; // at cost, less depreciation charged
        Money TotalAssets = 0;

        Money Loans = 0;
        Money TotalLiabilities = 0;

        Money OwnerCapital = 0;
        Money RetainedEarnings = 0; // every revenue less every expense, since the book opened
        Money TotalEquity = 0;

        // A total reached the end of Money's range and was clamped there: the
        // figures are not exact and the sheet may not balance. Unreachable with
        // real amounts; reported rather than passed off as exact.
        bool Saturated = false;
    };
    [[nodiscard]] BalanceSheet GetBalanceSheet(const BookRecord& book);

    // What one book did in a month or a year: the finance screen's data (#1751,
    // #1753). Every figure is a flow in its natural sign; Debits and Credits hold
    // the raw per-account totals behind them.
    struct PeriodSummary
    {
        u64 PostingCount = 0;
        std::array<Money, kAccountCount> Debits{};
        std::array<Money, kAccountCount> Credits{};

        // Profit.
        Money Revenue = 0;           // operating revenue, every category
        Money OtherIncome = 0;       // gains on disposal
        Money OperatingExpenses = 0; // operating expense, every category
        Money Interest = 0;
        Money Depreciation = 0;
        Money LossOnDisposal = 0;
        Money OperatingProfit = 0; // Revenue - OperatingExpenses
        Money NetProfit = 0;       // all revenue and income - all expense

        // Cash. NetCashFlow differs from NetProfit by capex, depreciation, loans
        // and owner money: the gap the player must be able to see (E-09).
        Money CashIn = 0;
        Money CashOut = 0;
        Money NetCashFlow = 0;
        Money Capex = 0;              // cost capitalised
        Money LoanDrawn = 0;          // principal received
        Money LoanRepaid = 0;         // principal paid back
        Money OwnerContributions = 0; // capital put in
        // The two cash movements a player asks about besides running the resort:
        // cash = operating profit - interest + BuildingCash + NetBorrowing + owner money.
        Money NetBorrowing = 0; // LoanDrawn - LoanRepaid
        Money BuildingCash = 0; // paid for building, less refunds and proceeds: negative when spent
        Money Disposals = 0;    // OtherIncome - LossOnDisposal
        OperatingLines Lines;   // Revenue and OperatingExpenses by line

        // A total reached the end of Money's range and was clamped there, as for
        // BalanceSheet::Saturated.
        bool Saturated = false;

        // The natural-sign net movement of one account.
        [[nodiscard]] Money Flow(Account account) const;
    };

    // Empty (all zero) for a month or a year with no posting, or an unknown book.
    [[nodiscard]] PeriodSummary MonthSummary(const KestrelLedgerComponent& ledger, BookKey book, LedgerMonth month);
    [[nodiscard]] PeriodSummary YearSummary(const KestrelLedgerComponent& ledger, BookKey book, i32 year);

    // Every invariant the ledger keeps, checked from scratch: each book's balances
    // sum to zero; each balance equals its book's monthly debits less credits;
    // the register matches FixedAssets and AccumulatedDepreciation; no loan
    // balance is negative; the arrays are sorted and unique. Empty when all hold,
    // otherwise the first one broken. A save-game load that breaks one is refused.
    [[nodiscard]] std::string CheckInvariants(const KestrelLedgerComponent& ledger);

    // ── Registration ────────────────────────────────────────────────────────────

    // The ledger's save-game serializer, its view publisher and its state views.
    // The component itself is registered by the generated code.
    void RegisterLedger(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Ledger
