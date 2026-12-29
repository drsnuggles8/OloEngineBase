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

    // One closed day of the resort as a business (#1866): who considered a visit,
    // who came, what they paid and what running the resort cost. Written at
    // midnight, before the day's counters reset, so a price change or a new
    // building can be read against the days before it.
    struct BusinessDay
    {
        u64 DayStart = 0; // simulated second of the day's midnight
        u64 Candidates = 0;
        u64 Visitors = 0; // season-pass visits included
        u64 SeasonPassVisitors = 0;
        u64 DayPassesSold = 0;
        u64 SeasonPassesSold = 0;
        u64 Meals = 0;
        u64 TopComplaintGuests = 0;
        // What those who decided about the day were asked for a day pass: their average
        // when it changed while they did. Without any, the price in force.
        Ledger::Money DayPassPrice = 0;
        Ledger::OperatingLines Flows; // the day's movements: the days of a month add up to its ledger lines
        u32 Satisfaction = 0;         // 0 to 1000; meaningless on a day without visitors
        u32 TopComplaint = 0;         // 0 for none, otherwise Guests::Reason + 1

        [[nodiscard]] auto operator==(const BusinessDay&) const -> bool = default;
    };

    // About how many guests to expect on a day: nothing when nobody can come.
    struct GuestForecast
    {
        u64 Low = 0;
        u64 High = 0;

        [[nodiscard]] auto operator==(const GuestForecast&) const -> bool = default;
    };

    // What the player can plan by (#2293): tomorrow, the next Saturday, and how many guests
    // the open lifts keep moving in a day without a long queue.
    struct Outlook
    {
        GuestForecast Tomorrow;
        GuestForecast Saturday;
        u64 GuestsADay = 0;
        // The lift with the longest average wait today, once that is more than guests put up with.
        u64 BottleneckLift = 0;
        u32 BottleneckWaitSeconds = 0;

        [[nodiscard]] auto operator==(const Outlook&) const -> bool = default;
    };

    // A year and a season of days is kept: the page of the last season can be opened until
    // the next one is over (#2179).
    inline constexpr i32 kMaxBusinessDays = 500;
    // The newest of them are in the state digest. An older day was, while it was newer, and
    // nothing but that page reads it: how many days are kept changes no digest.
    inline constexpr i32 kDigestedBusinessDays = 400;
    inline constexpr u64 kNoBusinessDay = ~0ull;
    inline constexpr u32 kMaxMarketPercent = 100'000;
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

        // The size of this region's market, in percent of the content's daily
        // regional and season-pass candidates: a property of the map, like its
        // terrain. 100 is the slice valley.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 100000)
        u32 MarketPercent = 100;

        // The share of that market which has heard enough good of the resort to think of
        // coming (#2293). A scene says how known its resort is at the start, a new one little.
        // From then on what each day's guests tell at home moves it.
        OLO_PROPERTY()
        OLO_SERIALIZE(Clamp, Min = 0, Max = 10000)
        u32 KnownBasisPoints = 10'000;

        // ── Authoritative runtime state (saved & digested) ──────────────────

        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Economy::PassPriceRecord> Passes;

        // What the last day's guests told: the share KnownBasisPoints is on its way to, and how
        // far it went that midnight.
        OLO_SERIALIZE(Skip)
        u32 ToldBasisPoints = 0;

        OLO_SERIALIZE(Skip)
        i32 KnownChange = 0;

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

        // Today's candidates who would have to buy a day pass, and the prices they were
        // asked, added up. Season-pass holders are not among them.
        OLO_SERIALIZE(Skip)
        u64 DayPassAskedToday = 0;

        OLO_SERIALIZE(Skip)
        Ledger::Money DayPassAskedSum = 0;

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

        // The closed days, oldest first (#1866), and the running totals of the
        // operating accounts at the midnight the current day began.
        OLO_SERIALIZE(Skip)
        OloEngine::TArray<Economy::BusinessDay> Days;

        OLO_SERIALIZE(Skip)
        Ledger::OperatingLines DayOpening;

        OLO_SERIALIZE(Skip)
        u64 DayOpeningStart = Economy::kNoBusinessDay;

        // ── Derived & publisher bookkeeping (neither saved nor digested) ────

        OLO_SERIALIZE(Skip)
        Guests::RoutingCache Routing;

        // The outlook, with the tables of the morning it is read at, and what it was read
        // from: worked out again every hour and when something it reads changes.
        OLO_SERIALIZE(Skip)
        Economy::Outlook Ahead;

        OLO_SERIALIZE(Skip)
        Guests::RoutingCache AheadRouting;

        OLO_SERIALIZE(Skip)
        std::array<u64, 7> AheadKey{ ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull };

        OLO_SERIALIZE(Skip)
        u64 Revision = 0;

        OLO_SERIALIZE(Skip)
        u64 PublishedRevision = ~0ull;

        OLO_SERIALIZE(Skip)
        u64 PublishedContent = ~0ull;

        // The economy, ledger and guest revisions the business days were published at.
        OLO_SERIALIZE(Skip)
        std::array<u64, 3> PublishedDays{ ~0ull, ~0ull, ~0ull };

        OLO_SERIALIZE(Skip)
        bool RevenueErrorReported = false;

        OLO_SERIALIZE(Skip)
        bool ViewErrorReported = false;
    };
} // namespace Kestrel
