using System;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>The finance panel's sentences and figures, run by Kestrel-Tests through Mono (#1866).
    /// No scene; where guests come from is said in the module's words. Throws on the first broken expectation.</summary>
    public static class FinanceChecks
    {
        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException("Finance check failed: " + description);
        }

        // A month as the ledger publishes it, in whole units.
        private static LedgerPeriodSummary Month(long passes, long food, long wages, long lifts, long other = 0, long interest = 0, long wear = 0,
                                                 long building = 0)
        {
            long revenue = 100 * (passes + food), costs = 100 * (wages + lifts + other);
            var lines = new LedgerPeriodLines(100 * passes, 100 * food, 0, 100 * wages, 100 * lifts, 0, 100 * other, 0, 0, -100 * building);
            return new LedgerPeriodSummary(1, 1, LedgerPeriodKind.Month, 1950, 1, 5, 10, revenue, 0, costs, 100 * interest, 100 * wear, 0,
                                           revenue - costs, revenue - costs - 100 * (interest + wear), revenue, costs + 100 * (interest + building),
                                           revenue - costs - 100 * (interest + building), 100 * building, 0, 0, 0, false, lines);
        }

        private static DemandViewSnapshot Demand(ulong came, ulong stayed, int snow = 0, int weather = 0, uint weekday = 10_000, uint season = 10_000,
                                                 KestrelDistressStage stage = KestrelDistressStage.Healthy, ulong asked = 0) =>
            new DemandViewSnapshot(true, came + stayed, came, stayed, 0, 0, 0, 0, asked, snow, weather, weekday, season, KestrelDistressMode.Soft, stage, 0, 0, 0, 0);

        private static PassProductViewRow Pass(long price, long usual) =>
            new PassProductViewRow(1, KestrelPassKind.Day, usual, usual, price, price != usual, 1, 1600, 12, 12 * price);

        public static void Text()
        {
            Require(FinanceText.MonthName(1950, 1) == "January 1950" && FinanceText.YearName(1949) == "Season 1949/50" &&
                    FinanceText.YearName(1999) == "Season 1999/00", "months and seasons are named, not numbered");
            Require(FinanceText.Cost(76_000) == "-760" && FinanceText.Cost(0) == "0" && FinanceText.Cost(20) == "0", "a cost carries its minus sign, never -0");

            // Beside the funds stands the Result of the table's row "Today", to the last digit (#2288).
            foreach (var (result, trend) in new[] { (134_000L, "+1,340 today"), (-4_000L, "-40 today"), (0L, "0 today"), (40L, "0 today"), (-40L, "0 today") })
            {
                var today = new BusinessDay(false, 0, 90, 40, 50, 12, 700, GuestComplaint.None, 0, 500, 200_000, 200_000 - result, result);
                Require(FinanceText.Trend(today) == trend, $"'{FinanceText.Trend(today)}' is not '{trend}'");
                Require(FinanceText.Trend(today).TrimStart('+').StartsWith(FinanceText.DayCell(today, default, 6, null).Replace("-0", "0")), "the same number as in Finance");
                Require(FinanceText.TrendDetail(today).Contains("Income " + FinanceText.DayCell(today, default, 4, null)), "and its income");
            }

            // Why the month went well, badly, or turned on something outside running the resort.
            string good = FinanceText.Headline(Month(2_000, 100, 50, 60), "January 1950 so far");
            Require(good.StartsWith("January 1950 so far: running the resort made 1,990.") && good.Contains("Ski passes brought 2,000 of the 2,100 income.") &&
                    good.Contains("The largest cost was lift energy and upkeep, 60."), good);
            string bad = FinanceText.Headline(Month(100, 0, 400, 60), "February 1950 so far");
            Require(bad.Contains("running the resort lost 360.") && bad.Contains("The largest cost was wages, 400."), bad);
            string debt = FinanceText.Headline(Month(500, 0, 400, 60, interest: 70, wear: 10), "March 1950");
            Require(debt.Contains("made 40.") && debt.Contains("turn that into a loss of 40."), debt);
            string built = FinanceText.Headline(Month(500, 0, 10, 10, building: 1_600), "March 1950");
            Require(built.Contains("You also paid 1,600 for building. That lowers cash now and profit slowly"), built);
            Require(FinanceText.Headline(Month(500, 0, 10, 10), "March 1950").Contains("All 500 of the income came from ski passes."), "one source is said as one source");
            Require(FinanceText.Headline(null, "May 1950 so far").Contains("nothing earned or spent"), "an empty month is said, not shown as zero");
            Require(FinanceText.Headline(Month(0, 0, 0, 0, building: 900), "May 1950").Contains("open lift has an open way back"),
                    "building alone is not running the resort");

            // Every line of the table is there once, and the totals are the ledger's own.
            Require(FinanceText.Results.Length == FinancePanel.Rows - 1, "one table row a line, under the header");
            LedgerPeriodSummary month = Month(2_000, 100, 50, 60, other: 10, interest: 5, wear: 7, building: 1_600);
            string Line(string label)
            {
                foreach (FinanceText.Line line in FinanceText.Results)
                    if (line.Label == label)
                        return line.Figure(month);
                throw new InvalidOperationException("no line " + label);
            }
            Require(Line("Income") == "2,100" && Line("Wages") == "-50" && Line("Result of running the resort") == "1,980" &&
                    Line("Profit or loss") == "1,968" && Line("Paid for building") == "-1,600" && Line("Change in cash") == "375", "the lines and their totals");

            // Demand names both sides of the choice, the option to stay at home included (G-03).
            string demand = FinanceText.Demand(Demand(390, 222, snow: -4, weather: 5, weekday: 16_500), 800, 500);
            Require(demand.StartsWith("Today 612 considered a visit: 390 came, 222 stayed at home.") &&
                    demand.Contains("In your favour: the weekend, clear weather.") &&
                    demand.Contains("Against: thin snow, a day pass above the usual price."), demand);
            Require(FinanceText.Demand(Demand(0, 0, season: 0), 500, 500).Contains("not ski season"), "off season is said, before the first season and after one");
            Require(!FinanceText.Demand(Demand(1, 1), 500, 500).Contains("pass"), "no season-pass holders and the usual price: nothing to say of either");
            Require(!FinanceText.Demand(Demand(1, 1), null, 500).Contains("price"), "a price nobody was asked is no reason");
            var earlier = new BusinessDay(false, 0, 2, 1, 1, 0, 600, GuestComplaint.None, 0, 500, 0, 0, 0);
            Require(FinanceText.PriceAsked(Demand(0, 0), Pass(800, 500), earlier) == 800, "before anyone decides, the price in force is the one that waits for them");
            Require(FinanceText.PriceAsked(Demand(1, 1, asked: 2), Pass(800, 500), earlier) == 500, "a new price is no reason for those who decided before it");
            Require(FinanceText.PriceAsked(Demand(1, 1), Pass(800, 500), earlier) == null, "season-pass holders were asked nothing");
            string stranded = FinanceText.Demand(Demand(0, 40, weekday: 16_500), 800, 500, nobodyReaches: true);
            Require(stranded.Contains("coach stop") && !stranded.Contains("Against"), "a lift nobody gets to is the reason, not the weekday or the price");
            Require(FinanceText.Demand(null, null, null).Contains("unavailable"), "a world without an economy is said");
            Require(FinanceText.WordOfMouth(4_520, -80, 200, GuestComplaint.Queue, 90) ==
                    "Word of mouth is falling: 45 % of the region think of coming. The last guests complained most about queues.", "where word of mouth goes, and why");
            Require(FinanceText.WordOfMouth(4_520, 80, 200, GuestComplaint.Queue, 9) == "Word of mouth is rising: 45 % of the region think of coming.", "a few complaints are no reason");
            Require(!FinanceText.WordOfMouth(4_500, 0, 0, GuestComplaint.None, 0).Contains("holds"), "nobody has told anything before the first guests");
            Require(FinanceText.PassNote(Pass(300, 500)).StartsWith("Below the usual 5: more buy\nSold today 12, 36"), FinanceText.PassNote(Pass(300, 500)));

            var date = new ResortDate(1950, 1, 14, 0);
            var day = new BusinessDay(true, 13 * 86_400, 612, 390, 222, 120, 624, GuestComplaint.Queue, 88, 500, 195_000, 8_000, 187_000);
            Require(FinanceText.DayCell(day, date, 0, null) == "Sat 14 Jan" && FinanceText.DayCell(day, date, 5, null) == "-80" &&
                    FinanceText.DayCell(day, date, 7, null) == "62%  queues" && FinanceText.DayCell(day, date, 7, "Restaurant") == "62%  + Restaurant",
                    "a day reads as a date, its costs and what mattered");
            Require(FinanceText.DayCell(default, date, 0, null) == "Today" && FinanceText.DayCell(default, date, 7, null) == "No guests", "the day in progress");
            for (GuestComplaint complaint = GuestComplaint.Queue; complaint <= GuestComplaint.Fatigue; ++complaint)
                Require(!string.IsNullOrEmpty(FinanceText.Complaint(complaint)), $"{complaint} has words");

            // The lenders' rule in every state the module can be in (AUD-11).
            DemandViewSnapshot illiquid = Demand(0, 0, stage: KestrelDistressStage.Illiquid), frozen = Demand(0, 0, stage: KestrelDistressStage.Restructuring);
            Require(FinanceText.Standing(illiquid, -50_000, 0, false, true).Contains("Cash has run out"), "a shortfall is said");
            string late = FinanceText.Standing(illiquid, 50_000, 90_000, true, true);
            Require(late.Contains("A loan is overdue") && !late.Contains("run out"), late);
            string worthless = FinanceText.Standing(frozen, 50_000, 900_000, false, true);
            Require(worthless.Contains("the resort owns at least what it owes") && worthless.Contains("Emergency credit is open") && !worthless.Contains("run out"), worthless);
            string spent = FinanceText.Standing(frozen, -50_000, 900_000, false, false);
            Require(spent.Contains("Emergency credit is used up") && !spent.Contains("is open"), spent);
            string free = FinanceText.Standing(frozen, -50_000, 0, false, null);
            Require(free.Contains("until cash is not below zero.") && !free.Contains("owns") && !free.Contains("Emergency"), free);
            Require(FinanceText.Wrap(worthless).Split('\n').Length <= 3, "the longest standing fits above the loans");
            Require(FinanceText.Standing(null, null, null, false, null).Contains("unavailable"), "a missing book is never zero");
            Require(FinanceText.LotLeft(300_000, 50_000, 1_500_000) == 300_000 && FinanceText.LotLeft(300_000, 50_000, 60_000) == 60_000 &&
                    FinanceText.LotLeft(300_000, 50_000, 40_000) == 0, "the last of a limit can be drawn, and no more");
            Require(FinanceText.LoanLot(50_000, 2_500_000) == 500_000 && FinanceText.LoanLot(600_000, 1_500_000) == 600_000, "a click borrows a fifth, never below the smallest draw");
            Require(FinanceText.LoanOffer("Credit", 750, 48, 1_500_000, true) == "Credit\n7.5 % a year, over 48 months, up to 15,000, only in financial trouble",
                    "emergency credit says when it is open");
            Require(FinanceText.Rate(350) == "3.5 %" && FinanceText.Rate(500) == "5 %", "rates in percent");
            string[] wrapped = FinanceText.Wrap(new string('a', 60) + " " + new string('b', 60) + "\nshort").Split('\n');
            Require(wrapped.Length == 3 && wrapped[2] == "short", "sentences wrap inside the panel and keep their own lines");
        }

        /// <summary>The panel of a restaurant says how to open it and whether guests can reach it.</summary>
        public static void BuildingWords()
        {
            var open = new FoodStop(FoodStop.Reach.Open, 34.6f, 80);
            var none = new FoodStop(FoodStop.Reach.None, 0, 80);
            Require(BuildingService.Reach(open) == "Guests walk 35 m from an open stop." &&
                    BuildingService.Reach(new FoodStop(FoodStop.Reach.Closed, 12, 80)) == "The stop 12 m away is closed." &&
                    BuildingService.Reach(new FoodStop(FoodStop.Reach.NoWayThere, 12, 80)) == "No open way leads to the stop 12 m away." &&
                    BuildingService.Reach(new FoodStop(FoodStop.Reach.NoWayHome, 12, 80)) == "No open way leads home from the stop 12 m away." &&
                    BuildingService.Reach(none) == "No station or piste end is within 80 m.", "each reach has its own words");
            Require(BuildingService.SiteHint(open).StartsWith("Valid. Guests walk"), "a site guests come past is recommended");
            foreach (FoodStop.Reach state in new[] { FoodStop.Reach.None, FoodStop.Reach.NoWayThere, FoodStop.Reach.NoWayHome })
                Require(BuildingService.SiteHint(new FoodStop(state, 12, 80)).StartsWith("Valid, but no guests"), $"the build tool warns before the player pays: {state}");
            Require(new FoodSpot(true, 5, 82, 1240).Summary() == "Sun on the terrace 5 of 7 h today   ·   wide view   ·   guests come by 1,240 times a day" &&
                    new FoodSpot(true, 0, 10, 0).Summary() == "Sun on the terrace 0 of 7 h today   ·   little view   ·   no guests have come by yet" &&
                    new FoodSpot(false, 0, 0, 0).Summary() == null, "what the spot offers a hut before it is built");
            Require(new Seating(28, 30, 12, 40, TerraceState.Open).Lines() == "Inside: 28 of 30 seats taken\nTerrace: 12 of 40 seats taken" &&
                    new Seating(30, 30, 3, 40, TerraceState.Windy).Lines().EndsWith("Terrace: 3 of 40 seats taken") &&
                    new Seating(30, 30, 0, 40, TerraceState.Windy).Lines().EndsWith("Terrace: 40 seats, closed by wind") &&
                    new Seating(0, 30, 0, 0, TerraceState.Open).Lines() == "Inside: 0 of 30 seats taken", "the seats inside and outside, and why nobody sits outside");
            foreach (TerraceState outdoors in new[] { TerraceState.Wet, TerraceState.Windy, TerraceState.Cold, TerraceState.NoSun })
                Require(new Seating(0, 30, 0, 40, outdoors).Lines().Contains("closed by "), $"the terrace says why it is closed: {outdoors}");
            Require(BuildingService.ServesFood("kestrel.building.hut") && !BuildingService.ServesFood("kestrel.building.parking"), "who serves food");
        }
    }
}
