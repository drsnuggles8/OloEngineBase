#include "OloEnginePCH.h"

#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Arrival/KestrelArrival.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Simulation/KestrelRngDomains.h"
#include "Kestrel/Simulation/KestrelSimulation.h"
#include "Kestrel/Snow/KestrelRunSnow.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/CanonicalHasher.h"
#include "OloEngine/Core/Log.h"
#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Serialization/Archive.h"
#include "OloEngine/Serialization/ArchiveExtensions.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <utility>

namespace Kestrel::Economy
{
    using namespace OloEngine;

    namespace
    {
        using Component = KestrelEconomyComponent;
        using Verdict = GameCommandVerdict;

        constexpr Ledger::BookKey kBook = Construction::kBook;
        constexpr u32 kSaveFormatVersion = 3; // 2: market size and the business day log (#1866); 3: word of mouth (#2293)
        constexpr u64 kMaxReturningPool = 1'000'000;
        constexpr u64 kSeasonPurchaseCreditDivisor = 1'000'000'000'000ull; // 10 000^3 (weekday x season x buyShare)
        constexpr Ledger::Money kInterestDivisor = 120'000;                // 12 months x 10 000 basis points
        constexpr std::string_view kMonthClosePending = "Finance actions wait until the ledger closes the previous month.";

        // Integer 8-point-halving choice weight table (matching KestrelGuests.cpp, bit-identical across compilers; D-2).
        constexpr u32 kMaxPointGap = 127;
        constexpr std::array<u32, kMaxPointGap + 1> MakeWeights()
        {
            constexpr u64 kStep = 3'938'502'377ull; // round(2^(-1/8) x 2^32)
            std::array<u32, kMaxPointGap + 1> weights{};
            u64 weight = 1ull << 32;
            for (u32 gap = 0; gap <= kMaxPointGap; ++gap)
            {
                weights[gap] = static_cast<u32>(std::max<u64>(1, weight >> 16));
                weight = (weight * kStep) >> 32;
            }
            return weights;
        }
        constexpr auto kWeight = MakeWeights();
        static_assert(kWeight[0] == 1u << 16 && kWeight[8] == 1u << 15, "eight utility points halve the choice weight");

        struct EconomyParameters
        {
            u32 BaseDailyCandidates = 0;
            u32 SeasonPassCandidates = 0;
            u32 BeginnerSharePercent = 35;
            u32 IntermediateSharePercent = 40;
            i32 NoVisitUtility = 12;
            i32 BaseVisitUtility = 18;
            i32 MatchedTerrainUtility = 10;
            u32 CapacityReferenceRidersPerHour = 600;
            i32 CapacityUtilityMax = 16;
            u32 DailyNoisePoints = 0;
            u32 SatisfiedReturnThreshold = 650;
            u32 ReturnRateBasisPoints = 0;
            u32 ReturnDailyVisitBasisPoints = 0;
            i32 ReturnLoyaltyUtility = 0;
            u32 SeasonPassDailyVisitBasisPoints = 0;
            u32 PriceMoodPenaltyPerReference = 0;
            i64 GoodSnowWaterMm = 100;
            i64 MinSkiableSnowWaterMm = 25;
            i32 PowderSnowUtility = 0;
            i32 ThinSnowPenalty = 0;
            f64 StormWindMetresPerSecond = 10.0;
            f64 ColdDayCelsius = -12.0;
            f64 RainTemperatureCelsius = 2.0;
            i32 BadWeatherPenalty = 0;
            i32 ClearWeatherBonus = 0;
            u32 WeekdayDemandBp = 10'000;
            u32 FridayDemandBp = 10'000;
            u32 SaturdayDemandBp = 10'000;
            u32 SundayDemandBp = 10'000;
            u32 EarlySeasonDemandBp = 10'000;
            u32 PeakSeasonDemandBp = 10'000;
            u32 SpringSeasonDemandBp = 10'000;
            Ledger::Money MaxStandardDebt = 0;
            Ledger::Money IlliquidityCashThreshold = 0;
            Ledger::Money SoftDistressCreditLimit = 0;
            u32 DistressGraceMonths = 1;
            u32 KnownLeastBp = 0;
            u32 WordPoorSatisfaction = 0;
            u32 WordGoodSatisfaction = 1'000;
            u32 WordOfMouthDays = 1;
            u32 WordOfMouthGuests = 1;
        };

