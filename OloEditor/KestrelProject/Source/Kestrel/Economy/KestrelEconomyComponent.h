#pragma once

#include "Kestrel/Guests/KestrelGuestsComponent.h"
#include "Kestrel/Ledger/KestrelLedgerTypes.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/String.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Scene/ComponentReflection.h"

#include <array>

namespace Kestrel::Economy
{
    // Sandbox distress handling (#1751, AUD-11, E-10): either off (unrestricted
    // sandbox overdrafts) or soft (distinguishes temporary illiquidity from
    // sustained insolvency/restructuring, freezes new ordinary loans while in
    // restructuring, and offers bounded conditional recovery credit with no
    // surprise hostile takeover or game-over).
    enum class DistressMode : u8
    {
        Off = 0,
        Soft = 1,
    };

    enum class DistressStage : u8
    {
        Healthy = 0,
        Illiquid = 1,
        Restructuring = 2,
    };

    enum class PassKind : u8
    {
        Day = 0,
        Season = 1,
    };

    // Per-product pass price override and daily sales counters, sorted by ProductId.
    struct PassPriceRecord
    {
        OloEngine::FString ProductId;
        Ledger::Money Price = 0; // minor units (D-8)
        bool HasCustomPrice = false;
        u64 SoldToday = 0;
        Ledger::Money RevenueToday = 0;
    };

    // One active loan drawn from a LoanProduct definition (#1751, E-08), sorted by LoanId.
    struct LoanRecord
    {
        u64 LoanId = 0;
        OloEngine::FString ProductId;
        Ledger::Money Principal = 0;
        Ledger::Money OriginalPrincipal = 0;
        u32 AnnualInterestBasisPoints = 0;
        u32 TermMonths = 1;
        u32 MonthsElapsed = 0;
        i32 OriginatedMonthIndex = 0;
        // Sub-minor-unit interest numerator remainder (< 120 000), so 12 monthly
        // postings reconcile to the exact annual rate with no rounding drift.
        Ledger::Money InterestRemainder = 0;
        bool DistressFacility = false;
    };
} // namespace Kestrel::Economy

namespace OloEngine
{
    template<>
    struct TIsTriviallyRelocatable<Kestrel::Economy::PassPriceRecord>
    {
        using Record = Kestrel::Economy::PassPriceRecord;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::ProductId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Price)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::HasCustomPrice)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::SoldToday)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::RevenueToday)>;
    };

    template<>
    struct TIsTriviallyRelocatable<Kestrel::Economy::LoanRecord>
    {
        using Record = Kestrel::Economy::LoanRecord;
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(Record::LoanId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::ProductId)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::Principal)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::OriginalPrincipal)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::AnnualInterestBasisPoints)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::TermMonths)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::MonthsElapsed)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::OriginatedMonthIndex)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::InterestRemainder)> &&
                                      TIsTriviallyRelocatable_V<decltype(Record::DistressFacility)>;
    };
} // namespace OloEngine

namespace Kestrel
{
    // Resort economy state (issue #1751): pass product pricing (E-03), daily
    // demand with the option not to visit and returning satisfied visitors (G-03,
    // never reading any star rating), loans with monthly ledger interest and
    // repayment (E-08), and sandbox financial distress handling (AUD-11).
    //
    // Its presence in a scene (authored in KestrelStart.olo, or created by
    // Economy::Ensure) opts the world into demand-driven visitor arrivals and
    // loan servicing.
    struct KestrelEconomyComponent
    {
        // Sandbox distress setting: 0 = Off, 1 = Soft (Economy::DistressMode).
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 1)
        u32 DistressSetting = 1;

        // ── Authoritative runtime state (saved & digested) ──────────────────

        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Economy::PassPriceRecord> Passes;

        OLO_SERIALIZE(Skip)
        u64 NextLoanId = 1;

        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Economy::LoanRecord> Loans;

        OLO_SERIALIZE(Skip)
        u64 ActiveSeasonPassHolders = 0;

