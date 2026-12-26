#pragma once

// KESTREL's resort economy (issue #1751):
//   - Pass products (E-03): data-driven day and season passes (PassProduct
//     definitions in Economy.olocontent), player-set prices via command,
//     posting sales through Kestrel::Ledger into PassSales.
//   - Daily demand with the option not to visit (G-03): regional skier choice
//     over open resort terrain/preferences, pass prices, returning satisfied
//     guests, snowpack, weather, day of week and season, against an explicit
//     no-visit alternative. Never reads any star rating or single score.
//   - Loans and distress handling (E-08, AUD-11): data-driven LoanProduct
//     facilities, monthly interest settled through Kestrel::Ledger::PayInterest,
//     principal draw and repayment commands, and the sandbox distress setting
//     (Off or Soft).
//   - The business day log (#1866): each midnight closes one day's demand, sales,
//     running costs and satisfaction, read from the ledger, so the player can see
//     what a price or a new building changed.
//
// Every tunable lives in Economy.olocontent (EXP-05, EXP-07, EXP-10 proposals).

#include "Kestrel/Economy/KestrelEconomyComponent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <array>
#include <optional>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::Clock
{
    struct SceneListener;
}

namespace Kestrel::Economy
{
    // Commands.
    inline constexpr std::string_view kSetPassPriceCommand = "Kestrel.SetPassPrice";
    inline constexpr std::string_view kDrawLoanCommand = "Kestrel.DrawLoan";
    inline constexpr std::string_view kRepayLoanCommand = "Kestrel.RepayLoan";
    inline constexpr std::string_view kSetDistressModeCommand = "Kestrel.SetDistressMode";

    // Alert code raised on ClockEventClass::Alert when Soft distress enters Restructuring.
    inline constexpr u32 kDistressRestructuringAlertCode = 1751;

    // Scheduler names.
    inline constexpr std::string_view kStateChannel = "Kestrel.EconomyState";
    inline constexpr std::string_view kViewChannel = "Kestrel.EconomyView";
    inline constexpr std::string_view kPublishSystem = "Kestrel.EconomyPublish";
    inline constexpr std::string_view kDigestSection = "Kestrel.Economy";

    // State views.
    inline constexpr std::string_view kPassProductsView = "Kestrel.PassProducts";
    inline constexpr std::string_view kDemandView = "Kestrel.Demand";
    inline constexpr std::string_view kLoansView = "Kestrel.Loans";
    // One row (#2293): TomorrowLow, TomorrowHigh, SaturdayLow, SaturdayHigh, GuestsADay,
    // BottleneckLift u64, BottleneckWaitSeconds u32 (the Outlook), and word of mouth:
    // KnownBasisPoints, ToldBasisPoints u32 and KnownChange i32 (KestrelEconomyComponent),
    // TopComplaint u32 (as in a business day), TopComplaintGuests and GuestsWhoTold u64: what
    // bothered most of the last day's guests, and how many guests that day had.
    inline constexpr std::string_view kOutlookView = "Kestrel.GuestOutlook";
    // One row per day, oldest first: the last kPublishedBusinessDays closed days,
    // then the day in progress (Closed 0). Every figure is native; a reader adds
    // nothing up.
    inline constexpr std::string_view kBusinessDaysView = "Kestrel.BusinessDays";
    inline constexpr i32 kPublishedBusinessDays = 60;

    inline constexpr Ledger::Money kMaxPassPrice = 100'000'000;
    inline constexpr Ledger::Money kMaxPassPriceWhole = kMaxPassPrice / Ledger::kMinorUnitsPerWhole;
    static_assert(kMaxPassPriceWhole * Ledger::kMinorUnitsPerWhole == kMaxPassPrice);
    inline constexpr u32 kMaxActiveLoans = 1'024;
    inline constexpr u32 kMaxPassOverrides = 256;
    inline constexpr u64 kMaxSeasonHolders = 1'000'000;

    // ── Command payloads ────────────────────────────────────────────────────

    struct SetPassPriceCommand
    {
        OloEngine::ContentRef Product;
        Ledger::Money Price = 0; // minor units (D-8)
    };
    static_assert(sizeof(SetPassPriceCommand) == 16);

    struct DrawLoanCommand
    {
        OloEngine::ContentRef Product;
        Ledger::Money Principal = 0; // minor units
    };
    static_assert(sizeof(DrawLoanCommand) == 16);

    struct RepayLoanCommand
    {
        u64 LoanId = 0;
        Ledger::Money Amount = 0; // minor units
    };
    static_assert(sizeof(RepayLoanCommand) == 16);

    struct SetDistressModeCommand
    {
        u32 Mode = 0; // 0 = Off, 1 = Soft (DistressMode)
        u32 Reserved = 0;
    };
    static_assert(sizeof(SetDistressModeCommand) == 8);

    // ── Queries & operations ────────────────────────────────────────────────

    [[nodiscard]] const KestrelEconomyComponent* Find(const OloEngine::Scene& scene);
    [[nodiscard]] KestrelEconomyComponent* Find(OloEngine::Scene& scene);
    KestrelEconomyComponent& Ensure(OloEngine::Scene& scene);

    // Effective price (minor units) of a pass product: the player's override when
    // set, otherwise the pinned content definition's DefaultPrice.
    [[nodiscard]] Ledger::Money EffectivePassPrice(const OloEngine::Scene& scene, std::string_view productId);