        [[nodiscard]] std::optional<EconomyParameters> ReadEconomyModel(const ContentDatabase& content)
        {
            const TArray<const ContentDefinition*> models = content.GetDefinitions(Content::kEconomyModel);
            if (models.IsEmpty())
                return std::nullopt;
            const ContentDefinition& def = *models[0];
            EconomyParameters p;
            p.BaseDailyCandidates = static_cast<u32>(def.GetInteger("BaseDailyCandidates").value_or(0));
            p.SeasonPassCandidates = static_cast<u32>(def.GetInteger("SeasonPassCandidates").value_or(0));
            p.BeginnerSharePercent = static_cast<u32>(std::clamp<i64>(def.GetInteger("BeginnerSharePercent").value_or(35), 0, 100));
            p.IntermediateSharePercent = static_cast<u32>(
                std::clamp<i64>(def.GetInteger("IntermediateSharePercent").value_or(40), 0, 100 - static_cast<i64>(p.BeginnerSharePercent)));
            p.NoVisitUtility = static_cast<i32>(def.GetInteger("NoVisitUtility").value_or(0));
            p.BaseVisitUtility = static_cast<i32>(def.GetInteger("BaseVisitUtility").value_or(0));
            p.MatchedTerrainUtility = static_cast<i32>(def.GetInteger("MatchedTerrainUtility").value_or(0));
            p.CapacityReferenceRidersPerHour = static_cast<u32>(std::max<i64>(1, def.GetInteger("CapacityReferenceRidersPerHour").value_or(600)));
            p.CapacityUtilityMax = static_cast<i32>(def.GetInteger("CapacityUtilityMax").value_or(0));
            p.DailyNoisePoints = static_cast<u32>(std::max<i64>(0, def.GetInteger("DailyNoisePoints").value_or(0)));
            p.SatisfiedReturnThreshold = static_cast<u32>(std::clamp<i64>(def.GetInteger("SatisfiedReturnThreshold").value_or(650), 0, 1'000));
            p.ReturnRateBasisPoints = static_cast<u32>(std::clamp<i64>(def.GetInteger("ReturnRateBasisPoints").value_or(0), 0, 10'000));
            p.ReturnDailyVisitBasisPoints = static_cast<u32>(std::clamp<i64>(def.GetInteger("ReturnDailyVisitBasisPoints").value_or(0), 0, 10'000));
            p.ReturnLoyaltyUtility = static_cast<i32>(def.GetInteger("ReturnLoyaltyUtility").value_or(0));
            p.SeasonPassDailyVisitBasisPoints = static_cast<u32>(std::clamp<i64>(def.GetInteger("SeasonPassDailyVisitBasisPoints").value_or(0), 0, 10'000));
            p.PriceMoodPenaltyPerReference = static_cast<u32>(std::max<i64>(0, def.GetInteger("PriceMoodPenaltyPerReference").value_or(0)));
            p.GoodSnowWaterMm = std::max<i64>(1, def.GetInteger("GoodSnowWaterMm").value_or(100));
            p.MinSkiableSnowWaterMm = std::clamp<i64>(def.GetInteger("MinSkiableSnowWaterMm").value_or(25), 0, p.GoodSnowWaterMm);
            p.PowderSnowUtility = static_cast<i32>(def.GetInteger("PowderSnowUtility").value_or(0));
            p.ThinSnowPenalty = static_cast<i32>(def.GetInteger("ThinSnowPenalty").value_or(0));
            p.StormWindMetresPerSecond = def.GetNumber("StormWindMetresPerSecond").value_or(10.0);
            p.ColdDayCelsius = def.GetNumber("ColdDayCelsius").value_or(-12.0);
            p.RainTemperatureCelsius = def.GetNumber("RainTemperatureCelsius").value_or(2.0);
            p.BadWeatherPenalty = static_cast<i32>(def.GetInteger("BadWeatherPenalty").value_or(0));
            p.ClearWeatherBonus = static_cast<i32>(def.GetInteger("ClearWeatherBonus").value_or(0));
            p.WeekdayDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("WeekdayDemandBp").value_or(10'000)));
            p.FridayDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("FridayDemandBp").value_or(10'000)));
            p.SaturdayDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("SaturdayDemandBp").value_or(10'000)));
            p.SundayDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("SundayDemandBp").value_or(10'000)));
            p.EarlySeasonDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("EarlySeasonDemandBp").value_or(10'000)));
            p.PeakSeasonDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("PeakSeasonDemandBp").value_or(10'000)));
            p.SpringSeasonDemandBp = static_cast<u32>(std::max<i64>(0, def.GetInteger("SpringSeasonDemandBp").value_or(10'000)));
            p.MaxStandardDebt = def.GetInteger("MaxStandardDebt").value_or(0);
            p.IlliquidityCashThreshold = def.GetInteger("IlliquidityCashThreshold").value_or(0);
            p.SoftDistressCreditLimit = def.GetInteger("SoftDistressCreditLimit").value_or(0);
            p.KnownLeastBp = static_cast<u32>(std::clamp<i64>(def.GetInteger("KnownLeastBasisPoints").value_or(0), 0, 10'000));
            p.WordPoorSatisfaction = static_cast<u32>(std::clamp<i64>(def.GetInteger("WordPoorSatisfaction").value_or(0), 0, 999));
            p.WordGoodSatisfaction = static_cast<u32>(std::clamp<i64>(def.GetInteger("WordGoodSatisfaction").value_or(1'000), p.WordPoorSatisfaction + 1, 1'000));
            p.WordOfMouthDays = static_cast<u32>(std::max<i64>(1, def.GetInteger("WordOfMouthDays").value_or(1)));
            p.WordOfMouthGuests = static_cast<u32>(std::max<i64>(1, def.GetInteger("WordOfMouthGuests").value_or(1)));
            p.DistressGraceMonths = static_cast<u32>(std::max<i64>(0, def.GetInteger("DistressGraceMonths").value_or(1)));
            return p;
        }

        [[nodiscard]] Ledger::LedgerMonth CurrentMonth(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            const CalendarDate date = Calendar::DateOf(clock ? clock->State.Now : 0, clock ? Clock::ConfigOf(*clock) : CalendarConfig{});
            return { date.Year, date.Month };
        }

        [[nodiscard]] bool MonthClosePending(const Scene& scene)
        {
            const auto* clock = Clock::Find(scene);
            return clock && Clock::PendingMonthEnd(clock->State, Clock::ConfigOf(*clock)) != Clock::kNever;
        }

        [[nodiscard]] std::string NameOf(const ContentDefinition& definition)
        {
            return std::string(definition.GetString("Name").value_or(definition.Id.ToView()));
        }

        [[nodiscard]] DistressMode ModeOf(const Component& economy) noexcept
        {
            return economy.DistressSetting == 0 ? DistressMode::Off : DistressMode::Soft;
        }

        [[nodiscard]] PassKind PassKindOf(const ContentDefinition& definition) noexcept
        {
            return definition.GetString("Kind").value_or("Day") == "Season" ? PassKind::Season : PassKind::Day;
        }

        [[nodiscard]] const PassPriceRecord* FindPassRecord(const Component& economy, std::string_view productId)
        {
            const auto it = std::lower_bound(economy.Passes.begin(), economy.Passes.end(), productId,
                                             [](const PassPriceRecord& record, std::string_view key)
                                             { return record.ProductId.ToView() < key; });
            return it != economy.Passes.end() && it->ProductId.ToView() == productId ? &*it : nullptr;
        }

        [[nodiscard]] PassPriceRecord* TryEnsurePassRecord(Component& economy, std::string_view productId, Ledger::Money defaultPrice)
        {
            const auto it = std::lower_bound(economy.Passes.begin(), economy.Passes.end(), productId,
                                             [](const PassPriceRecord& record, std::string_view key)
                                             { return record.ProductId.ToView() < key; });
            if (it != economy.Passes.end() && it->ProductId.ToView() == productId)
                return &*it;
            if (static_cast<u32>(economy.Passes.Num()) >= kMaxPassOverrides)
                return nullptr;
            PassPriceRecord record;
            record.ProductId = FString(productId);
            record.Price = defaultPrice;
            const i32 index = static_cast<i32>(it - economy.Passes.begin());
            economy.Passes.Insert(std::move(record), index);
            return &economy.Passes[index];
        }

        [[nodiscard]] PassPriceRecord& EnsurePassRecord(Component& economy, std::string_view productId, Ledger::Money defaultPrice)
        {
            const auto it = std::lower_bound(economy.Passes.begin(), economy.Passes.end(), productId,
                                             [](const PassPriceRecord& record, std::string_view key)
                                             { return record.ProductId.ToView() < key; });
            if (it != economy.Passes.end() && it->ProductId.ToView() == productId)
                return *it;
            PassPriceRecord record;
            record.ProductId = FString(productId);
            record.Price = defaultPrice;
            const i32 index = static_cast<i32>(it - economy.Passes.begin());
            economy.Passes.Insert(std::move(record), index);
            return economy.Passes[index];
        }

        [[nodiscard]] const LoanRecord* FindLoanRecord(const Component& economy, u64 loanId)
        {
            const auto it = std::lower_bound(economy.Loans.begin(), economy.Loans.end(), loanId,
                                             [](const LoanRecord& record, u64 key)
                                             { return record.LoanId < key; });
            return it != economy.Loans.end() && it->LoanId == loanId ? &*it : nullptr;
        }

        [[nodiscard]] i32 FindLoanIndex(const Component& economy, u64 loanId)
        {
            const auto it = std::lower_bound(economy.Loans.begin(), economy.Loans.end(), loanId,
                                             [](const LoanRecord& record, u64 key)
                                             { return record.LoanId < key; });
            return it != economy.Loans.end() && it->LoanId == loanId ? static_cast<i32>(it - economy.Loans.begin()) : -1;
        }

        [[nodiscard]] bool HasOverdueLoan(const Component& economy) noexcept
        {
            for (const LoanRecord& loan : economy.Loans)
            {
                if (loan.Principal > 0 && loan.MonthsElapsed >= loan.TermMonths)
                    return true;
            }
            return false;
        }

        [[nodiscard]] const ContentDefinition* PrimaryPassOfKind(const ContentDatabase& content, PassKind kind)
        {
            const TArray<const ContentDefinition*> passes = content.GetDefinitions(Content::kPassProduct);
            for (const ContentDefinition* def : passes)
            {
                if (def && PassKindOf(*def) == kind)
                    return def;
            }
            return nullptr;
        }

        // Slots to keep free in `economy.Passes` so primary day and season pass sales
        // can always record their daily counters without exceeding kMaxPassOverrides.
        [[nodiscard]] u32 MissingPrimaryPassSlots(const ContentDatabase& content, const Component& economy, std::string_view incomingId)
        {
            u32 reserved = 0;
            for (const PassKind kind : { PassKind::Day, PassKind::Season })
            {
                if (const ContentDefinition* primary = PrimaryPassOfKind(content, kind))
                {
                    const std::string_view id = primary->Id.ToView();
                    if (id != incomingId && !FindPassRecord(economy, id))
                        ++reserved;
                }
            }
            return reserved;
        }

        [[nodiscard]] Ledger::Money EffectivePriceFrom(const Component* economy, const ContentDefinition& passDef)
        {
            if (economy)
            {
                if (const PassPriceRecord* record = FindPassRecord(*economy, passDef.Id.ToView()); record && record->HasCustomPrice)
                    return record->Price;
            }
            return passDef.GetInteger("DefaultPrice").value_or(0);
        }

        [[nodiscard]] Ledger::Money ReferencePriceFrom(const ContentDefinition& passDef)
        {
            const Ledger::Money defaultPrice = passDef.GetInteger("DefaultPrice").value_or(0);
            return passDef.GetInteger("ReferencePrice").value_or(defaultPrice);
        }

        // Exact floor(a * b / d) and (a * b) % d for 0 <= a < d and d > 0, never overflowing u64.
        constexpr void MulDivRemU64(u64 a, u64 b, u64 d, u64& outQuot, u64& outRem) noexcept
        {
            if (a == 0 || b == 0)
            {
                outQuot = 0;
                outRem = 0;
                return;
            }
            if (a <= std::numeric_limits<u64>::max() / b)
            {
                const u64 prod = a * b;
                outQuot = prod / d;
                outRem = prod % d;
                return;
            }
            u64 quot = 0;
            u64 rem = 0;
            for (int bit = 63; bit >= 0; --bit)
            {
                quot <<= 1;
                if (rem >= d - rem)
                {
                    rem -= (d - rem);
                    ++quot;
                }
                else
                {
                    rem <<= 1;
                }
                if (((b >> bit) & 1ull) != 0)
                {
                    if (rem >= d - a)
                    {
                        rem -= (d - a);
                        ++quot;
                    }
                    else
                    {
                        rem += a;
                    }
                }
            }
            outQuot = quot;
            outRem = rem;
        }

        // Deterministic multi-bucket error-diffusion apportionment of `total` across 3
        // buckets proportionally to `weights` with carried zero-sum credit: conserves
        // `total` exactly every day (when sum(weights) > 0), never allocates to a
        // zero-weight bucket, and rotates fractional allocations across days so small
        // or sparse pools reflect `weights` over time.
        [[nodiscard]] std::array<u64, 3> ApportionPoolWithCredit(u64 total, const std::array<u64, 3>& weights,
                                                                 std::array<i64, 3>& credit) noexcept
        {
            std::array<u64, 3> result{};
            const u64 weightSum = weights[0] + weights[1] + weights[2];
            if (weightSum == 0)
            {
                credit = {};
                return result;
            }
            if (total == 0)
                return result;

            const i64 wSigned = static_cast<i64>(weightSum);
            bool validCredit = (credit[0] + credit[1] + credit[2] == 0);
            for (u32 i = 0; i < 3 && validCredit; ++i)
            {
                if (weights[i] == 0 && credit[i] != 0)
                    validCredit = false;
                if (credit[i] <= -wSigned || credit[i] >= wSigned)
                    validCredit = false;
            }
            if (!validCredit)
                credit = {};

            const u64 q = total / weightSum;
            const u64 r = total % weightSum;
            std::array<i64, 3> remainders{};
            u64 assigned = 0;
            for (u32 i = 0; i < 3; ++i)
            {
                if (weights[i] == 0)
                    continue;
                u64 extra = 0;
                u64 remU = 0;
                MulDivRemU64(r, weights[i], weightSum, extra, remU);
                i64 combinedRem = credit[i] + static_cast<i64>(remU);
                if (combinedRem >= wSigned)
                {
                    ++extra;
                    combinedRem -= wSigned;
                }
                else if (combinedRem < 0 && extra > 0)
                {
                    --extra;
                    combinedRem += wSigned;
                }
                result[i] = q * weights[i] + extra;
                remainders[i] = combinedRem;
                assigned += result[i];
            }

            u64 leftover = total - assigned;
            std::array<bool, 3> used{};
            while (leftover > 0)
            {
                i32 best = -1;
                for (u32 i = 0; i < 3; ++i)
                {
                    if (used[i] || weights[i] == 0)
                        continue;
                    if (best < 0 ||
                        remainders[i] > remainders[static_cast<u32>(best)] ||
                        (remainders[i] == remainders[static_cast<u32>(best)] && weights[i] > weights[static_cast<u32>(best)]))
                    {
                        best = static_cast<i32>(i);
                    }
                }
                if (best < 0)
                    break;
                ++result[static_cast<u32>(best)];
                remainders[static_cast<u32>(best)] -= wSigned;
                used[static_cast<u32>(best)] = true;
                --leftover;
            }
            credit = remainders;
            return result;
        }

        [[nodiscard]] bool ValidTierCredit(const std::array<i64, 3>& credit) noexcept
        {
            constexpr i64 kMaxTierCredit = 1'000'000'000;
            for (const i64 c : credit)
            {
                if (c < -kMaxTierCredit || c > kMaxTierCredit)
                    return false;
            }
            return credit[0] + credit[1] + credit[2] == 0;
        }

        // Exact routing-tier population weights (tiers 1..3) derived from the configured
        // ability-band shares via Guests::TierOf so demand and guest routing agree.
        [[nodiscard]] std::array<u64, 3> TierWeightsFromBandShares(const std::array<u32, 3>& sharesPercent)
        {
            std::array<u64, 3> bandWidths{};
            std::array<std::array<u64, 3>, 3> counts{};
            for (u32 b = 0; b < 3; ++b)
            {
                const u32 lo = Guests::Tuning::kSkillBands[b];
                const u32 hi = Guests::Tuning::kSkillBands[b + 1];
                bandWidths[b] = hi - lo;
                for (u32 s = lo; s < hi; ++s)
                {
                    const u32 t = std::clamp(Guests::TierOf(s), 1u, 3u) - 1;
                    ++counts[b][t];
                }
            }
            std::array<u64, 3> weights{};
            for (u32 b = 0; b < 3; ++b)
            {
                if (sharesPercent[b] == 0)
                    continue;
                u64 scale = sharesPercent[b];
                for (u32 other = 0; other < 3; ++other)
                {
                    if (other != b)
                        scale *= bandWidths[other];
                }
                for (u32 t = 0; t < 3; ++t)
                    weights[t] += scale * counts[b][t];
            }
            if (const u64 g = std::gcd(weights[0], std::gcd(weights[1], weights[2])); g > 1)
            {
                for (u64& w : weights)
                    w /= g;
            }
            return weights;
        }

        // Slowest skiing factor (per mille) of any guest in `tier`, matching Guests::GetsHome.
        [[nodiscard]] u64 SlowestFactorForTier(u32 tier) noexcept
        {
            const u32 clamped = std::clamp(tier, 1u, 3u);
            const u32 challenge = Guests::Tuning::kRankChallenge[clamped];
            const u32 least = clamped == 1 || challenge < Guests::Tuning::kSafetyMargin ? 0u : challenge - Guests::Tuning::kSafetyMargin;
            return static_cast<u64>(Guests::Tuning::kSlowest) - static_cast<u64>(least) * Guests::Tuning::kSpeedSlope / 1'000;
        }

        // Latest admission instant at `homeDense` from which a guest of `tier` can still ski
        // to `liftIndex`, board before `closeAt`, ride up, and return home with kReturnMarginSeconds.
        [[nodiscard]] std::optional<u64> LiftLatestFeasibleArrival(const Scene& scene, const Guests::RoutingCache& routing,
                                                                   const KestrelLiftsComponent* liftsComp, u32 tier,
                                                                   u32 homeIndex, u32 homeDense, u32 liftIndex, u64 closeAt)
        {
            const Guests::RoutingLift& rLift = routing.Lifts[static_cast<i32>(liftIndex)];
            if (rLift.TopRanks[tier - 1] == 0)
                return std::nullopt;
            const u32 ski = Guests::SkiToLift(routing, tier, liftIndex, homeDense);
            if (ski == Guests::kUnreachable)
                return std::nullopt;
            // What of it is on foot takes everybody as long, and how little they like to carry the skis takes no time.
            const Guests::FootShare onFoot = Guests::FootToLift(routing, tier, liftIndex, homeDense);
            const u64 onSkis = static_cast<u64>(ski) - onFoot.Seconds - static_cast<u64>(onFoot.Carried) * Guests::Tuning::kFootReluctance;
            const u64 skiSeconds = onFoot.Seconds + std::max<u64>(1, onSkis * SlowestFactorForTier(tier) / 1'000);
            // When skiing from home to the bottom station, the arrival decision at the bottom station
            // still runs SpeedTravel(guest, 0) == 1 against `arrive < closeAt`, so arrival must be <= closeAt - 2.
            const u64 boardMargin = ski > 0 ? 1u : 0u;
            if (closeAt <= skiSeconds + boardMargin)
                return std::nullopt;
            u64 latest = closeAt - 1 - skiSeconds - boardMargin;

            const i64 slack = Guests::HomeSlackOf(routing, tier, homeIndex, rLift.Top);
            if (slack == Guests::kNoWayHome)
                return std::nullopt;
            if (slack > 0)
            {
                const Lifts::Lift* liftRec = liftsComp ? Lifts::FindLift(*liftsComp, rLift.Id) : nullptr;
                const u64 wait = !liftRec                    ? 0
                                 : rLift.Bottom == homeDense ? Lifts::WaitEstimateSeconds(scene, *liftRec)
                                                             : Lifts::AverageWaitSecondsToday(*liftRec);
                const u64 needed = skiSeconds + wait + rLift.Ride + static_cast<u64>(slack) + Guests::Tuning::kReturnMarginSeconds;
                if (closeAt < needed)
                    return std::nullopt;
                latest = std::min(latest, closeAt - needed);
            }
            return latest;
        }

        [[nodiscard]] bool RecoveredFromRestructuring(const Ledger::BalanceSheet& sheet, bool overdue) noexcept
        {
            // Exiting restructuring requires non-negative cash, no overdue matured debt,
            // and either non-negative equity or zero remaining loans, so borrowing
            // emergency cash while insolvent cannot immediately unfreeze standard loans.
            return sheet.Cash >= 0 && !overdue && (sheet.TotalEquity >= 0 || sheet.Loans == 0);
        }

        struct EffectiveDistressState
        {
            DistressStage Stage = DistressStage::Healthy;
            u32 ConsecutiveMonths = 0;
        };

        // Live distress stage and consecutive-month count shared by ValidateDrawLoan,
        // RefreshDistressRecovery, and Kestrel.Demand publication so stored state,
        // the published pair, and loan-command rules never disagree after cash changes.
        [[nodiscard]] EffectiveDistressState EffectiveDistress(const Scene& scene, const Component& economy)
        {
            if (ModeOf(economy) == DistressMode::Off)
                return { DistressStage::Healthy, 0 };
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
            if (!book)
                return { DistressStage::Healthy, 0 };
            const Ledger::BalanceSheet sheet = Ledger::GetBalanceSheet(*book);
            const bool overdue = HasOverdueLoan(economy);
            if (economy.Stage == DistressStage::Restructuring)
            {
                if (RecoveredFromRestructuring(sheet, overdue))
                    return { DistressStage::Healthy, 0 };
                return { DistressStage::Restructuring, economy.ConsecutiveDistressMonths };
            }
            if (sheet.Cash < 0 || overdue)
                return { DistressStage::Illiquid, economy.ConsecutiveDistressMonths };
            return { DistressStage::Healthy, 0 };
        }

        // Refreshes stored distress state after ledger postings that may restore
        // liquidity or solvency, applying the same recovery predicate as
        // EffectiveDistress / RefreshDistressInstant without escalating distress.
        void RefreshDistressRecovery(const Scene& scene, Component& economy)
        {
            const DistressStage priorStage = economy.Stage;
            const u32 priorMonths = economy.ConsecutiveDistressMonths;
            if (ModeOf(economy) == DistressMode::Off)
            {
                economy.Stage = DistressStage::Healthy;
                economy.ConsecutiveDistressMonths = 0;
            }
            else if (const auto* ledger = Ledger::Find(scene); ledger && Ledger::FindBook(*ledger, kBook))
            {
                if (EffectiveDistress(scene, economy).Stage == DistressStage::Healthy)
                {
                    economy.Stage = DistressStage::Healthy;
                    economy.ConsecutiveDistressMonths = 0;
                }
            }
            if (economy.Stage != priorStage || economy.ConsecutiveDistressMonths != priorMonths)
                ++economy.Revision;
        }

        // Updates distress stage after an instant cash or mode change (not a month close).
        void RefreshDistressInstant(Scene& scene, Component& economy, const EconomyParameters* model)
        {
            const DistressStage priorStage = economy.Stage;
            if (ModeOf(economy) == DistressMode::Off)
            {
                economy.Stage = DistressStage::Healthy;
                economy.ConsecutiveDistressMonths = 0;
                return;
            }
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
            if (!book)
            {
                economy.Stage = DistressStage::Healthy;
                return;
            }
            const Ledger::BalanceSheet sheet = Ledger::GetBalanceSheet(*book);
            const bool overdue = HasOverdueLoan(economy);
            if (economy.Stage == DistressStage::Restructuring)
            {
                if (RecoveredFromRestructuring(sheet, overdue))
                {
                    economy.Stage = DistressStage::Healthy;
                    economy.ConsecutiveDistressMonths = 0;
                }
                return;
            }
            if (sheet.Cash < 0 || overdue)
            {
                const Ledger::Money threshold = model ? model->IlliquidityCashThreshold : 0;
                if (overdue && sheet.Cash <= 0 && sheet.TotalEquity < 0)
                    economy.Stage = DistressStage::Restructuring;
                else if (threshold > 0 && sheet.Cash <= -threshold && sheet.TotalEquity < 0 && economy.ConsecutiveDistressMonths > 0)
                    economy.Stage = DistressStage::Restructuring;
                else
                    economy.Stage = DistressStage::Illiquid;
            }
            else
            {
                economy.Stage = DistressStage::Healthy;
                economy.ConsecutiveDistressMonths = 0;
            }

            if (priorStage != DistressStage::Restructuring && economy.Stage == DistressStage::Restructuring)
            {
                if (auto* clock = Clock::Find(scene))
                    (void)Clock::RaiseAlert(clock->State, kDistressRestructuringAlertCode, static_cast<u64>(CurrentMonth(scene).ToIndex()));
            }
        }

        void RetrySeasonRevenue(Scene& scene, Component& economy, u64 at, const CalendarConfig& config)
        {
            if (economy.UnpostedSeasonRevenue <= 0 || MonthClosePending(scene))
                return;
            auto* ledger = Ledger::Find(scene);
            if (!ledger)
                return;
            const CalendarDate date = Calendar::DateOf(at, config);
            const Ledger::LedgerMonth targetMonth = economy.UnpostedSeasonRevenueMonthIndex >= 0
                                                        ? Ledger::LedgerMonth::FromIndex(economy.UnpostedSeasonRevenueMonthIndex)
                                                        : Ledger::LedgerMonth{ date.Year, date.Month };
            const auto error = Ledger::RecordRevenue(*ledger, kBook, targetMonth,
                                                     Ledger::RevenueCategory::PassSales, economy.UnpostedSeasonRevenue);
            if (error == Ledger::PostingError::None)
            {
                economy.UnpostedSeasonRevenue = 0;
                economy.UnpostedSeasonRevenueMonthIndex = -1;
                economy.RevenueErrorReported = false;
                RefreshDistressRecovery(scene, economy);
                ++economy.Revision;
            }
            else if (!std::exchange(economy.RevenueErrorReported, true))
            {
                OLO_WARN("[Kestrel.Economy] Season-pass revenue of {} minor units was not posted ({}); it stays queued.",
                         economy.UnpostedSeasonRevenue, Ledger::Describe(error));
            }
        }

        [[nodiscard]] u32 WeekdayMultiplierBp(const CalendarDate& date, const EconomyParameters& model) noexcept
        {
            const i64 days = Calendar::DaysFromCivil(date.Year, date.Month, date.Day);
            const i64 dow = ((days % 7) + 7 + 4) % 7; // 0 = Sun, 1..4 = Mon..Thu, 5 = Fri, 6 = Sat
            if (dow == 0)
                return model.SundayDemandBp;
            if (dow == 6)
                return model.SaturdayDemandBp;
            if (dow == 5)
                return model.FridayDemandBp;
            return model.WeekdayDemandBp;
        }

        [[nodiscard]] u32 SeasonMultiplierBp(const CalendarDate& date, const CalendarConfig& config, const EconomyParameters& model) noexcept
        {
            if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                return 0;
            if (date.Month == 1 || date.Month == 2)
                return model.PeakSeasonDemandBp;
            if (date.Month >= 3 && date.Month <= 6)
                return model.SpringSeasonDemandBp;
            return model.EarlySeasonDemandBp;
        }

        // The content's pool for the slice valley, scaled to this map's market: those of it who
        // have heard of the resort (#2293).
        [[nodiscard]] u64 MarketSize(const Component& economy, u32 candidates) noexcept
        {
            // To the nearest, so a market of one still has its one.
            constexpr u64 kWhole = 100 * 10'000;
            return (static_cast<u64>(candidates) * economy.MarketPercent * economy.KnownBasisPoints + kWhole / 2) / kWhole;
        }

        [[nodiscard]] i32 EvaluateSnowModifier(const Scene& scene, const EconomyParameters& model) noexcept
        {
            const Snow::Field* field = Snow::Find(scene);
            if (!field)
                return 0;
            const i64 res = field->Grid.Resolution();
            if (res <= 0)
                return 0;
            const i64 sweMm = field->Grid.IntegratedMass() / (res * res * 1'000);
            if (sweMm < model.MinSkiableSnowWaterMm)
            {
                const i64 deficit = model.MinSkiableSnowWaterMm - std::max<i64>(0, sweMm);
                return -static_cast<i32>(deficit * model.ThinSnowPenalty / std::max<i64>(1, model.MinSkiableSnowWaterMm));
            }
            if (model.GoodSnowWaterMm <= model.MinSkiableSnowWaterMm)
                return model.PowderSnowUtility;
            const i64 clamped = std::min<i64>(sweMm, model.GoodSnowWaterMm);
            const i64 excess = clamped - model.MinSkiableSnowWaterMm;
            const i64 span = model.GoodSnowWaterMm - model.MinSkiableSnowWaterMm;
            return static_cast<i32>(excess * model.PowderSnowUtility / span);
        }

        [[nodiscard]] i32 EvaluateWeatherModifier(const Scene& scene, const EconomyParameters& model) noexcept
        {
            const KestrelWeatherComponent* weather = Weather::Find(scene);
            if (!weather || weather->DayStart == kNoWeatherDay)
                return 0;
            const auto& station = weather->Today.Station;
            const auto& summit = weather->Today.Summit;
            if (!std::isfinite(station.TemperatureC) || !std::isfinite(station.PrecipitationMm) ||
                !std::isfinite(station.WindMetresPerSecond) || !std::isfinite(station.CloudFraction) ||
                !std::isfinite(summit.WindMetresPerSecond))
                return 0;

            const bool stormWind = static_cast<f64>(station.WindMetresPerSecond) >= model.StormWindMetresPerSecond ||
                                   static_cast<f64>(summit.WindMetresPerSecond) >= model.StormWindMetresPerSecond;
            const bool rain = station.PrecipitationMm > 0.5f && static_cast<f64>(station.TemperatureC) >= model.RainTemperatureCelsius;
            const bool bitterCold = static_cast<f64>(station.TemperatureC) <= model.ColdDayCelsius;

            i32 points = 0;
            if (stormWind)
                points -= model.BadWeatherPenalty;
            if (rain)
                points -= model.BadWeatherPenalty;
            else if (bitterCold)
                points -= model.BadWeatherPenalty / 2;

            if (!stormWind && !rain && !bitterCold && station.PrecipitationMm <= 0.1f && station.CloudFraction <= 0.35f)
                points += model.ClearWeatherBonus;
            return points;
        }

        struct BandOffer
        {
            bool Open = false;
            bool MatchedPreference = false;
            u64 ServedCapacityPerHour = 0;
            u32 AverageWaitSeconds = 0;
            u64 PrimaryAccessNode = 0;
            u64 FeasibleWindowTo = 0;
        };

        // Evaluates the open resort offer for routing tier `tierIndex + 1` (1..3, matching
        // Guests::TierOf) from the piste network and running lifts only. Never reads any star rating (G-03).
        [[nodiscard]] BandOffer EvaluateBandOffer(const Scene& scene, const ContentDatabase& content,
                                                  const Guests::RoutingCache& routing, const CalendarConfig& config,
                                                  u64 overlapFrom, u64 overlapTo, u32 tierIndex, u32 dayRotation,
                                                  TArray<u8>& served)
        {
            BandOffer offer;
            if (routing.Homes.IsEmpty() || routing.Lifts.IsEmpty() || overlapFrom >= overlapTo)
                return offer;

            const u32 tier = tierIndex + 1;
            const u32 preferredRank = tier;
            const u64 closeAt = overlapFrom - overlapFrom % kSecondsPerDay + config.LiftsCloseSecond;
            const KestrelLiftsComponent* liftsComp = Lifts::Find(scene);
            // In the start valley a visitor decides at home and still has the whole way in before it (#2209).
            const auto* valley = Arrival::Of(scene);
            const auto* network = PisteNetwork::Find(scene);
            const auto wayIn = [&](u32 homeDense) -> std::optional<u64>
            {
                if (!valley)
                    return 0;
                const u64 id = routing.NodeIds[static_cast<i32>(homeDense)];
                if (!network || !network->GetNodes().contains(id))
                    return std::nullopt;
                const auto walk = Arrival::WalkSeconds(*valley, Arrival::Places::kStop, network->GetNodes().at(id).Position);
                return walk ? std::optional<u64>(Arrival::LongestWayIn(*walk)) : std::nullopt;
            };

            struct ValidHome
            {
                u64 NodeId = 0;
                u64 LatestArrival = 0;
            };
            TArray<ValidHome> validHomes;
            u64 waitSum = 0;
            u32 liftCount = 0;
            const i32 homeTotal = routing.Homes.Num();
            const i32 liftTotal = routing.Lifts.Num();

            for (i32 h = 0; h < homeTotal; ++h)
            {
                const u32 homeDense = routing.Homes[h];
                const auto before = wayIn(homeDense);
                if (!before)
                    continue;
                std::optional<u64> homeLatest;
                for (i32 l = 0; l < liftTotal; ++l)
                {
                    const auto latest = LiftLatestFeasibleArrival(scene, routing, liftsComp, tier, Guests::HomeSlot(routing, homeDense),
                                                                  homeDense, static_cast<u32>(l), closeAt);
                    if (!latest || *latest < overlapFrom + *before)
                        continue;

                    homeLatest = homeLatest ? std::max(*homeLatest, *latest - *before) : *latest - *before;
                    const u8 ranks = routing.Lifts[l].TopRanks[tier - 1];
                    if ((ranks & (1u << preferredRank)) != 0)
                        offer.MatchedPreference = true;
                }
                if (homeLatest)
                    validHomes.Add({ routing.NodeIds[static_cast<i32>(homeDense)], *homeLatest });
            }

            if (validHomes.IsEmpty())
                return offer;

            // Sum unique running lifts that serve this tier from at least one valid home.
            for (i32 l = 0; l < liftTotal; ++l)
            {
                const Guests::RoutingLift& rLift = routing.Lifts[l];
                if (rLift.TopRanks[tier - 1] == 0)
                    continue;
                bool reachableAndSafe = false;
                for (i32 h = 0; h < homeTotal && !reachableAndSafe; ++h)
                {
                    const u32 homeDense = routing.Homes[h];
                    const auto before = wayIn(homeDense);
                    const auto latest = LiftLatestFeasibleArrival(scene, routing, liftsComp, tier, Guests::HomeSlot(routing, homeDense),
                                                                  homeDense, static_cast<u32>(l), closeAt);
                    reachableAndSafe = before && latest && *latest >= overlapFrom + *before;
                }
                if (!reachableAndSafe)
                    continue;
                served[l] = 1;

                u32 capacity = 300;
                if (liftsComp)
                {
                    if (const Lifts::Lift* lift = Lifts::FindLift(*liftsComp, rLift.Id))
                    {
                        if (const ContentDefinition* def = content.Find(lift->Type.ToView()))
                        {
                            if (const auto machine = Lifts::MachineOf(*def))
                                capacity = Lifts::MachineCapacityPerHour(*machine);
                        }
                        waitSum += Lifts::AverageWaitSecondsToday(*lift);
                    }
                }
                offer.ServedCapacityPerHour += capacity;
                ++liftCount;
            }

            const ValidHome chosenHome = validHomes[static_cast<i32>((dayRotation + tierIndex) % static_cast<u32>(validHomes.Num()))];
            offer.Open = liftCount > 0;
            offer.AverageWaitSeconds = liftCount > 0 ? static_cast<u32>(waitSum / liftCount) : 0;
            offer.PrimaryAccessNode = chosenHome.NodeId;
            offer.FeasibleWindowTo = std::min(overlapTo, chosenHome.LatestArrival + 1);
            return offer;
        }

        [[nodiscard]] std::array<u32, 3> AbilitySharesOf(const EconomyParameters& model) noexcept
        {
            return { model.BeginnerSharePercent, model.IntermediateSharePercent, 100 - model.BeginnerSharePercent - model.IntermediateSharePercent };
        }

        // The offer to each tier, and how many guests a day the lifts that serve any of them keep moving.
        struct Offers
        {
            std::array<BandOffer, 3> Bands;
            u64 GuestsADay = 0;
        };

        [[nodiscard]] Offers EvaluateOffers(const Scene& scene, const ContentDatabase& content, const EconomyParameters& model,
                                            const Guests::RoutingCache& routing, const CalendarConfig& config, u64 from, u64 to)
        {
            Offers offers;
            TArray<u8> served;
            served.Init(0, routing.Lifts.Num());
            const u32 dayRotation = static_cast<u32>(from / kSecondsPerDay);
            for (u32 t = 0; t < 3; ++t)
                offers.Bands[t] = EvaluateBandOffer(scene, content, routing, config, from, to, t, dayRotation, served);
            const KestrelLiftsComponent* lifts = Lifts::Find(scene);
            for (i32 l = 0; lifts && l < served.Num(); ++l)
            {
                const Lifts::Lift* lift = served[l] != 0 ? Lifts::FindLift(*lifts, routing.Lifts[l].Id) : nullptr;
                const ContentDefinition* type = lift ? content.Find(lift->Type.ToView()) : nullptr;
                auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
                if (!machine)
                    continue;
                if (!lifts->LoadingDisruption)
                    machine->LoadingPercent = { 100, 100, 100 };
                offers.GuestsADay += Guests::GuestsADay(*machine, lift->LengthMetres, AbilitySharesOf(model));
            }
            return offers;
        }

        [[nodiscard]] i32 BandTerrainUtility(const BandOffer& offer, const EconomyParameters& model, i32 dailyNoise) noexcept
        {
            i32 utility = model.BaseVisitUtility + dailyNoise;
            if (offer.MatchedPreference)
                utility += model.MatchedTerrainUtility;
            const i64 capPoints = static_cast<i64>(offer.ServedCapacityPerHour) * model.CapacityUtilityMax /
                                  std::max<i64>(1, model.CapacityReferenceRidersPerHour);
            utility += static_cast<i32>(std::clamp<i64>(capPoints, 0, std::max<i32>(0, model.CapacityUtilityMax)));
            // Posted lift waits deter new arrivals modestly when queues build up (G-08).
            utility -= static_cast<i32>(std::min<u32>(offer.AverageWaitSeconds / 180, 20));
            return utility;
        }

        // The share of each tier's people who would come, in basis points: of the region, of those
        // who return, and of the season-pass holders, whose pass is paid.
        struct Interest
        {
            std::array<u32, 3> Regional{};
            std::array<u32, 3> Returning{};
            std::array<u32, 3> Holders{};
        };

        // `conditions`: the snow's and the weather's points. Without a day pass on sale
        // (`pricePoints` empty) only holders come.
        [[nodiscard]] Interest InterestIn(const Offers& offers, const EconomyParameters& model, i32 noise, i32 conditions, std::optional<i32> pricePoints)
        {
            Interest interest;
            for (u32 t = 0; t < 3; ++t)
            {
                if (!offers.Bands[t].Open)
                    continue;
                const i32 resort = BandTerrainUtility(offers.Bands[t], model, noise) + conditions;
                interest.Holders[t] = VisitShareBasisPoints(resort, model.NoVisitUtility);
                if (!pricePoints)
                    continue;
                interest.Regional[t] = VisitShareBasisPoints(resort + *pricePoints, model.NoVisitUtility);
                interest.Returning[t] = VisitShareBasisPoints(resort + *pricePoints + model.ReturnLoyaltyUtility, model.NoVisitUtility);
            }
            return interest;
        }

        [[nodiscard]] u64 Wanting(const std::array<u64, 3>& people, const std::array<u32, 3>& shareBp) noexcept
        {
            u64 wanting = 0;
            for (u32 t = 0; t < 3; ++t)
                wanting += people[t] / 10'000 * shareBp[t] + people[t] % 10'000 * shareBp[t] / 10'000;
            return wanting;
        }

        struct DayPoolSliceContext
        {
            Scene& World;
            Component& Economy;
            const ContentDefinition* DayPassDef = nullptr;
            const BandOffer& Offer;
            u32 Tier = 1;
            std::array<u32, 3> BandSharesPercent{ 35, 40, 25 };
            Ledger::Money DayPrice = 0;
            Ledger::Money DayRefPrice = 0;
            u32 PriceMoodPenaltyPerReference = 0;
            u64 OverlapFrom = 0;
            u64 WindowLen = 1;
            u64 Dt = 0;
            i32 AccountingMonthIndex = -1;
        };

        void AdmitDayPoolSlice(const DayPoolSliceContext& ctx, u64 dailyCount, u32 shareBp,
                               u64& candCredit, u64& visCredit, bool returning)
        {
            // Counts stay 64-bit: one tick can span the whole arrival window, and the
            // largest market sends 25 billion through it.
            candCredit += dailyCount * ctx.Dt;
            const u64 candidatesNow = candCredit / ctx.WindowLen;
            candCredit %= ctx.WindowLen;
            if (candidatesNow == 0)
                return;

            u64 travelersNow = 0;
            if (shareBp > 0)
            {
                visCredit += candidatesNow * shareBp;
                travelersNow = std::min(candidatesNow, visCredit / 10'000);
                visCredit %= 10'000;
            }

            u32 admitted = 0;
            if (travelersNow > 0 && ctx.Offer.Open && ctx.Offer.FeasibleWindowTo > ctx.OverlapFrom)
            {
                KestrelRng& guestRng = Simulation::Rng(ctx.World, RngDomain::Guests);
                Guests::DemandArrivalBatch batch;
                batch.AccessNode = ctx.Offer.PrimaryAccessNode;
                batch.Tier = ctx.Tier;
                batch.BandSharesPercent = ctx.BandSharesPercent;
                batch.Count = travelersNow;
                batch.SeasonPassHolder = false;
                batch.DayPassPrice = ctx.DayPrice;
                batch.ReferenceDayPrice = ctx.DayRefPrice;
                batch.PriceMoodPenaltyPerReference = ctx.PriceMoodPenaltyPerReference;
                batch.WindowFrom = ctx.OverlapFrom;
                batch.WindowTo = ctx.Offer.FeasibleWindowTo;
                batch.AccountingMonthIndex = ctx.AccountingMonthIndex;
                batch.Stations = &ctx.Economy.Routing;
                const Guests::DemandArrivalResult res = Guests::AdmitDemandVisitors(ctx.World, guestRng, batch);
                admitted = res.Admitted;
                if (ctx.DayPassDef && admitted > 0)
                {
                    const Ledger::Money defaultDayPrice = ctx.DayPassDef->GetInteger("DefaultPrice").value_or(0);
                    if (PassPriceRecord* record = TryEnsurePassRecord(ctx.Economy, ctx.DayPassDef->Id.ToView(), defaultDayPrice))
                    {
                        record->SoldToday += admitted;
                        record->RevenueToday += res.Revenue;
                    }
                }
            }

            ctx.Economy.CandidatesToday += candidatesNow;
            ctx.Economy.VisitingToday += admitted;
            ctx.Economy.ChoseNotToVisitToday += (candidatesNow - admitted);
            if (ctx.DayPassDef)
            {
                ctx.Economy.DayPassAskedToday += candidatesNow;
                ctx.Economy.DayPassAskedSum += static_cast<Ledger::Money>(candidatesNow) * ctx.DayPrice;
            }
            if (returning)
                ctx.Economy.ReturningVisitorsToday += admitted;
        }

        // ── Clock callbacks ─────────────────────────────────────────────────

        // The part of a day visitors decide to come in: the three hours from the lifts'
        // opening. In the start valley it begins earlier, with those who take the first
        // coach (#2209), and ends at the same second.
        struct Window
        {
            u64 From = 0;
            u64 To = 0;
        };

        Window ArrivalWindow(const Scene& scene, const CalendarConfig& config, u64 dayStart)
        {
            const u64 open = dayStart + config.LiftsOpenSecond;
            Window window{ open, std::min(dayStart + config.LiftsCloseSecond, open + Guests::Tuning::kArrivalWindowSeconds) };
            if (window.To > window.From && Arrival::Of(scene))
                window.From = dayStart + Arrival::DecidingFrom(config);
            return window;
        }

        u64 NextTick(const Scene& scene, const CalendarConfig& config, const ClockState&, u64 from)
        {
            const Component* economy = Find(scene);
            if (!economy)
                return Clock::kNever;
            if (economy->UnpostedSeasonRevenue > 0)
                return from;

            u64 dayStart = from - from % kSecondsPerDay;
            for (u32 searched = 0; searched <= 400; ++searched, dayStart += kSecondsPerDay)
            {
                const CalendarDate date = Calendar::DateOf(dayStart, config);
                if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                    continue;
                const auto [open, windowEnd] = ArrivalWindow(scene, config, dayStart);
                if (windowEnd <= open)
                    continue;
                const u64 openTick = config.TickSeconds > 0 ? open - open % config.TickSeconds : open;
                const u64 candidate = std::max(from, openTick);
                if (candidate < windowEnd)
                    return candidate;
            }
            return Clock::kNever;
        }

        void Tick(Scene& scene, const CalendarConfig& config, ClockState&, u64 start, u32 seconds)
        {
            Component* economy = Find(scene);
            if (!economy)
                return;

            RetrySeasonRevenue(scene, *economy, start, config);

            // Yield to manual test arrival overrides (Kestrel.Test.SetGuestArrivals).
            if (const KestrelGuestsComponent* manualGuests = Guests::Find(scene); manualGuests && !manualGuests->Sources.IsEmpty())
                return;

            const u64 dayStart = start - start % kSecondsPerDay;
            const CalendarDate date = Calendar::DateOf(dayStart, config);
            if (!Calendar::IsSkiSeasonDay(date.Month, date.Day, config))
                return;

            Arrival::Prepare(scene);
            const auto [windowOpen, windowEnd] = ArrivalWindow(scene, config, dayStart);
            if (windowEnd <= windowOpen)
                return;
            const u64 tickEnd = start + seconds;
            const u64 overlapFrom = std::max(start, windowOpen);
            const u64 overlapTo = std::min(tickEnd, windowEnd);
            if (overlapTo <= overlapFrom)
                return;

            const auto content = Content::ForScene(scene);
            if (!content)
                return;
            const auto maybeModel = ReadEconomyModel(*content);
            if (!maybeModel)
                return;
            const EconomyParameters& model = *maybeModel;

            const ContentDefinition* dayPassDef = PrimaryPassOfKind(*content, PassKind::Day);
            const ContentDefinition* seasonPassDef = PrimaryPassOfKind(*content, PassKind::Season);
            const Ledger::Money dayPrice = dayPassDef ? EffectivePriceFrom(economy, *dayPassDef) : 0;
            const Ledger::Money dayRefPrice = dayPassDef ? ReferencePriceFrom(*dayPassDef) : 0;
            const i64 dayElasticityBp = dayPassDef ? dayPassDef->GetInteger("ElasticityBasisPoints").value_or(0) : 0;

            // Whoever decides before the lifts open goes by what will run when they do.
            const u64 opening = dayStart + config.LiftsOpenSecond;
            Guests::RefreshRouting(scene, economy->Routing, std::max(overlapFrom, opening), overlapFrom < opening);
            const Offers resort = EvaluateOffers(scene, *content, model, economy->Routing, config, overlapFrom, overlapTo);
            const std::array<BandOffer, 3>& offers = resort.Bands;

            const std::array<u32, 3> sharesPercent = AbilitySharesOf(model);
            const std::array<u64, 3> tierWeights = TierWeightsFromBandShares(sharesPercent);

            const bool firstSliceOfDay = economy->EvaluatedDayStart != dayStart;
            if (firstSliceOfDay)
            {
                economy->EvaluatedDayStart = dayStart;
                economy->CandidateCredit = {};
                economy->ReturningCandidateCredit = {};
                economy->SeasonHolderCredit = {};

                KestrelRng& economyRng = Simulation::Rng(scene, RngDomain::Economy);
                if (model.DailyNoisePoints > 0)
                {
                    const u32 span = 2 * model.DailyNoisePoints + 1;
                    economy->DailyNoise = static_cast<i32>(economyRng.UniformU32(span)) - static_cast<i32>(model.DailyNoisePoints);
                }
                else
                {
                    economy->DailyNoise = 0;
                }

                economy->SnowModifierPoints = EvaluateSnowModifier(scene, model);
                economy->WeatherModifierPoints = EvaluateWeatherModifier(scene, model);
                economy->WeekdayBasisPoints = WeekdayMultiplierBp(date, model);
                economy->SeasonBasisPoints = SeasonMultiplierBp(date, config, model);

                // Draw today's returning-guest candidates from the satisfied pool.
                if (economy->ReturningPool > 0 && model.ReturnDailyVisitBasisPoints > 0)
                {
                    const u64 draw = std::min<u64>(
                        economy->ReturningPool,
                        std::max<u64>(1, (economy->ReturningPool * model.ReturnDailyVisitBasisPoints + 5'000) / 10'000));
                    economy->ReturningPool -= draw;
                    economy->ReturningCandidatesToday = draw;
                }
                else
                {
                    economy->ReturningCandidatesToday = 0;
                }

                const u64 regionalPool = MarketSize(*economy, model.BaseDailyCandidates) * economy->WeekdayBasisPoints / 10'000 *
                                         economy->SeasonBasisPoints / 10'000;
                economy->RegionalCandidatesByTier = ApportionPoolWithCredit(regionalPool, tierWeights, economy->RegionalTierCredit);
                economy->ReturningCandidatesByTier =
                    ApportionPoolWithCredit(economy->ReturningCandidatesToday, tierWeights, economy->ReturningTierCredit);
            }
            else
            {
                economy->SnowModifierPoints = EvaluateSnowModifier(scene, model);
                economy->WeatherModifierPoints = EvaluateWeatherModifier(scene, model);
            }

            const std::optional<i32> dayPricePoints = dayPassDef ? std::optional<i32>(PriceUtilityDelta(dayPrice, dayRefPrice, dayElasticityBp)) : std::nullopt;
            const Interest interest = InterestIn(resort, model, economy->DailyNoise, economy->SnowModifierPoints + economy->WeatherModifierPoints, dayPricePoints);
            // Season-pass purchases on the first viable operating slice of the day (E-03, G-03).
            // Post paid fees directly into the ledger before committing holders or counters so a
            // refused posting never leaves unpostable revenue that stalls month close.
            u64 newlySoldSeasonPasses = 0;
            const bool anyBandOpen = offers[0].Open || offers[1].Open || offers[2].Open;
            if (economy->SeasonPassEvaluatedDayStart != dayStart && anyBandOpen && seasonPassDef)
            {
                economy->SeasonPassEvaluatedDayStart = dayStart;
                const u64 remainingSlots = economy->ActiveSeasonPassHolders < kMaxSeasonHolders
                                               ? kMaxSeasonHolders - economy->ActiveSeasonPassHolders
                                               : 0;
                const u64 seasonShoppers = MarketSize(*economy, model.SeasonPassCandidates);
                if (seasonShoppers > 0 && remainingSlots > 0 &&
                    economy->WeekdayBasisPoints > 0 && economy->SeasonBasisPoints > 0)
                {
                    i32 openUtilitySum = 0;
                    i32 openBands = 0;
                    for (u32 b = 0; b < 3; ++b)
                    {
                        if (offers[b].Open)
                        {
                            openUtilitySum += BandTerrainUtility(offers[b], model, economy->DailyNoise);
                            ++openBands;
                        }
                    }
                    const Ledger::Money seasonPrice = EffectivePriceFrom(economy, *seasonPassDef);
                    const Ledger::Money seasonRef = ReferencePriceFrom(*seasonPassDef);
                    const i64 seasonElasticity = seasonPassDef->GetInteger("ElasticityBasisPoints").value_or(0);
                    const i32 seasonUtility = openUtilitySum / std::max(1, openBands) + economy->SnowModifierPoints +
                                              economy->WeatherModifierPoints +
                                              PriceUtilityDelta(seasonPrice, seasonRef, seasonElasticity);
                    const u32 buyShareBp = VisitShareBasisPoints(seasonUtility, model.NoVisitUtility);
                    if (buyShareBp > 0)
                    {
                        const u64 cw = seasonShoppers * economy->WeekdayBasisPoints;
                        const u64 q1 = cw / kSeasonPurchaseCreditDivisor;
                        const u64 r1 = cw % kSeasonPurchaseCreditDivisor;
                        u64 q2 = 0;
                        u64 r2 = 0;
                        MulDivRemU64(r1, economy->SeasonBasisPoints, kSeasonPurchaseCreditDivisor, q2, r2);
                        const u64 qShoppers = q1 * economy->SeasonBasisPoints + q2;
                        u64 q3 = 0;
                        u64 r3 = 0;
                        MulDivRemU64(r2, buyShareBp, kSeasonPurchaseCreditDivisor, q3, r3);
                        const u64 remSum = r3 + economy->SeasonPassPurchaseCredit;
                        const u64 desiredBuyers = qShoppers * buyShareBp + q3 + remSum / kSeasonPurchaseCreditDivisor;
                        const u64 nextPurchaseCredit = remSum % kSeasonPurchaseCreditDivisor;
                        const u64 acceptedBuyers = std::min<u64>(desiredBuyers, remainingSlots);
                        if (acceptedBuyers == 0)
                        {
                            economy->SeasonPassPurchaseCredit = nextPurchaseCredit;
                        }
                        else
                        {
                            u64 committedBuyers = 0;
                            Ledger::Money committedRevenue = 0;
                            if (seasonPrice == 0)
                            {
                                committedBuyers = acceptedBuyers;
                            }
                            else
                            {
                                const Ledger::LedgerMonth saleMonth{ date.Year, date.Month };
                                auto* ledger = Ledger::Find(scene);
                                if (!ledger || !saleMonth.IsValid())
                                {
                                    if (!std::exchange(economy->RevenueErrorReported, true))
                                    {
                                        OLO_ERROR("[Kestrel.Economy] The ledger could not record season-pass revenue; {} paid season pass(es) were not issued.",
                                                  acceptedBuyers);
                                    }
                                }
                                else
                                {
                                    const u64 maxSingleBatch = static_cast<u64>(std::numeric_limits<Ledger::Money>::max() / seasonPrice);
                                    const bool fitsMoney = acceptedBuyers <= maxSingleBatch;
                                    const Ledger::PostingError batchError =
                                        fitsMoney ? Ledger::RecordRevenue(*ledger, kBook, saleMonth,
                                                                          Ledger::RevenueCategory::PassSales,
                                                                          static_cast<Ledger::Money>(acceptedBuyers) * seasonPrice)
                                                  : Ledger::PostingError::Overflow;
                                    if (batchError == Ledger::PostingError::None)
                                    {
                                        committedBuyers = acceptedBuyers;
                                        committedRevenue = static_cast<Ledger::Money>(acceptedBuyers) * seasonPrice;
                                        economy->RevenueErrorReported = false;
                                    }
                                    else if (batchError == Ledger::PostingError::Overflow)
                                    {
                                        u64 remaining = acceptedBuyers;
                                        u64 step = fitsMoney ? acceptedBuyers / 2 : maxSingleBatch;
                                        Ledger::PostingError lastError = batchError;
                                        while (remaining > 0 && step > 0)
                                        {
                                            if (step > remaining)
                                                step = remaining;
                                            const Ledger::Money chunk = static_cast<Ledger::Money>(step) * seasonPrice;
                                            const auto error = Ledger::RecordRevenue(*ledger, kBook, saleMonth,
                                                                                     Ledger::RevenueCategory::PassSales, chunk);
                                            if (error == Ledger::PostingError::None)
                                            {
                                                committedBuyers += step;
                                                committedRevenue += chunk;
                                                remaining -= step;
                                            }
                                            else
                                            {
                                                lastError = error;
                                                if (error != Ledger::PostingError::Overflow)
                                                    break;
                                                step /= 2;
                                            }
                                        }
                                        if (committedBuyers < acceptedBuyers && !std::exchange(economy->RevenueErrorReported, true))
                                        {
                                            OLO_ERROR("[Kestrel.Economy] The ledger refused season-pass revenue for {:04}-{:02} ({}); {} paid season pass(es) were not issued.",
                                                      saleMonth.Year, saleMonth.Month, Ledger::Describe(lastError),
                                                      acceptedBuyers - committedBuyers);
                                        }
                                    }
                                    else if (!std::exchange(economy->RevenueErrorReported, true))
                                    {
                                        OLO_ERROR("[Kestrel.Economy] The ledger refused season-pass revenue for {:04}-{:02} ({}); {} paid season pass(es) were not issued.",
                                                  saleMonth.Year, saleMonth.Month, Ledger::Describe(batchError), acceptedBuyers);
                                    }
                                }
                            }

                            if (committedBuyers > 0)
                            {
                                economy->SeasonPassPurchaseCredit = nextPurchaseCredit;
                                economy->ActiveSeasonPassHolders += committedBuyers;
                                const Ledger::Money defaultSeasonPrice = seasonPassDef->GetInteger("DefaultPrice").value_or(0);
                                if (PassPriceRecord* record = TryEnsurePassRecord(*economy, seasonPassDef->Id.ToView(), defaultSeasonPrice))
                                {
                                    record->SoldToday += committedBuyers;
                                    record->RevenueToday += committedRevenue;
                                }
                                if (committedRevenue > 0)
                                    RefreshDistressRecovery(scene, *economy);
                                newlySoldSeasonPasses = committedBuyers;
                            }
                        }
                    }
                }
            }

            if (firstSliceOfDay)
            {
                if (economy->ActiveSeasonPassHolders > 0 && model.SeasonPassDailyVisitBasisPoints > 0)
                {
                    const u64 numer = economy->ActiveSeasonPassHolders * model.SeasonPassDailyVisitBasisPoints +
                                      economy->SeasonHolderParticipationCredit;
                    const u64 holderCandidates = numer / 10'000;
                    economy->SeasonHolderParticipationCredit = numer % 10'000;
                    economy->SeasonHolderCandidatesByTier =
                        ApportionPoolWithCredit(holderCandidates, tierWeights, economy->SeasonHolderTierCredit);
                }
                else
                {
                    economy->SeasonHolderCandidatesByTier = {};
                }
            }
            else if (newlySoldSeasonPasses > 0 && model.SeasonPassDailyVisitBasisPoints > 0)
            {
                const u64 numer = newlySoldSeasonPasses * model.SeasonPassDailyVisitBasisPoints +
                                  economy->SeasonHolderParticipationCredit;
                const u64 extraCandidates = numer / 10'000;
                economy->SeasonHolderParticipationCredit = numer % 10'000;
                if (extraCandidates > 0)
                {
                    const std::array<u64, 3> extraByTier =
                        ApportionPoolWithCredit(extraCandidates, tierWeights, economy->SeasonHolderTierCredit);
                    for (u32 t = 0; t < 3; ++t)
                        economy->SeasonHolderCandidatesByTier[t] += extraByTier[t];
                }
            }

            const std::array<u64, 3>& regionalByTier = economy->RegionalCandidatesByTier;
            const std::array<u64, 3>& returningByTier = economy->ReturningCandidatesByTier;
            const std::array<u64, 3>& holderByTier = economy->SeasonHolderCandidatesByTier;
            const u64 windowLen = windowEnd - windowOpen;
            const u64 dt = overlapTo - overlapFrom;
            const i32 accountingMonthIndex = Ledger::LedgerMonth{ date.Year, date.Month }.ToIndex();

            for (u32 t = 0; t < 3; ++t)
            {
                const DayPoolSliceContext sliceCtx{
                    .World = scene,
                    .Economy = *economy,
                    .DayPassDef = dayPassDef,
                    .Offer = offers[t],
                    .Tier = t + 1,
                    .BandSharesPercent = sharesPercent,
                    .DayPrice = dayPrice,
                    .DayRefPrice = dayRefPrice,
                    .PriceMoodPenaltyPerReference = model.PriceMoodPenaltyPerReference,
                    .OverlapFrom = overlapFrom,
                    .WindowLen = windowLen,
                    .Dt = dt,
                    .AccountingMonthIndex = accountingMonthIndex,
                };
                AdmitDayPoolSlice(sliceCtx, regionalByTier[t], interest.Regional[t], economy->CandidateCredit[t], economy->VisitCredit[t], false);
                AdmitDayPoolSlice(sliceCtx, returningByTier[t], interest.Returning[t], economy->ReturningCandidateCredit[t], economy->ReturningVisitCredit[t], true);

                // Active season-pass holders choosing whether to ski today (already paid pass, 0 marginal ticket price).
                const u64 holderTier = holderByTier[t];
                economy->SeasonHolderCredit[t] += holderTier * dt;
                const u32 holderCandidatesNow = static_cast<u32>(economy->SeasonHolderCredit[t] / windowLen);
                economy->SeasonHolderCredit[t] %= windowLen;
                if (holderCandidatesNow > 0)
                {
                    const u32 holderShareBp = interest.Holders[t];
                    u32 holderTravelers = 0;
                    if (holderShareBp > 0)
                    {
                        economy->SeasonVisitCredit[t] += static_cast<u64>(holderCandidatesNow) * holderShareBp;
                        holderTravelers = std::min<u32>(holderCandidatesNow, static_cast<u32>(economy->SeasonVisitCredit[t] / 10'000));
                        economy->SeasonVisitCredit[t] %= 10'000;
                    }

                    u32 admittedHolders = 0;
                    if (holderTravelers > 0 && offers[t].Open && offers[t].FeasibleWindowTo > overlapFrom)
                    {
                        KestrelRng& guestRng = Simulation::Rng(scene, RngDomain::Guests);
                        Guests::DemandArrivalBatch batch;
                        batch.AccessNode = offers[t].PrimaryAccessNode;
                        batch.Tier = t + 1;
                        batch.BandSharesPercent = sharesPercent;
                        batch.Count = holderTravelers;
                        batch.SeasonPassHolder = true;
                        batch.DayPassPrice = dayPrice;
                        batch.ReferenceDayPrice = dayRefPrice;
                        batch.PriceMoodPenaltyPerReference = 0;
                        batch.WindowFrom = overlapFrom;
                        batch.WindowTo = offers[t].FeasibleWindowTo;
                        batch.AccountingMonthIndex = accountingMonthIndex;
                        batch.Stations = &economy->Routing;
                        admittedHolders = Guests::AdmitDemandVisitors(scene, guestRng, batch).Admitted;
                    }
                    economy->CandidatesToday += holderCandidatesNow;
                    economy->VisitingToday += admittedHolders;
                    economy->ChoseNotToVisitToday += (holderCandidatesNow - admittedHolders);
                    economy->SeasonPassVisitorsToday += admittedHolders;
                }
            }

            ++economy->Revision;
        }

        // Word of mouth (#2293): what a day's guests tell at home moves the share of the region
        // that thinks of coming, by a WordOfMouthDays-th of the way a day. It follows their
        // satisfaction and nothing else, so no resort is stuck: it rises again as soon as its
        // guests are content, and enough people always come to find that out (KnownLeastBp).
        void SpreadTheWord(Component& economy, const EconomyParameters& model, u32 satisfaction, u64 guests)
        {
            const u32 within = std::clamp(satisfaction, model.WordPoorSatisfaction, model.WordGoodSatisfaction) - model.WordPoorSatisfaction;
            economy.ToldBasisPoints = model.KnownLeastBp + (10'000 - model.KnownLeastBp) * within / (model.WordGoodSatisfaction - model.WordPoorSatisfaction);
            const i64 way = static_cast<i64>(economy.ToldBasisPoints) - economy.KnownBasisPoints;
            const i64 tellers = static_cast<i64>(std::min<u64>(guests, model.WordOfMouthGuests));
            economy.KnownChange = static_cast<i32>(way * tellers / (static_cast<i64>(model.WordOfMouthGuests) * model.WordOfMouthDays));
            economy.KnownBasisPoints = static_cast<u32>(economy.KnownBasisPoints + economy.KnownChange);
        }

        // At a midnight: closes the day that ended into the log and opens the next.
        // A month's end has already been delivered, so the last day of a month holds
        // what its close settled.
        void CloseBusinessDay(const Scene& scene, Component& economy, u64 midnight)
        {
            if (economy.DayOpeningStart != kNoBusinessDay && economy.DayOpeningStart + kSecondsPerDay == midnight)
            {
                if (const auto day = CurrentBusinessDay(scene))
                {
                    if (economy.Days.Num() >= kMaxBusinessDays)
                        economy.Days.RemoveAt(0, economy.Days.Num() - kMaxBusinessDays + 1, EAllowShrinking::No);
                    economy.Days.Add(*day);
                }
            }
            const auto* ledger = Ledger::Find(scene);
            const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
            economy.DayOpeningStart = book ? midnight : kNoBusinessDay;
            // What was posted before the world's first instant belongs to its first day.
            economy.DayOpening = book && midnight > 0 ? OperatingTotals(*book) : Ledger::OperatingLines{};
        }

        void OnEvent(Scene& scene, const CalendarConfig& config, ClockState& state, const ClockEvent& event)
        {
            if (event.Sequence != 0)
                return;
            Component* economy = Find(scene);
            if (!economy)
                return;

            if (event.Class == ClockEventClass::SkiSeasonClose)
            {
                economy->ActiveSeasonPassHolders = 0;
                economy->SeasonHolderParticipationCredit = 0;
                economy->SeasonPassPurchaseCredit = 0;
                economy->SeasonHolderCandidatesByTier = {};
                economy->SeasonHolderTierCredit = {};
                economy->SeasonVisitCredit = {};
                ++economy->Revision;
                return;
            }

            if (event.Class != ClockEventClass::Day)
                return;

            // Before anything below, or Guests::OnEvent after it, resets the day's counters.
            CloseBusinessDay(scene, *economy, state.Now);

            // Harvest yesterday's returning satisfied day-pass visitors before Guests::OnEvent
            // resets daily counters at this same Day event (ListenerRegistry order).
            // Season-pass holders remain in ActiveSeasonPassHolders and must not enter the paid pool.
            if (state.Now > 0)
            {
                const auto content = Content::ForScene(scene);
                const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
                const KestrelGuestsComponent* guests = Guests::Find(scene);
                if (maybeModel && guests && guests->ArrivedToday > 0)
                {
                    const u32 sat = Guests::Satisfaction(*guests);
                    SpreadTheWord(*economy, *maybeModel, sat, guests->ArrivedToday);
                    const u64 dayVisitors = guests->ArrivedToday > economy->SeasonPassVisitorsToday
                                                ? guests->ArrivedToday - economy->SeasonPassVisitorsToday
                                                : 0;
                    if (dayVisitors > 0 && sat >= maybeModel->SatisfiedReturnThreshold && maybeModel->ReturnRateBasisPoints > 0)
                    {
                        const u64 cappedArrivals = std::min<u64>(dayVisitors, kMaxReturningPool);
                        const u64 added = std::max<u64>(
                            1, cappedArrivals * maybeModel->ReturnRateBasisPoints * sat / (10'000ull * 1'000ull));
                        economy->ReturningPool = std::min<u64>(kMaxReturningPool, economy->ReturningPool + added);
                    }
                    else if (sat < maybeModel->SatisfiedReturnThreshold / 2 && economy->ReturningPool > 0)
                    {
                        // Very poor days erode part of the word-of-mouth return pool.
                        economy->ReturningPool -= (economy->ReturningPool + 3) / 4;
                    }
                }
            }

            const CalendarDate today = Calendar::DateOf(state.Now, config);
            if (const auto content = Content::ForScene(scene))
            {
                if (const auto maybeModel = ReadEconomyModel(*content))
                {
                    economy->WeekdayBasisPoints = WeekdayMultiplierBp(today, *maybeModel);
                    economy->SeasonBasisPoints = SeasonMultiplierBp(today, config, *maybeModel);
                }
            }

            economy->ReturningCandidatesToday = 0;
            economy->RegionalCandidatesByTier = {};
            economy->ReturningCandidatesByTier = {};
            economy->SeasonHolderCandidatesByTier = {};
            economy->CandidateCredit = {};
            economy->ReturningCandidateCredit = {};
            economy->SeasonHolderCredit = {};
            economy->CandidatesToday = 0;
            economy->VisitingToday = 0;
            economy->ChoseNotToVisitToday = 0;
            economy->ReturningVisitorsToday = 0;
            economy->SeasonPassVisitorsToday = 0;
            economy->DayPassAskedToday = 0;
            economy->DayPassAskedSum = 0;
            for (PassPriceRecord& pass : economy->Passes)
            {
                pass.SoldToday = 0;
                pass.RevenueToday = 0;
            }
            ++economy->Revision;
        }

        // ── Save-game block ─────────────────────────────────────────────────

        bool CountFitsRemainingBytes(FArchive& ar, u32 count, u64 minBytesPerRecord, std::string_view kind)
        {
            const i64 total = ar.TotalSize();
            const i64 position = ar.Tell();
            const bool sizeKnown = total >= 0 && position >= 0 && position <= total;
            const u64 bytesLeft = sizeKnown ? static_cast<u64>(total - position) : 0;
            if (sizeKnown && static_cast<u64>(count) * minBytesPerRecord > bytesLeft)
            {
                OLO_ERROR("[Kestrel.Economy] The save's economy block claims {} {} records with only {} bytes remaining; load refused.",
                          count, kind, bytesLeft);
                return false;
            }
            return true;
        }

        void SerializeBool(FArchive& ar, bool& value)
        {
            u8 byte = value ? 1 : 0;
            ar << byte;
            value = byte != 0;
        }

        FArchive& operator<<(FArchive& ar, Ledger::OperatingLines& flows)
        {
            return ar << flows.Passes << flows.Food << flows.OtherIncome << flows.Wages << flows.Lifts << flows.Snow << flows.OtherCosts;
        }

        FArchive& operator<<(FArchive& ar, BusinessDay& day)
        {
            ar << day.DayStart << day.Candidates << day.Visitors << day.SeasonPassVisitors << day.DayPassesSold << day.SeasonPassesSold
               << day.Meals << day.TopComplaintGuests << day.DayPassPrice;
            ar << day.Flows;
            return ar << day.Satisfaction << day.TopComplaint;
        }

        [[nodiscard]] std::string_view BusinessDayProblem(const Component& economy)
        {
            if (economy.MarketPercent > kMaxMarketPercent)
                return "the market size is outside its range";
            if (economy.KnownBasisPoints > 10'000 || economy.ToldBasisPoints > 10'000 || std::abs(static_cast<i64>(economy.KnownChange)) > 10'000)
                return "word of mouth is outside its range";
            // The sum is at most the dearest price for each of them, without multiplying.
            const u64 asked = economy.DayPassAskedToday;
            const u64 sum = static_cast<u64>(economy.DayPassAskedSum);
            constexpr u64 kDearest = static_cast<u64>(kMaxPassPrice);
            if (asked > economy.CandidatesToday || economy.DayPassAskedSum < 0 ||
                (asked == 0 ? sum != 0 : sum / asked > kDearest || (sum / asked == kDearest && sum % asked != 0)))
                return "the day pass price asked today is outside its range";
            if (economy.DayOpeningStart != kNoBusinessDay && economy.DayOpeningStart % kSecondsPerDay != 0)
                return "the current business day does not start at midnight";
            for (i32 i = 0; i < economy.Days.Num(); ++i)
            {
                const BusinessDay& day = economy.Days[i];
                if (day.DayStart % kSecondsPerDay != 0 || (i > 0 && day.DayStart <= economy.Days[i - 1].DayStart) ||
                    economy.DayOpeningStart == kNoBusinessDay || day.DayStart >= economy.DayOpeningStart)
                    return "the business days are out of order";
                if (day.SeasonPassVisitors > day.Visitors || day.TopComplaintGuests > day.Visitors || day.Satisfaction > 1'000 ||
                    day.TopComplaint > Guests::kReasons || day.DayPassPrice < 0 || day.DayPassPrice > kMaxPassPrice)
                    return "a business day has figures outside their range";
            }
            return {};
        }

        void SerializeSave(FArchive& ar, Component& economy)
        {
            u32 version = kSaveFormatVersion;
            ar << version;
            if (ar.IsLoading() && version != kSaveFormatVersion)
            {
                OLO_ERROR("[Kestrel.Economy] The save's economy block is version {}; this build reads version {}. The load is refused.",
                          version, kSaveFormatVersion);
                economy = {};
                ar.SetError();
                return;
            }

            ar << economy.DistressSetting << economy.NextLoanId << economy.ActiveSeasonPassHolders
               << economy.SeasonHolderParticipationCredit << economy.SeasonPassPurchaseCredit
               << economy.ReturningPool << economy.ReturningCandidatesToday;
            for (u64& c : economy.RegionalCandidatesByTier)
                ar << c;
            for (u64& c : economy.ReturningCandidatesByTier)
                ar << c;
            for (u64& c : economy.SeasonHolderCandidatesByTier)
                ar << c;
            for (i64& c : economy.RegionalTierCredit)
                ar << c;
            for (i64& c : economy.ReturningTierCredit)
                ar << c;
            for (i64& c : economy.SeasonHolderTierCredit)
                ar << c;
            ar << economy.UnpostedSeasonRevenue << economy.UnpostedSeasonRevenueMonthIndex
               << economy.EvaluatedDayStart << economy.SeasonPassEvaluatedDayStart << economy.DailyNoise;
            for (u64& c : economy.CandidateCredit)
                ar << c;
            for (u64& c : economy.VisitCredit)
                ar << c;
            for (u64& c : economy.ReturningCandidateCredit)
                ar << c;
            for (u64& c : economy.ReturningVisitCredit)
                ar << c;
            for (u64& c : economy.SeasonHolderCredit)
                ar << c;
            for (u64& c : economy.SeasonVisitCredit)
                ar << c;
            ar << economy.CandidatesToday << economy.VisitingToday << economy.ChoseNotToVisitToday
               << economy.ReturningVisitorsToday << economy.SeasonPassVisitorsToday << economy.SnowModifierPoints
               << economy.WeatherModifierPoints << economy.WeekdayBasisPoints << economy.SeasonBasisPoints;

            u8 stage = static_cast<u8>(economy.Stage);
            ar << stage << economy.ConsecutiveDistressMonths << economy.DistressAssistanceUsed;

            u32 passCount = static_cast<u32>(economy.Passes.Num());
            ar << passCount;
            if (ar.IsLoading())
            {
                constexpr u64 kMinPassBytes = 4 + 8 + 1 + 8 + 8;
                if (ar.IsError() || passCount > kMaxPassOverrides || !CountFitsRemainingBytes(ar, passCount, kMinPassBytes, "pass"))
                {
                    economy = {};
                    ar.SetError();
                    return;
                }
                economy.Passes.SetNum(static_cast<i32>(passCount));
            }
            for (PassPriceRecord& pass : economy.Passes)
            {
                ar << pass.ProductId << pass.Price;
                SerializeBool(ar, pass.HasCustomPrice);
                ar << pass.SoldToday << pass.RevenueToday;
            }

            u32 loanCount = static_cast<u32>(economy.Loans.Num());
            ar << loanCount;
            if (ar.IsLoading())
            {
                constexpr u64 kMinLoanBytes = 8 + 4 + 8 + 8 + 4 + 4 + 4 + 4 + 8 + 1;
                if (ar.IsError() || loanCount > kMaxActiveLoans || !CountFitsRemainingBytes(ar, loanCount, kMinLoanBytes, "loan"))
                {
                    economy = {};
                    ar.SetError();
                    return;
                }
                economy.Loans.SetNum(static_cast<i32>(loanCount));
            }
            for (LoanRecord& loan : economy.Loans)
            {
                ar << loan.LoanId << loan.ProductId << loan.Principal << loan.OriginalPrincipal << loan.AnnualInterestBasisPoints
                   << loan.TermMonths << loan.MonthsElapsed << loan.OriginatedMonthIndex << loan.InterestRemainder;
                SerializeBool(ar, loan.DistressFacility);
            }

            ar << economy.MarketPercent << economy.KnownBasisPoints << economy.ToldBasisPoints << economy.KnownChange << economy.DayPassAskedToday << economy.DayPassAskedSum << economy.DayOpeningStart << economy.DayOpening;
            u32 dayCount = static_cast<u32>(economy.Days.Num());
            ar << dayCount;
            if (ar.IsLoading())
            {
                constexpr u64 kBusinessDayBytes = 16 * 8 + 2 * 4;
                if (ar.IsError() || dayCount > static_cast<u32>(kMaxBusinessDays) ||
                    !CountFitsRemainingBytes(ar, dayCount, kBusinessDayBytes, "business day"))
                {
                    economy = {};
                    ar.SetError();
                    return;
                }
                economy.Days.SetNum(static_cast<i32>(dayCount));
            }
            for (BusinessDay& day : economy.Days)
                ar << day;

            if (!ar.IsLoading())
                return;
            if (ar.IsError())
            {
                economy = {};
                return;
            }

            std::string problem;
            if (economy.DistressSetting > 1)
                problem = "distress setting is outside 0..1";
            else if (stage > static_cast<u8>(DistressStage::Restructuring))
                problem = "distress stage is outside 0..2";
            else if (economy.NextLoanId == 0)
                problem = "next loan id is zero";
            else if (economy.ActiveSeasonPassHolders > kMaxSeasonHolders || economy.ReturningPool > kMaxReturningPool)
                problem = "returning or season-pass pool exceeds supported bounds";
            else if (economy.SeasonHolderParticipationCredit >= 10'000)
                problem = "season-pass participation remainder is outside 0..9999";
            else if (economy.SeasonPassPurchaseCredit >= kSeasonPurchaseCreditDivisor)
                problem = "season-pass purchase remainder is outside 0..999999999999";
            else if (!ValidTierCredit(economy.RegionalTierCredit) ||
                     !ValidTierCredit(economy.ReturningTierCredit) ||
                     !ValidTierCredit(economy.SeasonHolderTierCredit))
                problem = "tier allocation credits are out of range or not zero-sum";
            else if (economy.UnpostedSeasonRevenue < 0 || economy.DistressAssistanceUsed < 0)
                problem = "negative revenue queue or distress assistance";
            else if (economy.UnpostedSeasonRevenue == 0 && economy.UnpostedSeasonRevenueMonthIndex != -1)
                problem = "empty revenue queue carries a month index";
            else if (economy.UnpostedSeasonRevenue > 0 &&
                     (economy.UnpostedSeasonRevenueMonthIndex < 0 ||
                      !Ledger::LedgerMonth::FromIndex(economy.UnpostedSeasonRevenueMonthIndex).IsValid()))
                problem = "queued revenue carries an invalid month index";
            else if (economy.VisitingToday + economy.ChoseNotToVisitToday != economy.CandidatesToday)
                problem = "daily candidates do not equal visitors plus non-visitors";
            else
                problem = BusinessDayProblem(economy);

            const i32 savedPasses = economy.Passes.Num();
            for (i32 i = 0; problem.empty() && i < savedPasses; ++i)
            {
                const PassPriceRecord& pass = economy.Passes[i];
                if (pass.ProductId.IsEmpty() || pass.ProductId.Len() > 128)
                    problem = "a pass record has an invalid product id";
                else if (pass.Price < 0 || pass.Price > kMaxPassPrice || pass.RevenueToday < 0)
                    problem = "a pass record has an out-of-range price or revenue";
                else if (i > 0 && !(economy.Passes[i - 1].ProductId.ToView() < pass.ProductId.ToView()))
                    problem = "pass records are out of order or duplicated";
            }

            const i32 savedLoans = economy.Loans.Num();
            for (i32 i = 0; problem.empty() && i < savedLoans; ++i)
            {
                const LoanRecord& loan = economy.Loans[i];
                if (loan.LoanId == 0 || loan.LoanId >= economy.NextLoanId)
                    problem = "a loan id is zero or not below NextLoanId";
                else if (loan.ProductId.IsEmpty() || loan.ProductId.Len() > 128)
                    problem = "a loan record has an invalid product id";
                else if (loan.Principal <= 0 || loan.OriginalPrincipal < loan.Principal)
                    problem = "a loan record has invalid principal";
                else if (loan.TermMonths == 0 || loan.TermMonths > 1'200 || loan.AnnualInterestBasisPoints > 100'000)
                    problem = "a loan record has out-of-range term or interest rate";
                else if (loan.OriginatedMonthIndex < 0 || loan.InterestRemainder < 0 || loan.InterestRemainder >= kInterestDivisor)
                    problem = "a loan record has an invalid origination month or interest remainder";
                else if (i > 0 && loan.LoanId <= economy.Loans[i - 1].LoanId)
                    problem = "loan records are out of order or duplicated";
            }

            if (!problem.empty())
            {
                OLO_ERROR("[Kestrel.Economy] The save's economy block is inconsistent ({}); the load is refused.", problem);
                economy = {};
                ar.SetError();
                return;
            }

            economy.Stage = static_cast<DistressStage>(stage);
            economy.Routing = {};
            ++economy.Revision;
            economy.PublishedRevision = ~0ull;
            economy.PublishedContent = ~0ull;
            economy.PublishedDays.fill(~0ull);
        }

        // ── State views ─────────────────────────────────────────────────────

        bool PublishPassProducts(GameStateViewStore& views, const ContentDatabase& content, const Component* economy)
        {
            const TArray<const ContentDefinition*> defs = content.GetDefinitions(Content::kPassProduct);
            const u32 rows = static_cast<u32>(defs.Num());
            auto writer = views.BeginPublish(kPassProductsView, rows);
            if (!writer.IsValid())
                return false;
            const auto keys = writer.Column<u64>("ProductKey");
            const auto kinds = writer.Column<u32>("Kind");
            const auto defaults = writer.Column<i64>("DefaultPrice");
            const auto references = writer.Column<i64>("ReferencePrice");
            const auto effective = writer.Column<i64>("EffectivePrice");
            const auto custom = writer.Column<u32>("HasCustomPrice");
            const auto visits = writer.Column<u32>("ExpectedVisitsPerSeason");
            const auto elasticity = writer.Column<u32>("ElasticityBasisPoints");
            const auto sold = writer.Column<u64>("SoldToday");
            const auto revenue = writer.Column<i64>("RevenueToday");
            if (keys.size() != rows || kinds.size() != rows || defaults.size() != rows || references.size() != rows ||
                effective.size() != rows || custom.size() != rows || visits.size() != rows || elasticity.size() != rows ||
                sold.size() != rows || revenue.size() != rows)
                return false;
            for (u32 r = 0; r < rows; ++r)
            {
                const ContentDefinition& def = *defs[static_cast<i32>(r)];
                const PassPriceRecord* record = economy ? FindPassRecord(*economy, def.Id.ToView()) : nullptr;
                const i64 defaultPrice = def.GetInteger("DefaultPrice").value_or(0);
                keys[r] = ContentRef::FromId(def.Id.ToView()).Value;
                kinds[r] = static_cast<u32>(PassKindOf(def));
                defaults[r] = defaultPrice;
                references[r] = ReferencePriceFrom(def);
                effective[r] = record && record->HasCustomPrice ? record->Price : defaultPrice;
                custom[r] = record && record->HasCustomPrice ? 1u : 0u;
                visits[r] = static_cast<u32>(def.GetInteger("ExpectedVisitsPerSeason").value_or(1));
                elasticity[r] = static_cast<u32>(def.GetInteger("ElasticityBasisPoints").value_or(0));
                sold[r] = record ? record->SoldToday : 0;
                revenue[r] = record ? record->RevenueToday : 0;
            }
            return true;
        }

        [[nodiscard]] u64 PlayersOwnPrices(const Component& economy)
        {
            u64 key = 0;
            for (const PassPriceRecord& pass : economy.Passes)
                key = key * 1'000'003 + (pass.HasCustomPrice ? static_cast<u64>(pass.Price) + 1 : 0);
            return key;
        }

        // Tomorrow's and the next Saturday's guests, read again each hour and after a change.
        void RefreshOutlook(const Scene& scene, Component& economy, u64 contentKey)
        {
            const u64 now = Clock::Now(scene);
            const auto* site = Construction::Find(scene);
            const std::array<u64, 7> key{ now / 3'600, site ? site->Revision : 0, PisteNetwork::RevisionOf(scene), contentKey, PlayersOwnPrices(economy), Snow::RunCoverKey(scene),
                                          Arrival::Of(scene) ? 1u : 0u };
            if (key == economy.AheadKey)
                return;
            economy.AheadKey = key;
            const auto* clock = Clock::Find(scene);
            const CalendarConfig config = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
            const u64 tomorrow = now - now % kSecondsPerDay + kSecondsPerDay;
            const CalendarDate date = Calendar::DateOf(tomorrow, config);
            const i64 day = Calendar::DaysFromCivil(date.Year, date.Month, date.Day) % 7; // 0 = Thursday, 2 = Saturday
            const u64 untilSaturday = static_cast<u64>((2 - day + 14) % 7);
            Outlook ahead;
            ahead.Tomorrow = ForecastGuests(scene, tomorrow, economy.AheadRouting, &ahead.GuestsADay);
            ahead.Saturday = untilSaturday == 0 ? ahead.Tomorrow : ForecastGuests(scene, tomorrow + untilSaturday * kSecondsPerDay, economy.AheadRouting);
            if (const auto* lifts = Lifts::Find(scene))
            {
                for (const Lifts::Lift& lift : lifts->Operated)
                {
                    if (const u32 wait = Lifts::AverageWaitSecondsToday(lift); wait > std::max(ahead.BottleneckWaitSeconds, Guests::Tuning::kToleratedWaitSeconds))
                    {
                        ahead.BottleneckLift = lift.Id;
                        ahead.BottleneckWaitSeconds = wait;
                    }
                }
            }
            if (ahead == economy.Ahead)
                return;
            economy.Ahead = ahead;
            ++economy.Revision;
        }

        bool PublishOutlook(GameStateViewStore& views, const Component* economy)
        {
            auto writer = views.BeginPublish(kOutlookView, 1);
            if (!writer.IsValid())
                return false;
            const Outlook ahead = economy ? economy->Ahead : Outlook{};
            writer.Column<u64>("TomorrowLow")[0] = ahead.Tomorrow.Low;
            writer.Column<u64>("TomorrowHigh")[0] = ahead.Tomorrow.High;
            writer.Column<u64>("SaturdayLow")[0] = ahead.Saturday.Low;
            writer.Column<u64>("SaturdayHigh")[0] = ahead.Saturday.High;
            writer.Column<u64>("GuestsADay")[0] = ahead.GuestsADay;
            writer.Column<u64>("BottleneckLift")[0] = ahead.BottleneckLift;
            writer.Column<u32>("BottleneckWaitSeconds")[0] = ahead.BottleneckWaitSeconds;
            // The last day with guests, whose word it was.
            const BusinessDay* last = nullptr;
            for (i32 i = economy ? economy->Days.Num() : 0; i-- > 0 && !last;)
                last = economy->Days[i].Visitors > 0 ? &economy->Days[i] : nullptr;
            writer.Column<u32>("KnownBasisPoints")[0] = economy ? economy->KnownBasisPoints : 0;
            writer.Column<u32>("ToldBasisPoints")[0] = economy ? economy->ToldBasisPoints : 0;
            writer.Column<i32>("KnownChange")[0] = economy ? economy->KnownChange : 0;
            writer.Column<u32>("TopComplaint")[0] = last ? last->TopComplaint : 0;
            writer.Column<u64>("TopComplaintGuests")[0] = last ? last->TopComplaintGuests : 0;
            writer.Column<u64>("GuestsWhoTold")[0] = last ? last->Visitors : 0;
            return true;
        }

        bool PublishDemand(GameStateViewStore& views, const Scene& scene, const ContentDatabase* content, const Component* found)
        {
            auto writer = views.BeginPublish(kDemandView, 1);
            if (!writer.IsValid())
                return false;
            const Component empty;
            const Component& economy = found ? *found : empty;
            const EffectiveDistressState publishedDistress = found ? EffectiveDistress(scene, *found) : EffectiveDistressState{};
            const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
            const Ledger::Money limit = maybeModel ? maybeModel->SoftDistressCreditLimit : 0;
            const Ledger::Money remaining = std::max<Ledger::Money>(0, limit - economy.DistressAssistanceUsed);

            const auto present = writer.Column<u32>("Present");
            const auto candidates = writer.Column<u64>("CandidatesToday");
            const auto visiting = writer.Column<u64>("VisitingToday");
            const auto notVisiting = writer.Column<u64>("ChoseNotToVisitToday");
            const auto retPool = writer.Column<u64>("ReturningPool");
            const auto retToday = writer.Column<u64>("ReturningVisitorsToday");
            const auto seasonHolders = writer.Column<u64>("ActiveSeasonPassHolders");
            const auto seasonToday = writer.Column<u64>("SeasonPassVisitorsToday");
            const auto askedToday = writer.Column<u64>("DayPassAskedToday");
            const auto snowMod = writer.Column<i32>("SnowModifierPoints");
            const auto weatherMod = writer.Column<i32>("WeatherModifierPoints");
            const auto weekdayBp = writer.Column<u32>("WeekdayBasisPoints");
            const auto seasonBp = writer.Column<u32>("SeasonBasisPoints");
            const auto distressMode = writer.Column<u32>("DistressMode");
            const auto distressStage = writer.Column<u32>("DistressStage");
            const auto distressMonths = writer.Column<u32>("ConsecutiveDistressMonths");
            const auto assistUsed = writer.Column<i64>("DistressAssistanceUsed");
            const auto assistRem = writer.Column<i64>("DistressAssistanceRemaining");
            const auto unpostedSeason = writer.Column<i64>("UnpostedSeasonRevenue");
            if (present.size() != 1 || candidates.size() != 1 || visiting.size() != 1 || notVisiting.size() != 1 ||
                retPool.size() != 1 || retToday.size() != 1 || seasonHolders.size() != 1 || seasonToday.size() != 1 || askedToday.size() != 1 ||
                snowMod.size() != 1 || weatherMod.size() != 1 || weekdayBp.size() != 1 || seasonBp.size() != 1 ||
                distressMode.size() != 1 || distressStage.size() != 1 || distressMonths.size() != 1 ||
                assistUsed.size() != 1 || assistRem.size() != 1 || unpostedSeason.size() != 1)
                return false;

            present[0] = found ? 1u : 0u;
            candidates[0] = economy.CandidatesToday;
            visiting[0] = economy.VisitingToday;
            notVisiting[0] = economy.ChoseNotToVisitToday;
            retPool[0] = economy.ReturningPool;
            retToday[0] = economy.ReturningVisitorsToday;
            seasonHolders[0] = economy.ActiveSeasonPassHolders;
            seasonToday[0] = economy.SeasonPassVisitorsToday;
            askedToday[0] = economy.DayPassAskedToday;
            snowMod[0] = economy.SnowModifierPoints;
            weatherMod[0] = economy.WeatherModifierPoints;
            weekdayBp[0] = economy.WeekdayBasisPoints;
            seasonBp[0] = economy.SeasonBasisPoints;
            distressMode[0] = found ? static_cast<u32>(ModeOf(economy)) : 0u;
            distressStage[0] = static_cast<u32>(publishedDistress.Stage);
            distressMonths[0] = publishedDistress.ConsecutiveMonths;
            assistUsed[0] = economy.DistressAssistanceUsed;
            assistRem[0] = found ? remaining : 0;
            unpostedSeason[0] = economy.UnpostedSeasonRevenue;
            return true;
        }

        bool PublishLoans(GameStateViewStore& views, const Component* economy)
        {
            const u32 rows = economy ? static_cast<u32>(economy->Loans.Num()) : 0u;
            auto writer = views.BeginPublish(kLoansView, rows);
            if (!writer.IsValid())
                return false;
            const auto ids = writer.Column<u64>("LoanId");
            const auto products = writer.Column<u64>("ProductKey");
            const auto principals = writer.Column<i64>("Principal");
            const auto originals = writer.Column<i64>("OriginalPrincipal");
            const auto rates = writer.Column<u32>("AnnualInterestBasisPoints");
            const auto terms = writer.Column<u32>("TermMonths");
            const auto elapsed = writer.Column<u32>("MonthsElapsed");
            const auto years = writer.Column<i32>("OriginatedYear");
            const auto months = writer.Column<u32>("OriginatedMonth");
            const auto distress = writer.Column<u32>("DistressFacility");
            if (ids.size() != rows || products.size() != rows || principals.size() != rows || originals.size() != rows ||
                rates.size() != rows || terms.size() != rows || elapsed.size() != rows || years.size() != rows ||
                months.size() != rows || distress.size() != rows)
                return false;
            for (u32 r = 0; r < rows; ++r)
            {
                const LoanRecord& loan = economy->Loans[static_cast<i32>(r)];
                const Ledger::LedgerMonth when = Ledger::LedgerMonth::FromIndex(loan.OriginatedMonthIndex);
                ids[r] = loan.LoanId;
                products[r] = ContentRef::FromId(loan.ProductId.ToView()).Value;
                principals[r] = loan.Principal;
                originals[r] = loan.OriginalPrincipal;
                rates[r] = loan.AnnualInterestBasisPoints;
                terms[r] = loan.TermMonths;
                elapsed[r] = loan.MonthsElapsed;
                years[r] = when.Year;
                months[r] = when.Month;
                distress[r] = loan.DistressFacility ? 1u : 0u;
            }
            return true;
        }

        bool PublishBusinessDays(GameStateViewStore& views, const Scene& scene, const Component* economy)
        {
            const i32 first = economy ? std::max(0, economy->Days.Num() - kPublishedBusinessDays) : 0;
            const u32 closed = economy ? static_cast<u32>(economy->Days.Num() - first) : 0u;
            const auto today = economy ? CurrentBusinessDay(scene) : std::nullopt;
            const u32 rows = closed + (today ? 1u : 0u);
            auto writer = views.BeginPublish(kBusinessDaysView, rows);
            if (!writer.IsValid())
                return false;
            bool complete = true;
            const auto day = [&](u32 row) -> const BusinessDay&
            { return row < closed ? economy->Days[first + static_cast<i32>(row)] : *today; };
            const auto fill = [&]<typename T>(std::string_view name, auto&& value, T)
            {
                const auto column = writer.Column<T>(name);
                complete = complete && column.size() == rows;
                for (u32 r = 0; complete && r < rows; ++r)
                    column[r] = static_cast<T>(value(day(r)));
            };
            const auto closedColumn = writer.Column<u32>("Closed");
            complete = closedColumn.size() == rows;
            for (u32 r = 0; complete && r < rows; ++r)
                closedColumn[r] = r < closed ? 1u : 0u;
            fill("DayStart", [](const BusinessDay& d)
                 { return d.DayStart; }, u64{});
            fill("Candidates", [](const BusinessDay& d)
                 { return d.Candidates; }, u64{});
            fill("Visitors", [](const BusinessDay& d)
                 { return d.Visitors; }, u64{});
            fill("StayedHome", [](const BusinessDay& d)
                 { return d.Candidates > d.Visitors ? d.Candidates - d.Visitors : 0; }, u64{});
            fill("SeasonPassVisitors", [](const BusinessDay& d)
                 { return d.SeasonPassVisitors; }, u64{});
            fill("DayPassesSold", [](const BusinessDay& d)
                 { return d.DayPassesSold; }, u64{});
            fill("SeasonPassesSold", [](const BusinessDay& d)
                 { return d.SeasonPassesSold; }, u64{});
            fill("Meals", [](const BusinessDay& d)
                 { return d.Meals; }, u64{});
            fill("Satisfaction", [](const BusinessDay& d)
                 { return d.Satisfaction; }, u32{});
            fill("TopComplaint", [](const BusinessDay& d)
                 { return d.TopComplaint; }, u32{});
            fill("TopComplaintGuests", [](const BusinessDay& d)
                 { return d.TopComplaintGuests; }, u64{});
            fill("DayPassPrice", [](const BusinessDay& d)
                 { return d.DayPassPrice; }, i64{});
            fill("PassSales", [](const BusinessDay& d)
                 { return d.Flows.Passes; }, i64{});
            fill("FoodSales", [](const BusinessDay& d)
                 { return d.Flows.Food; }, i64{});
            fill("OtherIncome", [](const BusinessDay& d)
                 { return d.Flows.OtherIncome; }, i64{});
            fill("Income", [](const BusinessDay& d)
                 { return d.Flows.Income(); }, i64{});
            fill("Wages", [](const BusinessDay& d)
                 { return d.Flows.Wages; }, i64{});
            fill("LiftCosts", [](const BusinessDay& d)
                 { return d.Flows.Lifts; }, i64{});
            fill("SnowCosts", [](const BusinessDay& d)
                 { return d.Flows.Snow; }, i64{});
            fill("OtherCosts", [](const BusinessDay& d)
                 { return d.Flows.OtherCosts; }, i64{});
            fill("Costs", [](const BusinessDay& d)
                 { return d.Flows.Costs(); }, i64{});
            fill("Result", [](const BusinessDay& d)
                 { return d.Flows.Result(); }, i64{});
            return complete;
        }

        // The day in progress moves with the ledger and the guests too, which leave
        // the other economy views as they are.
        void RefreshBusinessDays(Scene& scene, Component* economy)
        {
            auto& views = scene.GetGameState().Views;
            if (!economy)
            {
                if (views.GetVersion(kBusinessDaysView) == 0 || views.GetRowCount(kBusinessDaysView) != 0)
                    (void)PublishBusinessDays(views, scene, nullptr);
                return;
            }
            const auto* ledger = Ledger::Find(scene);
            const auto* guests = Guests::Find(scene);
            const std::array<u64, 3> now{ economy->Revision, ledger ? ledger->Revision : 0, guests ? guests->Revision : 0 };
            if (now == economy->PublishedDays && views.GetVersion(kBusinessDaysView) != 0)
                return;
            if (PublishBusinessDays(views, scene, economy))
                economy->PublishedDays = now;
            else if (!std::exchange(economy->ViewErrorReported, true))
                OLO_ERROR("[Kestrel.Economy] Failed to publish the {} view.", kBusinessDaysView);
        }

        void Publish(Scene& scene, Timestep)
        {
            Component* economy = Find(scene);
            RefreshBusinessDays(scene, economy);
            const auto content = Content::ForScene(scene);
            const u64 contentKey = content ? content->GetFingerprint().Value : 0;
            auto& views = scene.GetGameState().Views;

            if (economy)
            {
                RefreshOutlook(scene, *economy, contentKey);
                const auto publishedStage = views.GetColumn<u32>(kDemandView, "DistressStage");
                const auto publishedMonths = views.GetColumn<u32>(kDemandView, "ConsecutiveDistressMonths");
                const EffectiveDistressState liveDistress = EffectiveDistress(scene, *economy);
                const bool distressMatches = publishedStage.size() == 1 &&
                                             publishedStage[0] == static_cast<u32>(liveDistress.Stage) &&
                                             publishedMonths.size() == 1 &&
                                             publishedMonths[0] == liveDistress.ConsecutiveMonths;
                if (economy->PublishedRevision == economy->Revision && economy->PublishedContent == contentKey &&
                    views.GetVersion(kDemandView) != 0 && distressMatches)
                    return;
            }
            else if (views.GetVersion(kDemandView) != 0)
            {
                const auto present = views.GetColumn<u32>(kDemandView, "Present");
                const u32 expectedPasses = content ? static_cast<u32>(content->GetDefinitions(Content::kPassProduct).Num()) : 0u;
                if (present.size() == 1 && present[0] == 0 && views.GetRowCount(kLoansView) == 0 &&
                    views.GetRowCount(kPassProductsView) == expectedPasses)
                    return;
            }

            const bool okPasses = content ? PublishPassProducts(views, *content, economy)
                                          : views.BeginPublish(kPassProductsView, 0).IsValid();
            const bool okDemand = PublishDemand(views, scene, content.get(), economy);
            const bool okLoans = PublishLoans(views, economy);
            const bool okOutlook = PublishOutlook(views, economy);
            if (!okPasses || !okDemand || !okLoans || !okOutlook)
            {
                if (economy && !std::exchange(economy->ViewErrorReported, true))
                    OLO_ERROR("[Kestrel.Economy] Failed to publish one or more Kestrel.Economy views.");
                return;
            }
            if (economy)
            {
                economy->PublishedRevision = economy->Revision;
                economy->PublishedContent = contentKey;
            }
        }
    } // namespace

    // ── Public queries & commands ───────────────────────────────────────────

    const KestrelEconomyComponent* Find(const Scene& scene)
    {
        const Component* found = nullptr;
        u64 foundId = 0;
        auto view = scene.GetAllEntitiesWith<IDComponent, Component>();
        for (const auto entity : view)
        {
            const auto id = static_cast<u64>(view.get<IDComponent>(entity).ID);
            if (!found || id < foundId)
            {
                found = &view.get<Component>(entity);
                foundId = id;
            }
        }
        return found;
    }

    KestrelEconomyComponent* Find(Scene& scene)
    {
        return const_cast<KestrelEconomyComponent*>(Find(std::as_const(scene)));
    }

    Ledger::OperatingLines OperatingTotals(const Ledger::BookRecord& book)
    {
        return Ledger::GroupOperating([&book](Ledger::Account account)
                                      { return Ledger::Balance(book, account); });
    }

    std::optional<BusinessDay> CurrentBusinessDay(const Scene& scene)
    {
        const Component* economy = Find(scene);
        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
        if (!economy || !book || economy->DayOpeningStart == kNoBusinessDay)
            return std::nullopt;

        BusinessDay day;
        day.DayStart = economy->DayOpeningStart;
        day.Candidates = economy->CandidatesToday;
        day.SeasonPassVisitors = economy->SeasonPassVisitorsToday;
        // Not simply the price in force: a change after the arrivals is the next day's.
        const u64 asked = economy->DayPassAskedToday;
        day.DayPassPrice = asked > 0 ? static_cast<Ledger::Money>((static_cast<u64>(economy->DayPassAskedSum) + asked / 2) / asked)
                                     : PrimaryDayPassPrice(scene).value_or(0);
        if (const auto content = Content::ForScene(scene))
        {
            for (const PassPriceRecord& pass : economy->Passes)
            {
                const ContentDefinition* product = content->Find(pass.ProductId.ToView());
                if (product)
                    (PassKindOf(*product) == PassKind::Season ? day.SeasonPassesSold : day.DayPassesSold) += pass.SoldToday;
            }
        }
        if (const auto* guests = Guests::Find(scene))
        {
            day.Visitors = guests->ArrivedToday;
            day.Meals = guests->Day.Meals;
            day.Satisfaction = guests->ArrivedToday > 0 ? Guests::Satisfaction(*guests) : 0;
            const auto worst = std::ranges::max_element(guests->Day.Complaints);
            if (*worst > 0)
            {
                day.TopComplaint = static_cast<u32>(worst - guests->Day.Complaints.begin()) + 1;
                day.TopComplaintGuests = *worst;
            }
        }
        day.Flows = OperatingTotals(*book) - economy->DayOpening;
        return day;
    }

    KestrelEconomyComponent& Ensure(Scene& scene)
    {
        if (Component* existing = Find(scene))
            return *existing;
        return Simulation::WorldEntity(scene).AddComponent<Component>();
    }

    Ledger::Money EffectivePassPrice(const Scene& scene, std::string_view productId)
    {
        const Component* economy = Find(scene);
        if (economy)
        {
            if (const PassPriceRecord* record = FindPassRecord(*economy, productId); record && record->HasCustomPrice)
                return record->Price;
        }
        if (const auto content = Content::ForScene(scene))
        {
            if (const ContentDefinition* def = content->Find(productId); def && def->Type.ToView() == Content::kPassProduct)
                return def->GetInteger("DefaultPrice").value_or(0);
        }
        return 0;
    }

    std::optional<Ledger::Money> PrimaryDayPassPrice(const Scene& scene)
    {
        const auto content = Content::ForScene(scene);
        if (!content)
            return std::nullopt;
        const ContentDefinition* primaryDay = PrimaryPassOfKind(*content, PassKind::Day);
        if (!primaryDay)
            return std::nullopt;
        return EffectivePriceFrom(Find(scene), *primaryDay);
    }

    i32 PriceUtilityDelta(Ledger::Money effectivePrice, Ledger::Money referencePrice, i64 elasticityBp) noexcept
    {
        const u64 e = static_cast<u64>(std::clamp<i64>(elasticityBp, 0, 1'000'000));
        if (effectivePrice == referencePrice || e == 0)
            return 0;

        const bool discount = effectivePrice < referencePrice;
        const u64 uRef = static_cast<u64>(std::max<i64>(1, referencePrice));
        const u64 absDiff = discount
                                ? (static_cast<u64>(referencePrice) - static_cast<u64>(effectivePrice))
                                : (static_cast<u64>(effectivePrice) - static_cast<u64>(referencePrice));

        constexpr u64 kMaxMagnitude = 200;
        const u64 q = absDiff / uRef;
        const u64 r = absDiff % uRef;
        if (q >= (kMaxMagnitude * 100 + e - 1) / e)
            return discount ? static_cast<i32>(kMaxMagnitude) : -static_cast<i32>(kMaxMagnitude);

        const u64 wholeHundredths = q * e;
        u64 fracHundredths = 0;
        u64 unusedRem = 0;
        MulDivRemU64(r, e, uRef, fracHundredths, unusedRem);
        const u64 magnitude = std::min<u64>(kMaxMagnitude, (wholeHundredths + fracHundredths) / 100);
        return discount ? static_cast<i32>(magnitude) : -static_cast<i32>(magnitude);
    }

    std::array<u32, 3> AbilityShares(const ContentDatabase* content)
    {
        const auto model = content ? ReadEconomyModel(*content) : std::nullopt;
        return AbilitySharesOf(model.value_or(EconomyParameters{}));
    }

    GuestForecast ForecastGuests(const Scene& scene, u64 dayStart, Guests::RoutingCache& scratch, u64* guestsADay)
    {
        if (guestsADay)
            *guestsADay = 0;
        const Component* economy = Find(scene);
        const auto content = Content::ForScene(scene);
        const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
        if (!economy || !maybeModel)
            return {};
        const EconomyParameters& model = *maybeModel;
        const auto* clock = Clock::Find(scene);
        const CalendarConfig config = clock ? Clock::ConfigOf(*clock) : CalendarConfig{};
        const CalendarDate date = Calendar::DateOf(dayStart, config);
        const auto [from, to] = ArrivalWindow(scene, config, dayStart);
        const u32 season = SeasonMultiplierBp(date, config, model);
        if (season == 0 || to <= from)
            return {};
        // As the runs will be then: open runs have had their morning sweep.
        Guests::RefreshRouting(scene, scratch, dayStart + config.LiftsOpenSecond, true);
        const Offers resort = EvaluateOffers(scene, *content, model, scratch, config, from, to);
        if (guestsADay)
            *guestsADay = resort.GuestsADay;

        const auto weights = TierWeightsFromBandShares(AbilitySharesOf(model));
        const u64 weightSum = std::max<u64>(1, weights[0] + weights[1] + weights[2]);
        const auto byTier = [&](u64 people)
        {
            std::array<u64, 3> tiers{};
            for (u32 t = 0; t < 3; ++t)
                tiers[t] = people / weightSum * weights[t] + people % weightSum * weights[t] / weightSum;
            return tiers;
        };
        const auto regional = byTier(MarketSize(*economy, model.BaseDailyCandidates) * WeekdayMultiplierBp(date, model) / 10'000 * season / 10'000);
        const auto returning = byTier((economy->ReturningPool * model.ReturnDailyVisitBasisPoints + 5'000) / 10'000);
        const auto holders = byTier(economy->ActiveSeasonPassHolders * model.SeasonPassDailyVisitBasisPoints / 10'000);

        const ContentDefinition* dayPass = PrimaryPassOfKind(*content, PassKind::Day);
        const Ledger::Money price = dayPass ? EffectivePriceFrom(economy, *dayPass) : 0;
        const std::optional<i32> pricePoints =
            dayPass ? std::optional<i32>(PriceUtilityDelta(price, ReferencePriceFrom(*dayPass), dayPass->GetInteger("ElasticityBasisPoints").value_or(0))) : std::nullopt;
        // Those whose budget covers the pass, per thousand: budgets are drawn evenly.
        constexpr i64 kBudgets = Guests::Tuning::kBudgetMax - Guests::Tuning::kBudgetMin;
        const u64 pay = static_cast<u64>(std::clamp<i64>((static_cast<i64>(Guests::Tuning::kBudgetMax) - price) * 1'000 / kBudgets, 0, 1'000));

        const auto visitors = [&](i32 noise, i32 weather)
        {
            const Interest interest = InterestIn(resort, model, noise, EvaluateSnowModifier(scene, model) + weather, pricePoints);
            return (Wanting(regional, interest.Regional) + Wanting(returning, interest.Returning)) * pay / 1'000 + Wanting(holders, interest.Holders);
        };
        const i32 noise = static_cast<i32>(model.DailyNoisePoints);
        const u64 least = visitors(-noise, -model.BadWeatherPenalty) * (100 - kForecastSpreadPercent) / 100;
        const u64 most = visitors(noise, model.ClearWeatherBonus) * (100 + kForecastSpreadPercent) / 100;
        // In steps of 1, 2 or 5 times a power of ten, at least two of them.
        const auto step = [](u64 value)
        {
            u64 at = 1;
            for (u32 i = 0;; ++i)
            {
                const u64 next = i % 3 == 1 ? at / 2 * 5 : at * 2;
                if (next * 2 > value)
                    return at;
                at = next;
            }
        };
        const u64 down = step(least), up = step(most);
        return { least / down * down, (most + up - 1) / up * up };
    }

    u32 VisitShareBasisPoints(i32 visitUtility, i32 noVisitUtility) noexcept
    {
        const i32 best = std::max(visitUtility, noVisitUtility);
        const u32 visitGap = static_cast<u32>(std::min<i64>(static_cast<i64>(best) - visitUtility, kMaxPointGap));
        const u32 stayGap = static_cast<u32>(std::min<i64>(static_cast<i64>(best) - noVisitUtility, kMaxPointGap));
        const u64 wVisit = kWeight[visitGap];
        const u64 wStay = kWeight[stayGap];
        return static_cast<u32>((wVisit * 10'000ull + (wVisit + wStay) / 2) / (wVisit + wStay));
    }

    GameCommandVerdict ValidateSetPassPrice(const Scene& scene, const SetPassPriceCommand& command)
    {
        std::string reason;
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return Verdict::Refuse(std::move(reason));
        const ContentDefinition* pass = content->Find(command.Product);
        if (!pass || pass->Type.ToView() != Content::kPassProduct)
            return Verdict::Refuse("This pass product is not in this world's content.");
        if (command.Price < 0 || command.Price > kMaxPassPrice)
            return Verdict::Refuse(std::format("Pass price must be between 0 and {}.", kMaxPassPriceWhole));
        if (const Component* economy = Find(scene))
        {
            const std::string_view passId = pass->Id.ToView();
            if (!FindPassRecord(*economy, passId))
            {
                const u32 reserved = MissingPrimaryPassSlots(*content, *economy, passId);
                if (static_cast<u32>(economy->Passes.Num()) + 1 + reserved > kMaxPassOverrides)
                    return Verdict::Refuse("The world already holds the maximum number of pass price records.");
            }
        }
        return Verdict::Accept();
    }

    GameCommandVerdict ApplySetPassPrice(Scene& scene, const SetPassPriceCommand& command)
    {
        if (const auto verdict = ValidateSetPassPrice(scene, command); !verdict.Accepted)
            return verdict;
        const auto content = Content::ForScene(scene);
        const ContentDefinition& pass = *content->Find(command.Product);
        Component& economy = Ensure(scene);
        PassPriceRecord& record = EnsurePassRecord(economy, pass.Id.ToView(), pass.GetInteger("DefaultPrice").value_or(0));
        record.Price = command.Price;
        record.HasCustomPrice = true;
        ++economy.Revision;

        // Keep Kestrel.Guests' DayPassPrice column aligned with the primary day pass
        // in economy-driven worlds without overriding manual arrival sources.
        if (const ContentDefinition* primaryDay = PrimaryPassOfKind(*content, PassKind::Day);
            primaryDay && primaryDay->Id == pass.Id)
        {
            if (const KestrelGuestsComponent* existingGuests = Guests::Find(scene); existingGuests && existingGuests->Sources.IsEmpty())
            {
                KestrelGuestsComponent& guests = Guests::Ensure(scene);
                guests.DayPassPrice = command.Price;
                ++guests.Revision;
            }
        }
        return Verdict::Accept();
    }

    GameCommandVerdict ValidateLegacyDayPassPrice(const Scene& scene, Ledger::Money price)
    {
        std::string reason;
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return Verdict::Refuse(std::move(reason));
        const ContentDefinition* primaryDay = PrimaryPassOfKind(*content, PassKind::Day);
        if (!primaryDay)
            return Verdict::Refuse("This world's content defines no primary day pass product.");
        return ValidateSetPassPrice(scene, SetPassPriceCommand{ ContentRef::FromId(primaryDay->Id.ToView()), price });
    }

    GameCommandVerdict ApplyLegacyDayPassPrice(Scene& scene, Ledger::Money price)
    {
        if (const auto verdict = ValidateLegacyDayPassPrice(scene, price); !verdict.Accepted)
            return verdict;
        const auto content = Content::ForScene(scene);
        const ContentDefinition* primaryDay = PrimaryPassOfKind(*content, PassKind::Day);
        const auto verdict = ApplySetPassPrice(scene, SetPassPriceCommand{ ContentRef::FromId(primaryDay->Id.ToView()), price });
        if (!verdict.Accepted)
            return verdict;
        KestrelGuestsComponent& guests = Guests::Ensure(scene);
        guests.DayPassPrice = price;
        ++guests.Revision;
        return Verdict::Accept();
    }

    GameCommandVerdict ValidateDrawLoan(const Scene& scene, const DrawLoanCommand& command)
    {
        std::string reason;
        const auto content = Content::ForScene(scene, &reason);
        if (!content)
            return Verdict::Refuse(std::move(reason));
        const ContentDefinition* product = content->Find(command.Product);
        if (!product || product->Type.ToView() != Content::kLoanProduct)
            return Verdict::Refuse("This loan product is not in this world's content.");
        const auto maybeModel = ReadEconomyModel(*content);
        if (!maybeModel)
            return Verdict::Refuse("The world's content defines no EconomyModel.");
        if (MonthClosePending(scene))
            return Verdict::Refuse(std::string(kMonthClosePending));

        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
        if (!book)
            return Verdict::Refuse("The resort's ledger book is not open.");
        const Ledger::LedgerMonth month = CurrentMonth(scene);
        if (!month.IsValid() || month.ToIndex() <= book->ClosedThrough)
            return Verdict::Refuse("The current ledger month is closed.");

        const Ledger::Money minDraw = product->GetInteger("MinDraw").value_or(100);
        const Ledger::Money maxPrincipal = product->GetInteger("MaxPrincipal").value_or(0);
        if (command.Principal <= 0 || command.Principal < minDraw)
            return Verdict::Refuse(std::format("{} lends at least {} at a time.", NameOf(*product), minDraw / Ledger::kMinorUnitsPerWhole));
        if (command.Principal > maxPrincipal)
            return Verdict::Refuse(std::format("{} lends at most {}.", NameOf(*product), maxPrincipal / Ledger::kMinorUnitsPerWhole));

        const Component* economy = Find(scene);
        if (economy)
        {
            if (static_cast<u32>(economy->Loans.Num()) >= kMaxActiveLoans)
                return Verdict::Refuse("The resort already holds the maximum number of active loans.");
            if (economy->NextLoanId == 0 || economy->NextLoanId == std::numeric_limits<u64>::max())
                return Verdict::Refuse("The loan ID space is exhausted.");
        }

        Ledger::Money productActive = 0;
        Ledger::Money standardActive = 0;
        if (economy)
        {
            for (const LoanRecord& loan : economy->Loans)
            {
                if (loan.ProductId == product->Id)
                    productActive += loan.Principal;
                if (!loan.DistressFacility)
                    standardActive += loan.Principal;
            }
        }
        if (command.Principal > maxPrincipal - productActive)
            return Verdict::Refuse(std::format("{} lends at most {}, and {} of it is left.", NameOf(*product), maxPrincipal / Ledger::kMinorUnitsPerWhole,
                                               std::max<Ledger::Money>(0, maxPrincipal - productActive) / Ledger::kMinorUnitsPerWhole));

        const Component defaults;
        const Component& effective = economy ? *economy : defaults;
        const DistressMode mode = ModeOf(effective);
        const bool isDistress = product->GetString("Availability").value_or("Standard") == "Distress";

        const DistressStage effectiveStage = EffectiveDistress(scene, effective).Stage;

        if (!isDistress)
        {
            if (mode == DistressMode::Soft && effectiveStage == DistressStage::Restructuring)
                return Verdict::Refuse("New standard loans are frozen while the resort is in restructuring; repay overdue debt or use emergency restructuring credit.");
            if (command.Principal > maybeModel->MaxStandardDebt - standardActive)
                return Verdict::Refuse("Drawing this loan would exceed the resort's standard borrowing limit.");
        }
        else
        {
            if (mode != DistressMode::Soft)
                return Verdict::Refuse("This game offers no emergency restructuring credit.");
            if (effectiveStage == DistressStage::Healthy)
                return Verdict::Refuse("Emergency restructuring credit is only offered when the resort is illiquid or restructuring.");
            if (command.Principal > maybeModel->SoftDistressCreditLimit - effective.DistressAssistanceUsed)
                return Verdict::Refuse("The resort has used its emergency restructuring credit limit.");
        }

        return Verdict::Accept();
    }

    GameCommandVerdict ApplyDrawLoan(Scene& scene, const DrawLoanCommand& command)
    {
        if (const auto verdict = ValidateDrawLoan(scene, command); !verdict.Accepted)
            return verdict;
        const auto content = Content::ForScene(scene);
        const ContentDefinition& product = *content->Find(command.Product);
        const auto maybeModel = ReadEconomyModel(*content);
        const Ledger::LedgerMonth month = CurrentMonth(scene);

        auto* ledger = Ledger::Find(scene);
        if (const auto error = Ledger::DrawLoan(*ledger, kBook, month, command.Principal); error != Ledger::PostingError::None)
            return Verdict::Refuse(std::string(Ledger::Describe(error)));

        Component& economy = Ensure(scene);
        const bool isDistress = product.GetString("Availability").value_or("Standard") == "Distress";
        LoanRecord record;
        record.LoanId = economy.NextLoanId++;
        record.ProductId = product.Id;
        record.Principal = command.Principal;
        record.OriginalPrincipal = command.Principal;
        record.AnnualInterestBasisPoints = static_cast<u32>(product.GetInteger("AnnualInterestBasisPoints").value_or(0));
        record.TermMonths = static_cast<u32>(std::max<i64>(1, product.GetInteger("TermMonths").value_or(12)));
        record.MonthsElapsed = 0;
        record.OriginatedMonthIndex = month.ToIndex();
        record.InterestRemainder = 0;
        record.DistressFacility = isDistress;

        const auto at = std::lower_bound(economy.Loans.begin(), economy.Loans.end(), record.LoanId,
                                         [](const LoanRecord& existing, u64 key)
                                         { return existing.LoanId < key; });
        economy.Loans.Insert(std::move(record), static_cast<i32>(at - economy.Loans.begin()));
        if (isDistress)
            economy.DistressAssistanceUsed += command.Principal;

        RefreshDistressInstant(scene, economy, maybeModel ? &*maybeModel : nullptr);
        ++economy.Revision;
        return Verdict::Accept();
    }

    GameCommandVerdict ValidateRepayLoan(const Scene& scene, const RepayLoanCommand& command)
    {
        if (MonthClosePending(scene))
            return Verdict::Refuse(std::string(kMonthClosePending));
        if (command.Amount <= 0)
            return Verdict::Refuse("Loan repayment amount must be greater than zero.");

        const Component* economy = Find(scene);
        const LoanRecord* loan = economy ? FindLoanRecord(*economy, command.LoanId) : nullptr;
        if (!loan)
            return Verdict::Refuse("No active loan with that ID exists.");
        if (command.Amount > loan->Principal)
            return Verdict::Refuse("The repayment exceeds this loan's remaining principal.");

        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, kBook) : nullptr;
        if (!book)
            return Verdict::Refuse("The resort's ledger book is not open.");
        const Ledger::LedgerMonth month = CurrentMonth(scene);
        if (!month.IsValid() || month.ToIndex() <= book->ClosedThrough)
            return Verdict::Refuse("The current ledger month is closed.");
        if (Ledger::Balance(*book, Ledger::Account::Cash) < command.Amount)
            return Verdict::Refuse("Insufficient cash in the resort ledger to repay that principal.");
        if (Ledger::Balance(*book, Ledger::Account::Loans) < command.Amount)
            return Verdict::Refuse("Repayment exceeds the ledger's outstanding loan balance.");

        return Verdict::Accept();
    }

    GameCommandVerdict ApplyRepayLoan(Scene& scene, const RepayLoanCommand& command)
    {
        if (const auto verdict = ValidateRepayLoan(scene, command); !verdict.Accepted)
            return verdict;
        auto* ledger = Ledger::Find(scene);
        if (const auto error = Ledger::RepayLoan(*ledger, kBook, CurrentMonth(scene), command.Amount);
            error != Ledger::PostingError::None)
            return Verdict::Refuse(std::string(Ledger::Describe(error)));

        Component& economy = Ensure(scene);
        const i32 index = FindLoanIndex(economy, command.LoanId);
        if (index >= 0)
        {
            economy.Loans[index].Principal -= command.Amount;
            if (economy.Loans[index].Principal <= 0)
                economy.Loans.RemoveAt(index, 1, EAllowShrinking::No);
        }

        const auto content = Content::ForScene(scene);
        const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
        RefreshDistressInstant(scene, economy, maybeModel ? &*maybeModel : nullptr);
        ++economy.Revision;
        return Verdict::Accept();
    }

    GameCommandVerdict ValidateSetDistressMode(const Scene&, const SetDistressModeCommand& command)
    {
        if (command.Mode > 1 || command.Reserved != 0)
            return Verdict::Refuse("Distress mode must be 0 (Off) or 1 (Soft) with Reserved = 0.");
        return Verdict::Accept();
    }

    void ApplySetDistressMode(Scene& scene, const SetDistressModeCommand& command)
    {
        if (!ValidateSetDistressMode(scene, command).Accepted)
            return;
        Component& economy = Ensure(scene);
        economy.DistressSetting = command.Mode;
        const auto content = Content::ForScene(scene);
        const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
        RefreshDistressInstant(scene, economy, maybeModel ? &*maybeModel : nullptr);
        ++economy.Revision;
    }

    namespace
    {
        // A month's interest on a loan, with what is below a minor unit carried to the next
        // month. Empty when it leaves the range of Money.
        std::optional<Ledger::Money> ChargeInterest(LoanRecord& loan)
        {
            const Ledger::Money bps = static_cast<Ledger::Money>(loan.AnnualInterestBasisPoints);
            if (bps <= 0)
                return 0;
            const Ledger::Money whole = (loan.Principal / kInterestDivisor) * bps;
            const Ledger::Money partial = (loan.Principal % kInterestDivisor) * bps + loan.InterestRemainder;
            const Ledger::Money extra = partial / kInterestDivisor;
            if (whole > std::numeric_limits<Ledger::Money>::max() - extra)
                return std::nullopt;
            loan.InterestRemainder = partial % kInterestDivisor;
            return whole + extra;
        }
    } // namespace

    Ledger::Money LoanPaymentsUntil(const KestrelEconomyComponent& economy, const CalendarConfig& config, u64 now, u64 until)
    {
        constexpr Ledger::Money kMost = std::numeric_limits<Ledger::Money>::max();
        TArray<LoanRecord> loans = economy.Loans;
        const CalendarDate today = Calendar::DateOf(now, config);
        Ledger::Money total = 0;
        for (i32 closing = Ledger::LedgerMonth{ today.Year, today.Month }.ToIndex(); !loans.IsEmpty(); ++closing)
        {
            const auto next = Ledger::LedgerMonth::FromIndex(closing + 1);
            const u64 boundary = Calendar::SecondsOf(next.Year, next.Month, 1, 0, config);
            if (boundary > until || boundary <= now)
                break;
            for (LoanRecord& loan : loans)
            {
                if (loan.Principal <= 0 || closing < loan.OriginatedMonthIndex)
                    continue;
                total = Ledger::ClampedAdd(total, ChargeInterest(loan).value_or(kMost));
                if (++loan.MonthsElapsed >= loan.TermMonths)
                    total = Ledger::ClampedAdd(total, std::exchange(loan.Principal, 0));
            }
        }
        return total;
    }

    Ledger::PostingError SettleMonthClose(Scene& scene, Ledger::LedgerMonth closingMonth, bool* outSettled)
    {
        if (outSettled)
            *outSettled = false;
        Component* economy = Find(scene);
        auto* ledger = Ledger::Find(scene);
        if (!economy || !ledger)
            return Ledger::PostingError::None;
        const Ledger::BookRecord* existingBook = Ledger::FindBook(*ledger, kBook);
        if (!existingBook || closingMonth.ToIndex() <= existingBook->ClosedThrough)
            return Ledger::PostingError::None;
        if (outSettled)
            *outSettled = true;

        // 0. Settle any queued season-pass revenue belonging to closingMonth (or earlier)
        // before closingMonth is sealed, so a refused posting can never slip into the next month.
        if (economy->UnpostedSeasonRevenue > 0)
        {
            const Ledger::LedgerMonth revenueMonth = economy->UnpostedSeasonRevenueMonthIndex >= 0
                                                         ? Ledger::LedgerMonth::FromIndex(economy->UnpostedSeasonRevenueMonthIndex)
                                                         : closingMonth;
            if (revenueMonth.ToIndex() <= closingMonth.ToIndex())
            {
                if (const auto error = Ledger::RecordRevenue(*ledger, kBook, revenueMonth,
                                                             Ledger::RevenueCategory::PassSales, economy->UnpostedSeasonRevenue);
                    error != Ledger::PostingError::None)
                    return error;
                economy->UnpostedSeasonRevenue = 0;
                economy->UnpostedSeasonRevenueMonthIndex = -1;
                economy->RevenueErrorReported = false;
            }
        }

        // 1. Charge monthly interest on every active loan originated on or before closingMonth.
        for (LoanRecord& loan : economy->Loans)
        {
            if (loan.Principal <= 0 || closingMonth.ToIndex() < loan.OriginatedMonthIndex)
                continue;
            const auto interest = ChargeInterest(loan);
            if (!interest)
                return Ledger::PostingError::Overflow;
            if (*interest > 0)
            {
                if (const auto error = Ledger::PayInterest(*ledger, kBook, closingMonth, *interest);
                    error != Ledger::PostingError::None)
                    return error;
            }
            ++loan.MonthsElapsed;
        }

        // 2. Mature due loans against available positive cash (never forcing a surprise takeover; AUD-11).
        for (i32 i = 0; i < economy->Loans.Num();)
        {
            LoanRecord& loan = economy->Loans[i];
            if (loan.MonthsElapsed >= loan.TermMonths && loan.Principal > 0)
            {
                const Ledger::BookRecord* bookNow = Ledger::FindBook(*ledger, kBook);
                const Ledger::Money cashNow = bookNow ? Ledger::Balance(*bookNow, Ledger::Account::Cash) : 0;
                const Ledger::Money outstandingInBook = bookNow ? Ledger::Balance(*bookNow, Ledger::Account::Loans) : 0;
                const Ledger::Money repayable = std::min({ loan.Principal, std::max<Ledger::Money>(0, cashNow), outstandingInBook });
                if (repayable > 0)
                {
                    if (const auto error = Ledger::RepayLoan(*ledger, kBook, closingMonth, repayable);
                        error != Ledger::PostingError::None)
                        return error;
                    loan.Principal -= repayable;
                }
                if (loan.Principal == 0)
                {
                    economy->Loans.RemoveAt(i, 1, EAllowShrinking::No);
                    continue;
                }
            }
            ++i;
        }

        ++economy->Revision;
        return Ledger::PostingError::None;
    }

    void EvaluateMonthCloseDistress(Scene& scene, Ledger::LedgerMonth closingMonth, bool* outEnteredRestructuring)
    {
        if (outEnteredRestructuring)
            *outEnteredRestructuring = false;
        Component* economy = Find(scene);
        const auto* ledger = Ledger::Find(scene);
        if (!economy || !ledger)
            return;

        // 3. Evaluate monthly financial distress state against the completed post-depreciation sheet (AUD-11).
        const auto content = Content::ForScene(scene);
        const auto maybeModel = content ? ReadEconomyModel(*content) : std::nullopt;
        const DistressStage priorStage = economy->Stage;

        if (ModeOf(*economy) == DistressMode::Off)
        {
            economy->Stage = DistressStage::Healthy;
            economy->ConsecutiveDistressMonths = 0;
        }
        else if (const Ledger::BookRecord* bookAfter = Ledger::FindBook(*ledger, kBook))
        {
            const Ledger::BalanceSheet sheet = Ledger::GetBalanceSheet(*bookAfter);
            const bool overdue = HasOverdueLoan(*economy);
            const Ledger::Money threshold = maybeModel ? maybeModel->IlliquidityCashThreshold : 0;
            const u32 grace = maybeModel ? maybeModel->DistressGraceMonths : 1;

            if (economy->Stage == DistressStage::Restructuring)
            {
                if (RecoveredFromRestructuring(sheet, overdue))
                {
                    economy->Stage = DistressStage::Healthy;
                    economy->ConsecutiveDistressMonths = 0;
                }
                else if ((sheet.Cash < 0 || overdue) && economy->ConsecutiveDistressMonths < std::numeric_limits<u32>::max())
                {
                    ++economy->ConsecutiveDistressMonths;
                }
            }
            else if (sheet.Cash < 0 || overdue)
            {
                if (economy->ConsecutiveDistressMonths < std::numeric_limits<u32>::max())
                    ++economy->ConsecutiveDistressMonths;

                const bool deepInsolvency = sheet.Cash <= -threshold &&
                                            (sheet.TotalEquity < 0 || economy->ConsecutiveDistressMonths >= grace);
                const bool sustainedShortfall = economy->ConsecutiveDistressMonths > grace &&
                                                (sheet.Cash < 0 || overdue);
                if (deepInsolvency || sustainedShortfall || (overdue && sheet.Cash <= 0))
                    economy->Stage = DistressStage::Restructuring;
                else
                    economy->Stage = DistressStage::Illiquid;
            }
            else
            {
                economy->Stage = DistressStage::Healthy;
                economy->ConsecutiveDistressMonths = 0;
            }
        }

        const bool enteredRestructuring = priorStage != DistressStage::Restructuring && economy->Stage == DistressStage::Restructuring;
        if (outEnteredRestructuring)
        {
            *outEnteredRestructuring = enteredRestructuring;
        }
        else if (enteredRestructuring)
        {
            if (auto* clock = Clock::Find(scene))
                (void)Clock::RaiseAlert(clock->State, kDistressRestructuringAlertCode, static_cast<u64>(closingMonth.ToIndex()));
        }

        ++economy->Revision;
    }

    void RefreshDistressRecovery(Scene& scene)
    {
        if (Component* economy = Find(scene))
            RefreshDistressRecovery(scene, *economy);
    }

    void Digest(const Scene& scene, CanonicalHasher& hasher)
    {
        const Component* economy = Find(scene);
        hasher.WriteU8(economy ? 1 : 0);
        if (!economy)
            return;

        hasher.WriteU32(economy->DistressSetting);
        hasher.WriteU64(economy->NextLoanId);
        hasher.WriteU64(economy->ActiveSeasonPassHolders);
        hasher.WriteU64(economy->SeasonHolderParticipationCredit);
        hasher.WriteU64(economy->SeasonPassPurchaseCredit);
        hasher.WriteU64(economy->ReturningPool);
        hasher.WriteU64(economy->ReturningCandidatesToday);
        for (const u64 c : economy->RegionalCandidatesByTier)
            hasher.WriteU64(c);
        for (const u64 c : economy->ReturningCandidatesByTier)
            hasher.WriteU64(c);
        for (const u64 c : economy->SeasonHolderCandidatesByTier)
            hasher.WriteU64(c);
        for (const i64 c : economy->RegionalTierCredit)
            hasher.WriteI64(c);
        for (const i64 c : economy->ReturningTierCredit)
            hasher.WriteI64(c);
        for (const i64 c : economy->SeasonHolderTierCredit)
            hasher.WriteI64(c);
        hasher.WriteI64(economy->UnpostedSeasonRevenue);
        hasher.WriteI32(economy->UnpostedSeasonRevenueMonthIndex);
        hasher.WriteU64(economy->EvaluatedDayStart);
        hasher.WriteU64(economy->SeasonPassEvaluatedDayStart);
        hasher.WriteI32(economy->DailyNoise);
        for (const u64 c : economy->CandidateCredit)
            hasher.WriteU64(c);
        for (const u64 c : economy->VisitCredit)
            hasher.WriteU64(c);
        for (const u64 c : economy->ReturningCandidateCredit)
            hasher.WriteU64(c);
        for (const u64 c : economy->ReturningVisitCredit)
            hasher.WriteU64(c);
        for (const u64 c : economy->SeasonHolderCredit)
            hasher.WriteU64(c);
        for (const u64 c : economy->SeasonVisitCredit)
            hasher.WriteU64(c);
        hasher.WriteU64(economy->CandidatesToday);
        hasher.WriteU64(economy->VisitingToday);
        hasher.WriteU64(economy->ChoseNotToVisitToday);
        hasher.WriteU64(economy->ReturningVisitorsToday);
        hasher.WriteU64(economy->SeasonPassVisitorsToday);
        hasher.WriteI32(economy->SnowModifierPoints);
        hasher.WriteI32(economy->WeatherModifierPoints);
        hasher.WriteU32(economy->WeekdayBasisPoints);
        hasher.WriteU32(economy->SeasonBasisPoints);
        hasher.WriteU8(static_cast<u8>(economy->Stage));
        hasher.WriteU32(economy->ConsecutiveDistressMonths);
        hasher.WriteI64(economy->DistressAssistanceUsed);

        hasher.WriteU64(static_cast<u64>(economy->Passes.Num()));
        for (const PassPriceRecord& pass : economy->Passes)
        {
            hasher.WriteString(pass.ProductId.ToView());
            hasher.WriteI64(pass.Price);
            hasher.WriteU8(pass.HasCustomPrice ? 1 : 0);
            hasher.WriteU64(pass.SoldToday);
            hasher.WriteI64(pass.RevenueToday);
        }

        hasher.WriteU64(static_cast<u64>(economy->Loans.Num()));
        for (const LoanRecord& loan : economy->Loans)
        {
            hasher.WriteU64(loan.LoanId);
            hasher.WriteString(loan.ProductId.ToView());
            hasher.WriteI64(loan.Principal);
            hasher.WriteI64(loan.OriginalPrincipal);
            hasher.WriteU32(loan.AnnualInterestBasisPoints);
            hasher.WriteU32(loan.TermMonths);
            hasher.WriteU32(loan.MonthsElapsed);
            hasher.WriteI32(loan.OriginatedMonthIndex);
            hasher.WriteI64(loan.InterestRemainder);
            hasher.WriteU8(loan.DistressFacility ? 1 : 0);
        }

        const auto writeFlows = [&hasher](const Ledger::OperatingLines& flows)
        {
            for (const Ledger::Money amount : { flows.Passes, flows.Food, flows.OtherIncome, flows.Wages, flows.Lifts, flows.Snow, flows.OtherCosts })
                hasher.WriteI64(amount);
        };
        hasher.WriteU32(economy->MarketPercent);
        hasher.WriteU32(economy->KnownBasisPoints);
        hasher.WriteU32(economy->ToldBasisPoints);
        hasher.WriteI32(economy->KnownChange);
        hasher.WriteU64(economy->DayPassAskedToday);
        hasher.WriteI64(economy->DayPassAskedSum);
        hasher.WriteU64(economy->DayOpeningStart);
        writeFlows(economy->DayOpening);
        const i32 digested = std::min(economy->Days.Num(), kDigestedBusinessDays);
        hasher.WriteU64(static_cast<u64>(digested));
        for (i32 i = economy->Days.Num() - digested; i < economy->Days.Num(); ++i)
        {
            const BusinessDay& day = economy->Days[i];
            for (const u64 count : { day.DayStart, day.Candidates, day.Visitors, day.SeasonPassVisitors, day.DayPassesSold,
                                     day.SeasonPassesSold, day.Meals, day.TopComplaintGuests })
                hasher.WriteU64(count);
            hasher.WriteI64(day.DayPassPrice);
            writeFlows(day.Flows);
            hasher.WriteU32(day.Satisfaction);
            hasher.WriteU32(day.TopComplaint);
        }
    }

    Clock::SceneListener ClockListener()
    {
        static constexpr std::array writes{ kStateChannel };
        static constexpr std::array domains{ RngDomain::Economy };
        return {
            .Name = "Economy",
            .Writes = writes,
            .RngDomains = domains,
            .NextTick = &NextTick,
            .Tick = &Tick,
            .Event = &OnEvent,
        };
    }

    void Register(GameModuleRegistry& registry)
    {
        registry.SetSaveGameSerializer<Component>(&SerializeSave);

        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .After(Ledger::kPublishSystem)
            .Reads(kStateChannel)
            .Reads(Ledger::kStateChannel)
            .Reads(Guests::kStateChannel)
            .Reads(Clock::kClockChannel)
            .Writes(kViewChannel);

        registry.AddCommand<SetPassPriceCommand>(std::string(kSetPassPriceCommand), &ValidateSetPassPrice, &ApplySetPassPrice);
        registry.AddCommand<DrawLoanCommand>(std::string(kDrawLoanCommand), &ValidateDrawLoan, &ApplyDrawLoan);
        registry.AddCommand<RepayLoanCommand>(std::string(kRepayLoanCommand), &ValidateRepayLoan, &ApplyRepayLoan);
        registry.AddCommand<SetDistressModeCommand>(std::string(kSetDistressModeCommand), &ValidateSetDistressMode, &ApplySetDistressMode);

        registry.AddStateView({ std::string(kPassProductsView),
                                { { "ProductKey", GameViewColumnType::U64 },
                                  { "Kind", GameViewColumnType::U32 },
                                  { "DefaultPrice", GameViewColumnType::I64 },
                                  { "ReferencePrice", GameViewColumnType::I64 },
                                  { "EffectivePrice", GameViewColumnType::I64 },
                                  { "HasCustomPrice", GameViewColumnType::U32 },
                                  { "ExpectedVisitsPerSeason", GameViewColumnType::U32 },
                                  { "ElasticityBasisPoints", GameViewColumnType::U32 },
                                  { "SoldToday", GameViewColumnType::U64 },
                                  { "RevenueToday", GameViewColumnType::I64 } } });

        registry.AddStateView({ std::string(kDemandView),
                                { { "Present", GameViewColumnType::U32 },
                                  { "CandidatesToday", GameViewColumnType::U64 },
                                  { "VisitingToday", GameViewColumnType::U64 },
                                  { "ChoseNotToVisitToday", GameViewColumnType::U64 },
                                  { "ReturningPool", GameViewColumnType::U64 },
                                  { "ReturningVisitorsToday", GameViewColumnType::U64 },
                                  { "ActiveSeasonPassHolders", GameViewColumnType::U64 },
                                  { "SeasonPassVisitorsToday", GameViewColumnType::U64 },
                                  { "DayPassAskedToday", GameViewColumnType::U64 },
                                  { "SnowModifierPoints", GameViewColumnType::I32 },
                                  { "WeatherModifierPoints", GameViewColumnType::I32 },
                                  { "WeekdayBasisPoints", GameViewColumnType::U32 },
                                  { "SeasonBasisPoints", GameViewColumnType::U32 },
                                  { "DistressMode", GameViewColumnType::U32 },
                                  { "DistressStage", GameViewColumnType::U32 },
                                  { "ConsecutiveDistressMonths", GameViewColumnType::U32 },
                                  { "DistressAssistanceUsed", GameViewColumnType::I64 },
                                  { "DistressAssistanceRemaining", GameViewColumnType::I64 },
                                  { "UnpostedSeasonRevenue", GameViewColumnType::I64 } } });

        registry.AddStateView({ std::string(kOutlookView),
                                { { "TomorrowLow", GameViewColumnType::U64 },
                                  { "TomorrowHigh", GameViewColumnType::U64 },
                                  { "SaturdayLow", GameViewColumnType::U64 },
                                  { "SaturdayHigh", GameViewColumnType::U64 },
                                  { "GuestsADay", GameViewColumnType::U64 },
                                  { "BottleneckLift", GameViewColumnType::U64 },
                                  { "BottleneckWaitSeconds", GameViewColumnType::U32 },
                                  { "KnownBasisPoints", GameViewColumnType::U32 },
                                  { "ToldBasisPoints", GameViewColumnType::U32 },
                                  { "KnownChange", GameViewColumnType::I32 },
                                  { "TopComplaint", GameViewColumnType::U32 },
                                  { "TopComplaintGuests", GameViewColumnType::U64 },
                                  { "GuestsWhoTold", GameViewColumnType::U64 } } });

        registry.AddStateView({ std::string(kBusinessDaysView),
                                { { "Closed", GameViewColumnType::U32 },
                                  { "DayStart", GameViewColumnType::U64 },
                                  { "Candidates", GameViewColumnType::U64 },
                                  { "Visitors", GameViewColumnType::U64 },
                                  { "StayedHome", GameViewColumnType::U64 },
                                  { "SeasonPassVisitors", GameViewColumnType::U64 },
                                  { "DayPassesSold", GameViewColumnType::U64 },
                                  { "SeasonPassesSold", GameViewColumnType::U64 },
                                  { "Meals", GameViewColumnType::U64 },
                                  { "Satisfaction", GameViewColumnType::U32 },
                                  { "TopComplaint", GameViewColumnType::U32 },
                                  { "TopComplaintGuests", GameViewColumnType::U64 },
                                  { "DayPassPrice", GameViewColumnType::I64 },
                                  { "PassSales", GameViewColumnType::I64 },
                                  { "FoodSales", GameViewColumnType::I64 },
                                  { "OtherIncome", GameViewColumnType::I64 },
                                  { "Income", GameViewColumnType::I64 },
                                  { "Wages", GameViewColumnType::I64 },
                                  { "LiftCosts", GameViewColumnType::I64 },
                                  { "SnowCosts", GameViewColumnType::I64 },
                                  { "OtherCosts", GameViewColumnType::I64 },
                                  { "Costs", GameViewColumnType::I64 },
                                  { "Result", GameViewColumnType::I64 } } });

        registry.AddStateView({ std::string(kLoansView),
                                { { "LoanId", GameViewColumnType::U64 },
                                  { "ProductKey", GameViewColumnType::U64 },
                                  { "Principal", GameViewColumnType::I64 },
                                  { "OriginalPrincipal", GameViewColumnType::I64 },
                                  { "AnnualInterestBasisPoints", GameViewColumnType::U32 },
                                  { "TermMonths", GameViewColumnType::U32 },
                                  { "MonthsElapsed", GameViewColumnType::U32 },
                                  { "OriginatedYear", GameViewColumnType::I32 },
                                  { "OriginatedMonth", GameViewColumnType::U32 },
                                  { "DistressFacility", GameViewColumnType::U32 } } });
    }
} // namespace Kestrel::Economy
