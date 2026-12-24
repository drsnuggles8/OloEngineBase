#include "OloEnginePCH.h"

#include "Kestrel/Simulation/KestrelBusinessAudit.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Economy/KestrelEconomy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Ledger/KestrelLedger.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelCalendar.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Scene/Scene.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <vector>

namespace Kestrel::BusinessAudit
{
    using namespace OloEngine;

    namespace
    {
        using Json = nlohmann::json;
        using Economy::BusinessDay;
        using Ledger::OperatingLines;

        // The days the investment is judged on: two weeks either side, so both
        // sides hold the same weekdays.
        constexpr u32 kComparedDays = 14;

        void Add(OperatingLines& total, const OperatingLines& flows)
        {
            total.Passes += flows.Passes;
            total.Food += flows.Food;
            total.OtherIncome += flows.OtherIncome;
            total.Wages += flows.Wages;
            total.Lifts += flows.Lifts;
            total.Snow += flows.Snow;
            total.OtherCosts += flows.OtherCosts;
        }

        // The same accounts from the ledger's own month totals.
        OperatingLines FlowsOf(const Ledger::PeriodSummary& month)
        {
            using Ledger::Account;
            OperatingLines flows;
            flows.Passes = month.Flow(Account::PassSales);
            flows.Food = month.Flow(Account::FoodAndBeverage);
            flows.OtherIncome = month.Revenue - flows.Passes - flows.Food;
            flows.Wages = month.Flow(Account::Wages);
            flows.Lifts = month.Flow(Account::Energy) + month.Flow(Account::Maintenance);
            flows.Snow = month.Flow(Account::Snowmaking) + month.Flow(Account::Grooming);
            flows.OtherCosts = month.OperatingExpenses - flows.Wages - flows.Lifts - flows.Snow;
            return flows;
        }

        Json Describe(const OperatingLines& flows)
        {
            return { { "passes", flows.Passes }, { "food", flows.Food }, { "other_income", flows.OtherIncome }, { "income", flows.Income() }, { "wages", flows.Wages }, { "lifts", flows.Lifts }, { "snow", flows.Snow }, { "other_costs", flows.OtherCosts }, { "costs", flows.Costs() }, { "result", flows.Result() } };
        }

        Json Describe(const Ledger::PeriodSummary& period)
        {
            return { { "revenue", period.Revenue }, { "operating_expenses", period.OperatingExpenses }, { "operating_profit", period.OperatingProfit }, { "interest", period.Interest }, { "depreciation", period.Depreciation }, { "net_profit", period.NetProfit }, { "capex", period.Capex }, { "net_cash_flow", period.NetCashFlow } };
        }

        // Average of a run of days, for the before and after of one investment.
        Json Average(const std::vector<BusinessDay>& days, u64 from, u64 to)
        {
            u64 count = 0, visitors = 0, meals = 0, mood = 0, candidates = 0;
            i64 income = 0, result = 0;
            for (const BusinessDay& day : days)
            {
                if (day.DayStart < from || day.DayStart >= to)
                    continue;
                ++count;
                visitors += day.Visitors;
                candidates += day.Candidates;
                meals += day.Meals;
                mood += day.Satisfaction * day.Visitors;
                income += day.Flows.Income();
                result += day.Flows.Result();
            }
            const auto share = [count](auto total)
            { return count > 0 ? static_cast<f64>(total) / static_cast<f64>(count) : 0.0; };
            return { { "days", count }, { "candidates", share(candidates) }, { "visitors", share(visitors) }, { "meals", share(meals) }, { "satisfaction", visitors > 0 ? static_cast<f64>(mood) / static_cast<f64>(visitors) : 0.0 }, { "income_minor", share(income) }, { "result_minor", share(result) } };
        }

        Json Verdict(bool holds, std::string problem)
        {
            return holds ? Json(true) : Json(std::move(problem));
        }
    } // namespace

    void Observe(const Scene& scene, Json& metrics)
    {
        const auto* guests = Guests::Find(scene);
        if (!guests)
            return;
        auto& peak = metrics["season_peak_present"];
        peak = std::max(peak.is_null() ? 0u : peak.get<u32>(), guests->PeakToday);
    }