    // Effective price (minor units) of the world's primary Day pass product, or
    // empty when content defines no Day pass product.
    [[nodiscard]] std::optional<Ledger::Money> PrimaryDayPassPrice(const OloEngine::Scene& scene);

    // Utility delta in whole points from pass price vs reference price, overflow-safe
    // across the full authored price range and zero when effectivePrice == referencePrice.
    [[nodiscard]] i32 PriceUtilityDelta(Ledger::Money effectivePrice, Ledger::Money referencePrice, i64 elasticityBp) noexcept;

    // Choice share in basis points (0..10 000) for visiting vs the G-03 no-visit
    // alternative, using the module's integer 8-point-halving utility weight curve.
    [[nodiscard]] u32 VisitShareBasisPoints(i32 visitUtility, i32 noVisitUtility) noexcept;

    // The beginners, intermediates and experts among the guests this content describes, in percent:
    // what Guests::GuestsADay asks for.
    [[nodiscard]] std::array<u32, 3> AbilityShares(const OloEngine::ContentDatabase* content);

    // Roughly how many guests to expect on the day that begins at `dayStart`, with the lifts and
    // runs that are open now: the least in bad weather, the most in good, each wider by
    // kForecastSpreadPercent and rounded outwards. Research may narrow it later. `scratch` keeps
    // that morning's routing tables between calls.
    inline constexpr u32 kForecastSpreadPercent = 10;
    [[nodiscard]] GuestForecast ForecastGuests(const OloEngine::Scene& scene, u64 dayStart, Guests::RoutingCache& scratch, u64* guestsADay = nullptr);

    // The resort book's operating accounts, each as its running total.
    [[nodiscard]] Ledger::OperatingLines OperatingTotals(const Ledger::BookRecord& book);

    // The day in progress as the log would close it now, or empty before the
    // world's first midnight or without an open book.
    [[nodiscard]] std::optional<BusinessDay> CurrentBusinessDay(const OloEngine::Scene& scene);

    [[nodiscard]] OloEngine::GameCommandVerdict ValidateSetPassPrice(const OloEngine::Scene& scene, const SetPassPriceCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict ApplySetPassPrice(OloEngine::Scene& scene, const SetPassPriceCommand& command);

    // Bridges the legacy Kestrel.SetDayPassPrice command to the primary Day pass
    // in economy-enabled worlds without manual guest arrival overrides.
    [[nodiscard]] OloEngine::GameCommandVerdict ValidateLegacyDayPassPrice(const OloEngine::Scene& scene, Ledger::Money price);
    [[nodiscard]] OloEngine::GameCommandVerdict ApplyLegacyDayPassPrice(OloEngine::Scene& scene, Ledger::Money price);

    [[nodiscard]] OloEngine::GameCommandVerdict ValidateDrawLoan(const OloEngine::Scene& scene, const DrawLoanCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict ApplyDrawLoan(OloEngine::Scene& scene, const DrawLoanCommand& command);

    [[nodiscard]] OloEngine::GameCommandVerdict ValidateRepayLoan(const OloEngine::Scene& scene, const RepayLoanCommand& command);
    [[nodiscard]] OloEngine::GameCommandVerdict ApplyRepayLoan(OloEngine::Scene& scene, const RepayLoanCommand& command);

    [[nodiscard]] OloEngine::GameCommandVerdict ValidateSetDistressMode(const OloEngine::Scene& scene, const SetDistressModeCommand& command);
    void ApplySetDistressMode(OloEngine::Scene& scene, const SetDistressModeCommand& command);

    // Called inside Ledger's atomic month-close gate before CloseThrough seals
    // `closingMonth`: settles queued season-pass revenue for that month, posts
    // monthly loan interest, and matures due loans against available cash.
    // Sets `*outSettled` to true when the resort book was open for `closingMonth`.
    [[nodiscard]] Ledger::PostingError SettleMonthClose(OloEngine::Scene& scene, Ledger::LedgerMonth closingMonth,
                                                        bool* outSettled = nullptr);

    // What the loans take from cash in the month closes after `now` and up to `until`, as
    // SettleMonthClose will charge them: interest, and the principal of each loan that falls
    // due, in full. Nothing else is borrowed or repaid meanwhile.
    [[nodiscard]] Ledger::Money LoanPaymentsUntil(const KestrelEconomyComponent& economy, const CalendarConfig& config, u64 now, u64 until);

    // Called inside Ledger's atomic month-close gate after CloseThrough posts
    // closing depreciation and seals `closingMonth`: evaluates financial distress
    // against the completed closing balance sheet. When `outEnteredRestructuring`
    // is provided, raising the restructuring alert is deferred to the caller.
    void EvaluateMonthCloseDistress(OloEngine::Scene& scene, Ledger::LedgerMonth closingMonth,
                                    bool* outEnteredRestructuring = nullptr);

    // Refreshes stored distress recovery (Illiquid/Restructuring -> Healthy) after
    // any ledger posting that may have restored cash or solvency, without
    // escalating distress. Safe to call when the scene has no economy component.
    void RefreshDistressRecovery(OloEngine::Scene& scene);

    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    [[nodiscard]] Clock::SceneListener ClockListener();
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Economy
