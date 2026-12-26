#pragma once

// The season's end (#2179, the owner's decision of 26 December 2026): when the last skiing day is
// over the clock stops once (KestrelClockSystem.cpp) and one page says how the season went and what
// the months until the next one cost. Everything here is read from what the game keeps anyway:
// the business days, the rating's days, the ledger and the construction records. Nothing is saved.

#include "Kestrel/Ledger/KestrelLedgerTypes.h"

#include "OloEngine/Core/Base.h"

#include <optional>
#include <string_view>

namespace OloEngine
{
    class GameModuleRegistry;
    class Scene;
} // namespace OloEngine

namespace Kestrel
{
    struct CalendarConfig;
}

namespace Kestrel::SeasonEnd
{
    // One season of the calendar: from its first midnight to the midnight after its last day.
    struct Span
    {
        u64 OpenedAt = 0; // the world's start, when it began within the season
        u64 ClosedAt = 0;
        u64 PreviousClose = 0; // the end of the season before it, or the world's start

        [[nodiscard]] auto operator==(const Span&) const -> bool = default;
    };

    // The last season that is over at `now`; nothing before the first one is.
    [[nodiscard]] std::optional<Span> LastSeason(u64 now, const CalendarConfig& config) noexcept;

    // The next midnight that begins this date, after `now`.
    [[nodiscard]] u64 NextMidnightOf(u32 month, u32 day, u64 now, const CalendarConfig& config) noexcept;

    // What a rating before the season is. A new resort has none on its opening day: then
    // the page names the first one the season brought.
    enum class FirstRating : u8
    {
        None,
        AtOpening,
        DuringSeason,
    };

    struct Summary
    {
        Span Season;
        // Business days counted. Fewer than the season had when the log does not reach back to
        // its first one, as in a save of a build that kept fewer days: then every total is of
        // the days from FirstDay on, and the page says so.
        u64 Days = 0;
        u64 FirstDay = 0;
        u64 Guests = 0;
        Ledger::Money Income = 0;
        Ledger::Money Costs = 0;    // of running the resort: the business days' costs
        Ledger::Money Interest = 0; // charged at the month ends within the season
        // The days with the highest and the lowest result; the earlier one of two equals.
        u64 BestDay = 0;
        Ledger::Money BestResult = 0;
        u64 WorstDay = 0;
        Ledger::Money WorstResult = 0;
        FirstRating Before = FirstRating::None;
        u64 BeforeDay = 0;
        u32 RatingBefore = 0; // 0 to 1000
        bool Rated = false;
        u32 RatingAfter = 0;
        // Built since the season before ended, and still standing.
        u32 Lifts = 0;
        u32 Pistes = 0;
        u32 Buildings = 0;
        Ledger::Money BuildingCost = 0;
        // What loans take from now on: until 1 November, the day a new game starts on, and
        // until the next season opens. All other costs come with an open lift, but for snow
        // guns and groomers, which work whenever the weather lets them.
        Ledger::Money LoansUntilAutumn = 0;
        Ledger::Money LoansUntilOpening = 0;
        bool SnowWork = false;

        [[nodiscard]] Ledger::Money Result() const noexcept
        {
            return Ledger::ClampedSubtract(Income, Ledger::ClampedAdd(Costs, Interest));
        }
    };

    // Nothing before the first season is over, or in a world without an economy.
    [[nodiscard]] std::optional<Summary> Summarize(const OloEngine::Scene& scene);

    // One row once a season is over, none before; every column is an i64.
    inline constexpr std::string_view kView = "Kestrel.SeasonSummary";
    inline constexpr std::string_view kPublishSystem = "Kestrel.SeasonSummaryPublish";

    void Register(OloEngine::GameModuleRegistry& registry);
} // namespace Kestrel::SeasonEnd