    void Inspect(const Scene& scene, const Json& config, Json& metrics, Json& invariants)
    {
        const auto* economy = Economy::Find(scene);
        const auto* clock = Clock::Find(scene);
        const auto* ledger = Ledger::Find(scene);
        const auto* book = ledger ? Ledger::FindBook(*ledger, Construction::kBook) : nullptr;
        const auto content = Content::ForScene(scene);
        if (!economy || !clock || !book || !content)
        {
            invariants["business_present"] = "the world has no economy, clock, book or content";
            return;
        }
        const CalendarConfig calendar = Clock::ConfigOf(*clock);

        std::vector<BusinessDay> days(economy->Days.begin(), economy->Days.end());
        const u64 today = clock->State.Now - clock->State.Now % kSecondsPerDay;
        bool contiguous = true;
        for (sizet i = 0; i < days.size(); ++i)
            contiguous = contiguous && days[i].DayStart == i * kSecondsPerDay;
        invariants["business_days_complete"] = Verdict(contiguous && days.size() * kSecondsPerDay == today,
                                                       std::format("{} days are logged by day {}", days.size(), today / kSecondsPerDay));
        const auto current = Economy::CurrentBusinessDay(scene);
        if (current)
            days.push_back(*current);

        // Counts the ledger never sees.
        u64 candidates = 0, visitors = 0, seasonVisits = 0, dayPasses = 0, seasonPasses = 0, meals = 0, moodSum = 0;
        i64 dayPassTakings = 0;
        OperatingLines total;
        std::map<i32, OperatingLines> months;
        std::string unconserved;
        for (const BusinessDay& day : days)
        {
            candidates += day.Candidates;
            visitors += day.Visitors;
            seasonVisits += day.SeasonPassVisitors;
            dayPasses += day.DayPassesSold;
            seasonPasses += day.SeasonPassesSold;
            meals += day.Meals;
            moodSum += day.Satisfaction * day.Visitors;
            // The lab never changes the price during opening hours, so every pass of a
            // day was sold at the one price its candidates were asked.
            dayPassTakings += static_cast<i64>(day.DayPassesSold) * day.DayPassPrice;
            Add(total, day.Flows);
            const CalendarDate date = Calendar::DateOf(day.DayStart, calendar);
            Add(months[Ledger::LedgerMonth{ date.Year, date.Month }.ToIndex()], day.Flows);
            if (unconserved.empty() && (day.Visitors != day.DayPassesSold + day.SeasonPassVisitors || day.Visitors > day.Candidates))
                unconserved = std::format("day {}: {} candidates, {} visitors, {} day passes, {} season-pass visits", day.DayStart / kSecondsPerDay,
                                          day.Candidates, day.Visitors, day.DayPassesSold, day.SeasonPassVisitors);
        }
        invariants["visits_conserved"] = Verdict(unconserved.empty(), unconserved);

        const i64 seasonPrice = Economy::EffectivePassPrice(scene, "kestrel.pass.season_pass");
        const i64 passSales = Ledger::Balance(*book, Ledger::Account::PassSales);
        const i64 passTakings = dayPassTakings + static_cast<i64>(seasonPasses) * seasonPrice;
        invariants["pass_sales_reconcile"] = Verdict(passTakings == passSales, std::format("passes sold are worth {}, the ledger holds {}", passTakings, passSales));
        const i64 food = Ledger::Balance(*book, Ledger::Account::FoodAndBeverage);
        invariants["food_sales_reconcile"] = Verdict(static_cast<i64>(meals) * Guests::Tuning::kMealPrice == food,
                                                     std::format("{} meals, the ledger holds {}", meals, food));

        // Each month of days against the ledger's own month totals.
        std::string unmatched;
        Json monthly = Json::array();
        for (const auto& [index, flows] : months)
        {
            const auto month = Ledger::LedgerMonth::FromIndex(index);
            const auto summary = Ledger::MonthSummary(*ledger, Construction::kBook, month);
            if (unmatched.empty() && !(FlowsOf(summary) == flows))
                unmatched = std::format("{:04}-{:02}: the days hold {}, the ledger {}", month.Year, month.Month, Describe(flows).dump(), Describe(FlowsOf(summary)).dump());
            Json row = Describe(summary);
            row["year"] = month.Year;
            row["month"] = month.Month;
            monthly.push_back(std::move(row));
        }
        invariants["days_match_ledger"] = Verdict(unmatched.empty(), unmatched);

        // Why cash and profit differ (E-09), over the book's whole life.
        Json years = Json::array();
        i64 profit = 0, depreciation = 0, capex = 0, drawn = 0, repaid = 0, capital = 0;
        for (i32 year = calendar.StartYear - 1; year <= Calendar::DateOf(clock->State.Now, calendar).Year; ++year)
        {
            const auto summary = Ledger::YearSummary(*ledger, Construction::kBook, year);
            if (summary.PostingCount == 0)
                continue;
            profit += summary.NetProfit;
            depreciation += summary.Depreciation;
            capex += summary.Capex;
            drawn += summary.LoanDrawn;
            repaid += summary.LoanRepaid;
            capital += summary.OwnerContributions;
            Json row = Describe(summary);
            row["financial_year"] = year;
            years.push_back(std::move(row));
        }
        const i64 cash = Ledger::Balance(*book, Ledger::Account::Cash);
        invariants["cash_explained"] = Verdict(cash == capital + profit + depreciation - capex + drawn - repaid,
                                               std::format("cash is {}, capital {} profit {} depreciation {} capex {} loans {} repaid {}", cash, capital, profit, depreciation, capex, drawn, repaid));

        // Staffed lifts cost their full rate for every opening hour (D-18): the
        // least a season can cost is known without reading a posting.
        const u64 openSeconds = calendar.LiftsCloseSecond - calendar.LiftsOpenSecond;
        u64 openDays = 0;
        for (const BusinessDay& day : days)
        {
            const CalendarDate date = Calendar::DateOf(day.DayStart, calendar);
            if (day.DayStart + calendar.LiftsCloseSecond <= clock->State.Now && Calendar::IsSkiSeasonDay(date.Month, date.Day, calendar))
                ++openDays;
        }
        i64 hourly = 0;
        u64 staffed = 0;
        // What the seconds the lifts counted themselves come to, to the minor unit: a
        // posting made twice, or not at all, leaves the ledger off by its amount.
        i64 countedEnergy = 0, countedMaintenance = 0;
        const auto* lifts = Lifts::Find(scene);
        if (lifts)
        {
            for (const Lifts::Lift& lift : lifts->Operated)
            {
                const auto* type = content->Find(lift.Type.ToView());
                const auto machine = type ? Lifts::MachineOf(*type) : std::nullopt;
                if (!machine)
                    continue;
                hourly += machine->EnergyPerHour + machine->MaintenancePerHour;
                countedEnergy += machine->EnergyPerHour * static_cast<i64>(lift.CostedSeconds) / 3'600;
                countedMaintenance += machine->MaintenancePerHour * static_cast<i64>(lift.CostedSeconds) / 3'600;
                staffed += lift.OperatorSlot != 0 ? 1 : 0;
            }
        }
        const i64 leastLifts = hourly * static_cast<i64>(openSeconds * openDays) / 3'600;
        const i64 leastWages = lifts ? static_cast<i64>(staffed) * lifts->Roster.HourlyWage * static_cast<i64>(openSeconds * openDays) / 3'600 : 0;
        invariants["running_costs_post"] = Verdict(openDays == 0 || (leastLifts > 0 && leastWages > 0 && total.Lifts >= leastLifts && total.Wages >= leastWages),
                                                   std::format("{} open days owe at least {} for lifts and {} in wages, posted {} and {}", openDays, leastLifts, leastWages, total.Lifts, total.Wages));
        // Everybody the resort pays: operators, patrollers (#1857) and instructors (#1859).
        const auto* patrol = Patrol::Find(scene);
        const auto* office = SkiSchool::Find(scene);
        const auto* lessons = office ? &SkiSchool::DeskOf(scene, *office) : nullptr;
        const i64 operatorWages = lifts ? lifts->Roster.HourlyWage * static_cast<i64>(lifts->OperatorSeconds) / 3'600 : 0;
        const i64 patrolWages = patrol ? patrol->Ways.HourlyWage * static_cast<i64>(patrol->PaidSeconds) / 3'600 : 0;
        const i64 instructorWages = lessons && lessons->Rules ? lessons->Rules->HourlyWage * static_cast<i64>(office->PaidSeconds) / 3'600 : 0;
        const i64 countedWages = operatorWages + patrolWages + instructorWages;
        const i64 unposted = (lifts ? lifts->UnpostedEnergy + lifts->UnpostedMaintenance + lifts->UnpostedWages : 0) +
                             (patrol ? patrol->UnpostedWages : 0) + (office ? office->UnpostedWages : 0);
        const i64 energy = Ledger::Balance(*book, Ledger::Account::Energy);
        const i64 maintenance = Ledger::Balance(*book, Ledger::Account::Maintenance);
        const i64 wages = Ledger::Balance(*book, Ledger::Account::Wages);
        invariants["running_costs_once"] = Verdict(unposted == 0 && energy == countedEnergy && maintenance == countedMaintenance && wages == countedWages,
                                                   std::format("the lifts used {} of energy and {} of maintenance, operators earned {}, patrollers {} and instructors {}; posted {}, {} and {}, unposted {}",
                                                               countedEnergy, countedMaintenance, operatorWages, patrolWages, instructorWages, energy, maintenance, wages, unposted));
        const i64 lessonIncome = Ledger::Balance(*book, Ledger::Account::SkiSchool);
        if (office && (office->PaidSeconds > 0 || lessonIncome != 0))
            invariants["lesson_income_once"] = Verdict(office->UnpostedIncome == 0 && lessonIncome == office->LessonTakings,
                                                       std::format("guests paid {} for lessons, the ledger holds {}, unposted {}", office->LessonTakings, lessonIncome, office->UnpostedIncome));

        const u32 minPeak = config.contains("min_peak") ? config.at("min_peak").get<u32>() : 0;
        const u32 peak = metrics.contains("season_peak_present") ? metrics.at("season_peak_present").get<u32>() : 0;
        if (minPeak > 0)
            invariants["season_peak_reached"] = Verdict(peak >= minPeak, std::format("at most {} guests were out at once, below {}", peak, minPeak));
        if (config.contains("season") && config.at("season") == 1u)
        {
            const CalendarDate now = Calendar::DateOf(clock->State.Now, calendar);
            const bool closed = book->ClosedThrough + 1 == Ledger::LedgerMonth{ now.Year, now.Month }.ToIndex();
            invariants["season_closed"] = Verdict(now.Month == 5 && closed && economy->ActiveSeasonPassHolders == 0 && depreciation > 0,
                                                  std::format("month {}, closed through {}, {} season passes still valid, depreciation {}", now.Month, book->ClosedThrough, economy->ActiveSeasonPassHolders, depreciation));
        }

        Json business = {
            { "market_percent", economy->MarketPercent },
            { "day_pass_price_minor", Economy::PrimaryDayPassPrice(scene).value_or(0) },
            { "season_pass_price_minor", seasonPrice },
            { "days", days.size() },
            { "open_days", openDays },
            { "candidates", candidates },
            { "visitors", visitors },
            { "stayed_home", candidates - std::min(candidates, visitors) },
            { "season_pass_visits", seasonVisits },
            { "day_passes_sold", dayPasses },
            { "season_passes_sold", seasonPasses },
            { "meals", meals },
            { "satisfaction", visitors > 0 ? static_cast<f64>(moodSum) / static_cast<f64>(visitors) : 0.0 },
            { "peak_present", peak },
            { "flows_minor", Describe(total) },
            { "patrol_wages_minor", patrolWages },
            { "instructor_wages_minor", instructorWages },
            { "lesson_income_minor", lessonIncome },
            { "months", std::move(monthly) },
            { "financial_years", std::move(years) },
            { "cash_minor", cash },
            { "distress_stage", static_cast<u32>(economy->Stage) },
        };
        // The days either side of one day: of the investment, and in a control run of
        // the same days without it, since weather and snow change them too.
        if (const u64 compared = config.contains("compare_day") ? config.at("compare_day").get<u64>() : 0; compared >= kComparedDays)
        {
            // The day itself is in neither half.
            const u64 at = compared * kSecondsPerDay;
            business["investment"] = {
                { "day", compared },
                { "before", Average(days, at - kComparedDays * kSecondsPerDay, at) },
                { "after", Average(days, at + kSecondsPerDay, at + (kComparedDays + 1) * kSecondsPerDay) },
            };
        }
        metrics["business"] = std::move(business);
    }
} // namespace Kestrel::BusinessAudit
