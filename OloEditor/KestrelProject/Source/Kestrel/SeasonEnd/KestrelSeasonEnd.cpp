#include "OloEnginePCH.h"

#include "Kestrel/SeasonEnd/KestrelSeasonEnd.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Reputation/KestrelReputation.h"
#include "Kestrel/Snow/KestrelFairWinter.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameModule.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::SeasonEnd
{
    using namespace OloEngine;

    namespace
    {
        void AddDays(Summary& summary, const KestrelEconomyComponent& economy)
        {
            for (const Economy::BusinessDay& day : economy.Days)
            {
                if (day.DayStart < summary.Season.OpenedAt || day.DayStart >= summary.Season.ClosedAt)
                    continue;
                if (summary.Days == 0)
                    summary.FirstDay = day.DayStart;
                summary.Guests += day.Visitors;
                summary.Income = Ledger::ClampedAdd(summary.Income, day.Flows.Income());
                summary.Costs = Ledger::ClampedAdd(summary.Costs, day.Flows.Costs());
                const Ledger::Money result = day.Flows.Result();
                if (summary.Days == 0 || result > summary.BestResult)
                {
                    summary.BestDay = day.DayStart;
                    summary.BestResult = result;
                }
                if (summary.Days == 0 || result < summary.WorstResult)
                {
                    summary.WorstDay = day.DayStart;
                    summary.WorstResult = result;
                }
                ++summary.Days;
            }
        }

        // Interest is charged as a month closes, at the midnight after it.
        void AddInterest(Summary& summary, const KestrelLedgerComponent& ledger, const CalendarConfig& config)
        {
            if (summary.Days == 0)
                return;
            const CalendarDate opened = Calendar::DateOf(summary.FirstDay, config);
            const CalendarDate closed = Calendar::DateOf(summary.Season.ClosedAt, config);
            const i32 last = Ledger::LedgerMonth{ closed.Year, closed.Month }.ToIndex();
            for (i32 month = Ledger::LedgerMonth{ opened.Year, opened.Month }.ToIndex(); month < last; ++month)
                summary.Interest = Ledger::ClampedAdd(summary.Interest, Ledger::MonthSummary(ledger, Construction::kBook, Ledger::LedgerMonth::FromIndex(month)).Interest);
        }

        void AddRating(Summary& summary, const KestrelReputationComponent& reputation)
        {
            const Reputation::RatedDay* first = nullptr;
            u64 logged = 0;
            for (const Reputation::RatedDay& day : reputation.Days)
            {
                logged += day.Guests;
                if (day.DayStart >= summary.Season.ClosedAt)
                    continue;
                summary.Rated = true;
                summary.RatingAfter = day.Rating;
                if (day.DayStart < summary.Season.OpenedAt)
                {
                    summary.Before = FirstRating::AtOpening;
                    summary.BeforeDay = day.DayStart;
                    summary.RatingBefore = day.Rating;
                }
                else if (!first)
                    first = &day;
            }
            // The first day in the log is the resort's first rating only if no day before it
            // was dropped: without one, fewer guests than a rating needs came before it.
            if (summary.Before == FirstRating::None && first && reputation.GuestsRated < logged + Reputation::Tuning::kMinimumGuests)
            {
                summary.Before = FirstRating::DuringSeason;
                summary.BeforeDay = first->DayStart;
                summary.RatingBefore = first->Rating;
            }
        }

        void AddConstruction(Summary& summary, const KestrelConstructionComponent& site)
        {
            for (const Construction::Record& record : site.Records)
            {
                if (!record.Present)
                    continue;
                const auto definition = record.Definition.ToView();
                summary.SnowWork |= record.Status == Construction::Lifecycle::Green && record.Closures == 0 &&
                                    (definition == "kestrel.building.groomer_depot" || definition == "kestrel.building.snow_gun");
                // Second 0 is what a map began with.
                if (record.BuiltAt == 0 || record.BuiltAt < summary.Season.PreviousClose || record.BuiltAt >= summary.Season.ClosedAt)
                    continue;
                summary.Lifts += record.Kind == Construction::Kind::Lift ? 1 : 0;
                summary.Pistes += record.Kind == Construction::Kind::Trail ? 1 : 0;
                summary.Buildings += record.Kind == Construction::Kind::Building ? 1 : 0;
                // Levelled ground and cleared forest are paid for, too.
                summary.BuildingCost = Ledger::ClampedAdd(summary.BuildingCost, record.Paid);
            }
        }

        struct Column
        {
            const char* Name;
            i64 (*Read)(const Summary&);
        };

        constexpr std::array kColumns{
            Column{ "OpenedAt", [](const Summary& s)
                    { return static_cast<i64>(s.Season.OpenedAt); } },
            Column{ "ClosedAt", [](const Summary& s)
                    { return static_cast<i64>(s.Season.ClosedAt); } },
            Column{ "PreviousClose", [](const Summary& s)
                    { return static_cast<i64>(s.Season.PreviousClose); } },
            Column{ "Days", [](const Summary& s)
                    { return static_cast<i64>(s.Days); } },
            Column{ "Guests", [](const Summary& s)
                    { return static_cast<i64>(s.Guests); } },
            Column{ "Earned", [](const Summary& s)
                    { return s.Income; } },
            Column{ "Spent", [](const Summary& s)
                    { return Ledger::ClampedAdd(s.Costs, s.Interest); } },
            Column{ "Result", [](const Summary& s)
                    { return s.Result(); } },
            Column{ "BestDay", [](const Summary& s)
                    { return static_cast<i64>(s.BestDay); } },
            Column{ "BestResult", [](const Summary& s)
                    { return s.BestResult; } },
            Column{ "WorstDay", [](const Summary& s)
                    { return static_cast<i64>(s.WorstDay); } },
            Column{ "WorstResult", [](const Summary& s)
                    { return s.WorstResult; } },
            Column{ "FirstRating", [](const Summary& s)
                    { return static_cast<i64>(s.Before); } },
            Column{ "FirstRatingDay", [](const Summary& s)
                    { return static_cast<i64>(s.BeforeDay); } },
            Column{ "RatingBefore", [](const Summary& s)
                    { return static_cast<i64>(s.RatingBefore); } },
            Column{ "Rated", [](const Summary& s)
                    { return i64{ s.Rated ? 1 : 0 }; } },
            Column{ "RatingAfter", [](const Summary& s)
                    { return static_cast<i64>(s.RatingAfter); } },
            Column{ "Lifts", [](const Summary& s)
                    { return static_cast<i64>(s.Lifts); } },
            Column{ "Pistes", [](const Summary& s)
                    { return static_cast<i64>(s.Pistes); } },
            Column{ "Buildings", [](const Summary& s)
                    { return static_cast<i64>(s.Buildings); } },
            Column{ "BuildingCost", [](const Summary& s)
                    { return s.BuildingCost; } },
            Column{ "LoansUntilAutumn", [](const Summary& s)
                    { return s.LoansUntilAutumn; } },
            Column{ "LoansUntilOpening", [](const Summary& s)
                    { return s.LoansUntilOpening; } },
            Column{ "SnowWork", [](const Summary& s)
                    { return i64{ s.SnowWork ? 1 : 0 }; } },
        };

        void Publish(Scene& scene, Timestep)
        {
            auto& views = scene.GetGameState().Views;
            const auto summary = Summarize(scene);
            if (!summary)
            {
                if (views.GetVersion(kView) == 0 || views.GetRowCount(kView) != 0)
                    (void)views.BeginPublish(kView, 0);
                return;
            }
            // The page is laid out again only when a number on it has changed.
            const bool current = std::ranges::all_of(kColumns, [&](const Column& column)
                                                     {
                                                         const auto shown = views.GetColumn<i64>(kView, column.Name);
                                                         return shown.size() == 1 && shown[0] == column.Read(*summary); });
            if (current)
                return;
            auto writer = views.BeginPublish(kView, 1);
            if (!writer.IsValid())
                return;
            for (const Column& column : kColumns)
            {
                if (const auto cell = writer.Column<i64>(column.Name); cell.size() == 1)
                    cell[0] = column.Read(*summary);
            }
        }
    } // namespace

    u64 NextMidnightOf(u32 month, u32 day, u64 now, const CalendarConfig& config) noexcept
    {
        const i32 year = Calendar::DateOf(now, config).Year;
        const u64 thisYear = Calendar::SecondsOf(year, month, day, 0, config);
        return thisYear > now ? thisYear : Calendar::SecondsOf(year + 1, month, day, 0, config);
    }

    std::optional<Span> LastSeason(u64 now, const CalendarConfig& config) noexcept
    {
        i32 year = Calendar::DateOf(now, config).Year;
        const auto closeOf = [&](i32 of)
        { return Calendar::SecondsOf(of, config.SkiSeasonCloseMonth, config.SkiSeasonCloseDay, 0, config); };
        if (closeOf(year) > now)
            --year;
        // A date before the world's start answers second 0.
        const u64 close = closeOf(year);
        if (close == 0)
            return std::nullopt;
        u64 open = Calendar::SecondsOf(year, config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay, 0, config);
        if (open >= close)
            open = Calendar::SecondsOf(year - 1, config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay, 0, config);
        return Span{ .OpenedAt = open, .ClosedAt = close, .PreviousClose = closeOf(year - 1) };
    }

    std::optional<Summary> Summarize(const Scene& scene)
    {
        const auto* clock = Clock::Find(scene);
        const auto* economy = Economy::Find(scene);
        if (!clock || !economy)
            return std::nullopt;
        const CalendarConfig config = Clock::ConfigOf(*clock);
        if (!IsCalendarConfigUsable(config))
            return std::nullopt;
        // Not before the clock has delivered the season's end: the last day is closed by then.
        const auto season = LastSeason(std::min(clock->State.Now, clock->State.CalendarCursor), config);
        if (!season)
            return std::nullopt;

        Summary summary{ .Season = *season };
        AddDays(summary, *economy);
        if (const auto* ledger = Ledger::Find(scene))
            AddInterest(summary, *ledger, config);
        if (const auto* reputation = Reputation::Find(scene))
            AddRating(summary, *reputation);
        if (const auto* site = Construction::Find(scene))
            AddConstruction(summary, *site);

        const u64 now = clock->State.Now;
        const u64 opening = NextMidnightOf(config.SkiSeasonOpenMonth, config.SkiSeasonOpenDay, now, config);
        // No earlier than the season that ended: once the next one runs, these months are over.
        if (now >= season->ClosedAt && Calendar::PhaseAt(now, config) == OperatingPhase::OffSeason)
        {
            summary.LoansUntilOpening = Economy::LoanPaymentsUntil(*economy, config, now, opening);
            const u64 autumn = NextMidnightOf(Snow::kNewGameCalendar.StartMonth, Snow::kNewGameCalendar.StartDay, now, config);
            summary.LoansUntilAutumn = autumn < opening ? Economy::LoanPaymentsUntil(*economy, config, now, autumn) : 0;
        }
        return summary;
    }

    void Register(GameModuleRegistry& registry)
    {
        std::vector<GameStateViewColumnDecl> columns;
        columns.reserve(kColumns.size());
        for (const Column& column : kColumns)
            columns.push_back({ column.Name, GameViewColumnType::I64 });
        registry.AddStateView({ std::string(kView), std::move(columns) });
        // Ahead of the scripts: the page opens on the frame the clock stops.
        registry.AddSystem(std::string(kPublishSystem), &Publish)
            .Before("Scripts")
            .Reads(Clock::kClockChannel)
            .Reads(Economy::kStateChannel)
            .Reads(Ledger::kStateChannel)
            .Reads(Reputation::kStateChannel)
            .Reads("Kestrel.ConstructionState")
            .Writes("Kestrel.SeasonSummaryView");
    }
} // namespace Kestrel::SeasonEnd
