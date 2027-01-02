#include "OloEnginePCH.h"

#include "Kestrel/Reputation/KestrelReputationAudit.h"

#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Reputation/KestrelReputation.h"

#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::ReputationAudit
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        using namespace Reputation;

        constexpr std::array<const char*, kCategories> kCategoryNames{ "snow", "pistes", "lifts", "comfort", "value", "safety" };
        constexpr std::array<const char*, kCauses> kCauseNames{ "bare_runs", "icy_runs", "crud_runs", "soft_runs", "too_hard_runs", "crowded_runs",
                                                                "nothing_to_ski", "long_waits", "hunger", "cold", "fatigue", "dear_pass", "crashes",
                                                                "injuries", "slow_rescue", "stranded", "pistes_early" };

        // A cause's points are whole, so all of them can be off by a point of a quarter
        // of the rating each, in hundredths, and the rating by half a point.
        constexpr i64 kRoundingHundredths = kCauses * 25 + 50;

        // The economy logs every day's visitors on its own. From the day the resort is
        // rated, each such day with visitors is the next entry of the day log.
        Json CheckDays(const Scene& scene, const KestrelReputationComponent& reputation)
        {
            const auto* economy = Economy::Find(scene);
            if (!economy)
                return "the world has no business days to compare with";
            u64 visitors = 0;
            std::vector<std::pair<u64, u64>> expected;
            for (const Economy::BusinessDay& day : economy->Days)
            {
                if (day.Visitors == 0)
                    continue;
                visitors += day.Visitors;
                if (visitors >= Tuning::kMinimumGuests)
                    expected.emplace_back(day.DayStart, day.Visitors);
            }
            if (visitors != reputation.GuestsRated)
                return std::format("{} visitors in the business days, {} rated", visitors, reputation.GuestsRated);
            const sizet logged = static_cast<sizet>(reputation.Days.Num());
            if (logged != std::min(expected.size(), static_cast<sizet>(kMaxRatedDays)))
                return std::format("{} days with visitors, {} logged", expected.size(), logged);
            for (sizet i = 0; i < logged; ++i)
            {
                const RatedDay& day = reputation.Days[static_cast<i32>(i)];
                const auto& [start, guests] = expected[expected.size() - logged + i];
                if (day.DayStart != start || day.Guests != guests)
                    return std::format("day {} logged {} guests, the business day {} had {}", day.DayStart, day.Guests, start, guests);
            }
            return true;
        }
    } // namespace

    void Inspect(const Scene& scene, Json& metrics, Json& invariants)
    {
        const auto* reputation = Find(scene);
        if (!reputation)
            return;
        const Assessment now = Assess(reputation->Memory);

        Json categories = Json::object();
        for (u32 i = 0; i < kCategories; ++i)
            categories[kCategoryNames[i]] = now.Scores[i] == kNoScore ? Json(nullptr) : Json(now.Scores[i]);
        Json causes = Json::object();
        i64 missing = 0;
        for (u32 i = 0; i < kCauses; ++i)
        {
            missing += now.Causes[i].RatingHundredths;
            causes[kCauseNames[i]] = { { "share_per_million", now.Causes[i].SharePerMillion }, { "rating_hundredths", now.Causes[i].RatingHundredths } };
        }
        Json days = Json::array();
        for (const RatedDay& day : reputation->Days)
            days.push_back({ { "day_start", day.DayStart }, { "guests", day.Guests }, { "rating", day.Rating }, { "day_rating", day.DayRating } });

        invariants["reputation_days"] = CheckDays(scene, *reputation);
        const i64 expected = now.Known ? static_cast<i64>(kFullScore - now.Rating) * 100 : 0;
        invariants["reputation_explained"] = std::abs(expected - missing) <= kRoundingHundredths
                                                 ? Json(true)
                                                 : Json(std::format("the rating lacks {} hundredths and its causes explain {}", expected, missing));
        metrics["reputation"] = {
            { "rated", IsRated(*reputation) },
            { "rating", now.Rating },
            { "stars", static_cast<f64>(now.Rating) / 200.0 },
            { "guests_rated", reputation->GuestsRated },
            { "categories", std::move(categories) },
            { "causes", std::move(causes) },
            { "days", std::move(days) },
        };
    }
} // namespace Kestrel::ReputationAudit
