#pragma once

// The resort's reputation and star rating (issue #1860, G-11).
//
//   what guests experienced today          Guests::DayReport, Patrol::ResponseDay and Inputs
//     -> each cause's share of the guests or runs
//     -> remembered, recent days most      Evidence, at midnight
//     -> points each cause costs           Assess
//     -> six category reputations          1000 less their causes
//     -> one rating, shown as 0 to 5 stars their weighted average
//
// Every step is a sum, so the stars missing from five are exactly the causes the
// panel lists. All integer arithmetic; it draws no random number.
//
// Nothing in the simulation reads the result. Guests choose a resort by its lifts,
// runs, snow, weather and prices (Kestrel::Economy, G-03), never by its stars. The
// code that decides for guests includes KestrelReputationInputs.h only.
//
// The contract is OloEditor/KestrelProject/docs/gameplay/reputation.md.

#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Reputation/KestrelReputationComponent.h"

#include "OloEngine/Core/Base.h"

#include <array>
#include <string_view>

namespace OloEngine
{
    class CanonicalHasher;
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct KestrelGuestsComponent;
}

namespace Kestrel::Reputation
{
    // Every number is an EXP-05 placeholder; none is human-playtested.
    namespace Tuning
    {
        // Fewer guests than this say nothing about a resort yet.
        inline constexpr u64 kMinimumGuests = 50;
        // Each new day with guests fades the older ones by 1/16: half of what is
        // remembered is from the last 11 such days. A closed season fades nothing.
        inline constexpr u64 kMemoryDays = 16;
        // The change the panel names is against this many rated days ago.
        inline constexpr i32 kTrendDays = 7;
        // Injured guests who on average waited no longer than this were reached promptly;
        // a day that left them all to the mountain rescue is as bad as it gets.
        inline constexpr u64 kPromptRescueSeconds = 10 * 60;
        inline constexpr u64 kSlowRescueSeconds = Patrol::Tuning::kOutsideHelpSeconds;

        // A lift queue this short costs nothing. From there each queue costs in proportion,
        // up to one this long, and the lifts lose what the day's average queue does.
        inline constexpr u64 kShortWaitSeconds = 5 * 60;
        inline constexpr u64 kWorstWaitSeconds = 45 * 60;

        // Percent of the rating, by Category. Snow leads: it is what the game is about (D-21).
        inline constexpr std::array<u32, kCategories> kWeights{ 25, 20, 20, 15, 10, 10 };
    } // namespace Tuning

    enum class Base : u8
    {
        Guests, // the share is of the day's guests
        Runs,   // the share is of the day's runs
    };

    struct CauseRule
    {
        Category Of = Category::Snow;
        Base Share = Base::Guests;
        // Points the category loses when the share is 100 %. Past 1000 a category is
        // at nothing before everyone is affected: a crash for one guest in twenty is
        // already a bad name.
        u32 Points = 0;
    };

