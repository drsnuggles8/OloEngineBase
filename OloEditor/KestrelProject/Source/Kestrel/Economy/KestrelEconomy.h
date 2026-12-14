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
//
// Every tunable lives in Economy.olocontent (EXP-05, EXP-07, EXP-10 proposals).

#include "Kestrel/Economy/KestrelEconomyComponent.h"

#include "OloEngine/Content/ContentDatabase.h"
#include "OloEngine/Project/GameModule/GameCommands.h"

#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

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

    // Choice share in basis points (0..10 000) for visiting vs the G-03 no-visit
    // alternative, using the module's integer 8-point-halving utility weight curve.
    [[nodiscard]] u32 VisitShareBasisPoints(i32 visitUtility, i32 noVisitUtility) noexcept;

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
    // monthly loan interest, matures due loans against available cash, and updates
    // distress stage. When `outEnteredRestructuring` is provided, raising the
    // restructuring alert is deferred to the caller until CloseThrough succeeds.
    [[nodiscard]] Ledger::PostingError SettleMonthClose(OloEngine::Scene& scene, Ledger::LedgerMonth closingMonth,
                                                        bool* outEnteredRestructuring = nullptr);

    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);
    [[nodiscard]] Clock::SceneListener ClockListener();
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Economy