        // Fractional daily season-pass participation remainder (< 10 000 basis-point units),
        // carried across days so small holder counts still produce visits; cleared on SkiSeasonClose.
        OLO_SERIALIZE(Skip)
        u64 SeasonHolderParticipationCredit = 0;

        // Fractional daily season-pass purchase remainder (< 10^12 = 10 000^3),
        // carried across operating days so weekday/season scaling and buy-share flooring
        // do not undercount season-pass sales; cleared on SkiSeasonClose.
        OLO_SERIALIZE(Skip)
        u64 SeasonPassPurchaseCredit = 0;

        OLO_SERIALIZE(Skip)
        u64 ReturningPool = 0;

        OLO_SERIALIZE(Skip)
        u64 ReturningCandidatesToday = 0;

        // Apportioned daily candidates per routing tier (reset at midnight) and carried
        // zero-sum tier-allocation credits across days so small pools rotate across tiers.
        OLO_SERIALIZE(Skip)
        std::array<u64, 3> RegionalCandidatesByTier{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> ReturningCandidatesByTier{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> SeasonHolderCandidatesByTier{};

        OLO_SERIALIZE(Skip)
        std::array<i64, 3> RegionalTierCredit{};

        OLO_SERIALIZE(Skip)
        std::array<i64, 3> ReturningTierCredit{};

        OLO_SERIALIZE(Skip)
        std::array<i64, 3> SeasonHolderTierCredit{};

        OLO_SERIALIZE(Skip)
        Ledger::Money UnpostedSeasonRevenue = 0;

        OLO_SERIALIZE(Skip)
        i32 UnpostedSeasonRevenueMonthIndex = -1;

        OLO_SERIALIZE(Skip)
        u64 EvaluatedDayStart = ~0ull;

        OLO_SERIALIZE(Skip)
        u64 SeasonPassEvaluatedDayStart = ~0ull;

        OLO_SERIALIZE(Skip)
        i32 DailyNoise = 0;

        // Fractional arrival credits across the morning window, per ability band.
        OLO_SERIALIZE(Skip)
        std::array<u64, 3> CandidateCredit{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> VisitCredit{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> ReturningCandidateCredit{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> ReturningVisitCredit{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> SeasonHolderCredit{};

        OLO_SERIALIZE(Skip)
        std::array<u64, 3> SeasonVisitCredit{};

        // Daily demand counters (reset at 00:00 after harvesting returning guests).
        OLO_SERIALIZE(Skip)
        u64 CandidatesToday = 0;

        OLO_SERIALIZE(Skip)
        u64 VisitingToday = 0;

        OLO_SERIALIZE(Skip)
        u64 ChoseNotToVisitToday = 0;

        OLO_SERIALIZE(Skip)
        u64 ReturningVisitorsToday = 0;

        OLO_SERIALIZE(Skip)
        u64 SeasonPassVisitorsToday = 0;

        OLO_SERIALIZE(Skip)
        i32 SnowModifierPoints = 0;

        OLO_SERIALIZE(Skip)
        i32 WeatherModifierPoints = 0;

        OLO_SERIALIZE(Skip)
        u32 WeekdayBasisPoints = 10'000;

        OLO_SERIALIZE(Skip)
        u32 SeasonBasisPoints = 10'000;

        // Financial distress state (AUD-11).
        OLO_SERIALIZE(Skip)
        Economy::DistressStage Stage = Economy::DistressStage::Healthy;

        OLO_SERIALIZE(Skip)
        u32 ConsecutiveDistressMonths = 0;

        OLO_SERIALIZE(Skip)
        Ledger::Money DistressAssistanceUsed = 0;

        // ── Derived & publisher bookkeeping (neither saved nor digested) ────

        OLO_SERIALIZE(Skip)
        Guests::RoutingCache Routing;

        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;

        OLO_SERIALIZE(Skip)
        u64 PublishedContent = ~0ull;

        OLO_SERIALIZE(Skip)
        bool RevenueErrorReported = false;

        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