    // By Cause.
    inline constexpr std::array<CauseRule, kCauses> kRules{ {
        { Category::Snow, Base::Runs, 1'000 },      // BareRuns
        { Category::Snow, Base::Runs, 800 },        // IcyRuns
        { Category::Snow, Base::Runs, 250 },        // CrudRuns
        { Category::Snow, Base::Runs, 400 },        // SoftRuns
        { Category::Pistes, Base::Runs, 1'500 },    // TooHardRuns
        { Category::Pistes, Base::Runs, 1'000 },    // CrowdedRuns
        { Category::Pistes, Base::Guests, 1'000 },  // NothingToSki
        { Category::Lifts, Base::Guests, 1'000 },   // LongWaits: the average queue's length, not a head count
        { Category::Comfort, Base::Guests, 1'000 }, // Hunger
        { Category::Comfort, Base::Guests, 700 },   // Cold
        { Category::Comfort, Base::Guests, 500 },   // Fatigue
        { Category::Value, Base::Guests, 1'000 },   // DearPass
        { Category::Safety, Base::Guests, 5'000 },  // Crashes
        { Category::Safety, Base::Guests, 40'000 }, // Injuries
        { Category::Safety, Base::Guests, 300 },    // SlowRescue
        { Category::Safety, Base::Guests, 10'000 }, // Stranded
        { Category::Pistes, Base::Guests, 150 },    // PistesEarly: a little, a twenty-minute queue for all costs more than twice that
    } };

    // What happened to the guests and what helps, in words: what the rating panel and the list
    // of problems (Problems.h) both show. Empty for no cause.
    struct Words
    {
        std::string_view What;
        std::string_view Helps;
    };
    // `guns`: Snow::HasGunResearch, whether making snow is advice.
    [[nodiscard]] Words Describe(Cause cause, bool guns);

    // 1000 is five stars.
    inline constexpr u32 kFullScore = 1'000;
    inline constexpr u32 kPerMillion = 1'000'000;
    inline constexpr u64 kEvidenceScale = 1'024;
    // More than a day can hold; bounds every sum below (and a save's).
    inline constexpr u64 kMaxDailyCount = u64{ 1 } << 28;
    inline constexpr u64 kMaxEvidence = kMaxDailyCount * kEvidenceScale * Tuning::kMemoryDays;

    // One day's guests, runs and how many of them each cause touched.
    struct DayCounts
    {
        u64 Guests = 0;
        u64 Runs = 0;
        std::array<u64, kCauses> Causes{};
        // What an average adds to its whole count, in 1/kEvidenceScale of a guest: the eighth
        // that a normal queue costs is felt with seven guests too.
        std::array<u32, kCauses> Fractions{};
    };

    struct CauseEffect
    {
        u32 SharePerMillion = 0;  // of the guests or runs, as its rule says
        u32 Points = 0;           // what it takes from its category's 1000
        u32 RatingHundredths = 0; // what that takes from the rating's 1000, in 1/100
    };

    struct Assessment
    {
        bool Known = false; // there is evidence at all
        u32 Rating = 0;     // 0 to 1000
        // kNoScore for a category without evidence: it is left out of the rating.
        std::array<u32, kCategories> Scores{};
        std::array<CauseEffect, kCauses> Causes{};
    };

    // Adds a day to what is remembered. A base without a count today keeps its
    // memory: a day without guests says nothing.
    void Remember(Evidence& memory, const DayCounts& day);

    // The reputation the evidence supports. Pure.
    [[nodiscard]] Assessment Assess(const Evidence& memory);

    // What only the midnight that ends a day finds: guests still on the mountain, whom
    // staff bring home, and how many of them lie injured.
    struct Overnight
    {
        u64 StillOut = 0;
        u64 Injured = 0;
    };

    // The day in progress. Null guests (a world without any) count nothing. `rescues` is
    // the ski patrol's record of the same day, empty in a world without a patrol.
    [[nodiscard]] DayCounts CountsOf(const KestrelGuestsComponent* guests, const Inputs& inputs, const Patrol::ResponseDay& rescues = {},
                                     const Overnight& overnight = {});

    // Rated: enough guests have been here to say anything.
    [[nodiscard]] bool IsRated(const KestrelReputationComponent& reputation);

    [[nodiscard]] const KestrelReputationComponent* Find(const OloEngine::Scene& scene);
    // The scene's reputation, created on the world entity when it has none: switches
    // reputation on.
    KestrelReputationComponent& Ensure(OloEngine::Scene& scene);

    // ── Views ───────────────────────────────────────────────────────────────

    // One row with the component, none without: Rated u32, Rating u32 (0 to 1000),
    // Change i32 (against ChangeDays rated days ago), ChangeDays u32 (0: no earlier
    // day), GuestsRated u64, GuestsNeeded u64, GuestsToday u64, RunsToday u64,
    // TodayKnown u32, TodayRating u32 (today's guests alone, so far).
    inline constexpr std::string_view kView = "Kestrel.Reputation";
    // One row per Category: Category u32, WeightPercent u32, Known u32, Score u32,
    // Change i32, TodayKnown u32, TodayScore u32.
    inline constexpr std::string_view kCategoriesView = "Kestrel.ReputationCategories";
    // One row per Cause: Cause u32, Category u32, OfRuns u32 (the share is of runs,
    // not of guests), SharePerMillion u32, RatingHundredths u32, TodaySharePerMillion u32.
    inline constexpr std::string_view kCausesView = "Kestrel.ReputationCauses";

    inline constexpr std::string_view kPublishSystem = "Kestrel.ReputationPublish";
    inline constexpr std::string_view kDigestSection = "Kestrel.Reputation";

    void Digest(const OloEngine::Scene& scene, OloEngine::CanonicalHasher& hasher);

    // The save-game serializer, the publisher and the views. There is no command:
    // a reputation is earned.
    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::Reputation
