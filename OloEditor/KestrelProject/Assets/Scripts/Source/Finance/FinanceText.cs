using System;
using System.Collections.Generic;
using System.Globalization;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>
    /// Every sentence and figure of the finance panel (#1866), as plain functions over the native
    /// views' rows: no engine calls and no sums. It answers "why did I make or lose money?" in
    /// words, and says what is missing instead of showing a zero.
    /// </summary>
    internal static class FinanceText
    {
        private static readonly string[] s_Months =
        {
            "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"
        };

        public static string MonthName(int year, uint month) =>
            month >= 1 && month <= 12 ? $"{s_Months[month - 1]} {year.ToString(CultureInfo.InvariantCulture)}" : "?";

        /// <summary>The financial year holds one ski season (D-9), so it is named for it: "Season 1949/50".</summary>
        public static string YearName(int startYear) =>
            $"Season {startYear.ToString(CultureInfo.InvariantCulture)}/{((startYear + 1) % 100).ToString("00", CultureInfo.InvariantCulture)}";

        public static string Money(long minor) => KestrelMoney.FormatMoney(minor);

        private const int WrapWidth = 92; // characters per line of the panel's 596 px sentences

        /// <summary>Breaks each line of a sentence block at the panel's width.</summary>
        public static string Wrap(string text)
        {
            string[] lines = text.Split('\n');
            for (int i = 0; i < lines.Length; ++i)
                lines[i] = ResearchText.Wrap(lines[i], WrapWidth);
            return string.Join("\n", lines);
        }

        /// <summary>A cost as the table shows it: with its minus sign, so a column reads as a subtraction.</summary>
        public static string Cost(long minor) => Money(minor) == "0" ? "0" : Money(-minor);

        /// <summary>What each row of the results table says, and its figure.</summary>
        public readonly struct Line
        {
            public readonly string Label;
            public readonly bool Total;
            public readonly Func<LedgerPeriodSummary, string> Figure;

            public Line(string label, Func<LedgerPeriodSummary, string> figure, bool total = false)
            {
                Label = label;
                Figure = figure;
                Total = total;
            }
        }

        public static readonly Line[] Results =
        {
            new Line("Ski passes", p => Money(p.Lines.Passes)),
            new Line("Food and drink", p => Money(p.Lines.Food)),
            new Line("Lessons and other", p => Money(p.Lines.OtherRevenue)),
            new Line("Income", p => Money(p.Revenue), total: true),
            new Line("Wages", p => Cost(p.Lines.Wages)),
            new Line("Lift energy and upkeep", p => Cost(p.Lines.LiftCosts)),
            new Line("Snowmaking and grooming", p => Cost(p.Lines.SnowCosts)),
            new Line("Tests, research and other", p => Cost(p.Lines.OtherCosts)),
            new Line("Result of running the resort", p => Money(p.OperatingProfit), total: true),
            new Line("Interest on loans", p => Cost(p.Interest)),
            new Line("Wear on what you built", p => Cost(p.Depreciation)),
            new Line("Demolitions", p => Money(p.Lines.Disposals)),
            new Line("Profit or loss", p => Money(p.NetProfit), total: true),
            new Line("Paid for building", p => Money(p.Lines.BuildingCash)),
            new Line("Borrowed less repaid", p => Money(p.Lines.NetBorrowing)),
            new Line("Owner's money", p => Money(p.OwnerContributions)),
            new Line("Change in cash", p => Money(p.NetCashFlow), total: true)
        };

        public const string ResultsNote =
            "Change in cash is the running result less interest, plus building, loans and owner's money.\n" +
            "Wear is a cost but not a payment: it spreads the price of what you built over its years of use.";

        /// <summary>Why the month went as it did, largest cause first.</summary>
        public static string Headline(LedgerPeriodSummary? month, string name)
        {
            if (!(month is LedgerPeriodSummary m) || (m.Revenue == 0 && m.OperatingExpenses == 0))
                return $"{name}: nothing earned or spent on running the resort yet.\n" +
                       "Guests pay when an open lift has an open way back down.";
            string outcome = Money(m.OperatingProfit) == "0" ? "running the resort broke even."
                : m.OperatingProfit > 0 ? $"running the resort made {Money(m.OperatingProfit)}."
                : $"running the resort lost {Money(-m.OperatingProfit)}.";
            string earned = m.Revenue == 0 ? "No income yet."
                : m.Lines.Passes == m.Revenue ? $"All {Money(m.Revenue)} of the income came from ski passes."
                : m.Lines.Food > m.Lines.Passes ? $"Food and drink brought most of the {Money(m.Revenue)} income."
                : $"Ski passes brought {Money(m.Lines.Passes)} of the {Money(m.Revenue)} income.";
            string spent = m.OperatingExpenses == 0 ? "Nothing was spent on running it." : $"The largest cost was {LargestCost(m)}.";
            string line = $"{name}: {outcome}\n{earned} {spent}";
            if (m.NetProfit < 0 && m.OperatingProfit >= 0)
                line += $"\nInterest, wear and demolitions turn that into a loss of {Money(-m.NetProfit)}.";
            else if (m.Lines.BuildingCash < 0)
                line += $"\nYou also paid {Money(-m.Lines.BuildingCash)} for building. That lowers cash now and profit slowly, as wear.";
            return line;
        }

        private static string LargestCost(LedgerPeriodSummary m)
        {
            string name = "wages";
            long most = m.Lines.Wages;
            void Consider(string candidate, long amount)
            {
                if (amount <= most)
                    return;
                most = amount;
                name = candidate;
            }
            Consider("lift energy and upkeep", m.Lines.LiftCosts);
            Consider("snowmaking and grooming", m.Lines.SnowCosts);
            Consider("tests, research and other", m.Lines.OtherCosts);
            return $"{name}, {Money(most)}";
        }

        /// <summary>The day pass price behind today's demand. The one in force can be newer than the choice of
        /// those who decided; it counts only while nobody has. Null when those who decided all hold a season pass.</summary>
        public static long? PriceAsked(DemandViewSnapshot? demand, PassProductViewRow? dayPass, BusinessDay? today) =>
            !(demand is DemandViewSnapshot d) ? null
            : d.CandidatesToday == 0 ? dayPass?.EffectivePrice
            : d.DayPassAskedToday > 0 ? today?.DayPassPrice : null;

        /// <summary>Who considered a visit today and what decided it (G-03: staying at home is always an option).
        /// <paramref name="asked"/> is the day pass price they were asked and <paramref name="usual"/> the one the
        /// region is used to; the price is no reason when either is unknown. <paramref name="nobodyReaches"/>:
        /// no open lift can be reached from the coach stop, which decides it whatever else speaks for a visit.</summary>
        public static string Demand(DemandViewSnapshot? demand, long? asked, long? usual, bool nobodyReaches = false)
        {
            if (!(demand is DemandViewSnapshot d) || !d.Present)
                return "Demand is unavailable: this world has no resort economy.";
            if (d.SeasonBasisPoints == 0)
                return "It is not ski season. Nobody considers a visit until the season opens.";
            string count = d.CandidatesToday == 0
                ? "Nobody has decided about today yet. People set out in the morning, until three hours after the lifts open."
                : $"Today {HudFormat.Number((long)d.CandidatesToday)} considered a visit: {HudFormat.Number((long)d.VisitingToday)} came, " +
                  $"{HudFormat.Number((long)d.ChoseNotToVisitToday)} stayed at home.";
            if (nobodyReaches)
                return $"{count}\nNo open lift can be reached from the coach stop, so nobody {(d.VisitingToday > 0 ? "else " : "")}comes. Start a lift near the stop.";
            var draws = new List<string>();
            var deters = new List<string>();
            void Weigh(long points, string good, string bad)
            {
                if (points > 0)
                    draws.Add(good);
                else if (points < 0)
                    deters.Add(bad);
            }
            Weigh((long)d.WeekdayBasisPoints - 10_000, "the weekend", "a working day");
            Weigh((long)d.SeasonBasisPoints - 10_000, "high season", "early or late season");
            Weigh(d.SnowModifierPoints, "good snow", "thin snow");
            Weigh(d.WeatherModifierPoints, "clear weather", "bad weather");
            if (asked is long price && usual is long reference)
                Weigh(reference - price, "a day pass below the usual price", "a day pass above the usual price");
            string why = (draws.Count > 0 ? $"In your favour: {string.Join(", ", draws)}. " : "") +
                         (deters.Count > 0 ? $"Against: {string.Join(", ", deters)}." : "");
            var loyal = new List<string>();
            if (d.ReturningPool > 0)
                loyal.Add($"{HudFormat.Number((long)d.ReturningPool)} satisfied guests may come back");
            if (d.ActiveSeasonPassHolders > 0)
                loyal.Add($"{HudFormat.Number((long)d.ActiveSeasonPassHolders)} people hold a season pass");
            return $"{count}\n{why.TrimEnd()}" + (loyal.Count == 0 ? "" : $"\n{string.Join(", ", loyal)}.");
        }

        public static string PassNote(PassProductViewRow pass)
        {
            string usual = pass.EffectivePrice == pass.ReferencePrice ? "The usual price"
                : pass.EffectivePrice > pass.ReferencePrice ? $"Above the usual {Money(pass.ReferencePrice)}: fewer buy"
                : $"Below the usual {Money(pass.ReferencePrice)}: more buy";
            return $"{usual}\nSold today {HudFormat.Number((long)pass.SoldToday)}, {Money(pass.RevenueToday)}";
        }

        /// <summary>Word of mouth in one sentence (#2293): how many of the region think of coming, whether
        /// that rises or falls since the last day with guests, and what most of them complained about.
        /// <paramref name="told"/> is how many guests that day had: before the first there is no direction.</summary>
        public static string WordOfMouth(uint known, int change, ulong told, GuestComplaint complaint, ulong complained)
        {
            string share = $"{(known + 50) / 100} % of the region think of coming";
            if (told == 0)
                return $"Word of mouth: {share}. Content guests bring more.";
            string way = change > 0 ? "is rising" : change < 0 ? "is falling" : "holds";
            // Named when it is why the word is not better: a quarter of the guests at least.
            string why = complained * 4 >= told && Complaint(complaint) is string cause ? $" The last guests complained most about {cause}." : "";
            return $"Word of mouth {way}: {share}.{why}";
        }

        public static readonly string[] DayColumns = { "Day", "Came", "At home", "Day pass", "Income", "Costs", "Result", "Mood and news" };

        public static string Complaint(GuestComplaint complaint) => complaint switch
        {
            GuestComplaint.Queue => "queues",
            GuestComplaint.Run => "poor runs",
            GuestComplaint.Crowding => "crowded runs",
            GuestComplaint.Crash => "crashes",
            GuestComplaint.Price => "prices",
            GuestComplaint.Weather => "weather",
            GuestComplaint.Hunger => "hunger",
            GuestComplaint.Cold => "cold",
            GuestComplaint.Fatigue => "tiredness",
            _ => null
        };

        /// <summary>One cell of the day table. <paramref name="news"/> names what was built that day, or null.</summary>
        public static string DayCell(BusinessDay day, ResortDate date, int column, string news)
        {
            switch (column)
            {
                case 0:
                    return day.Closed ? ShortDay(date) : "Today";
                case 1:
                    return HudFormat.Number((long)day.Visitors);
                case 2:
                    return HudFormat.Number((long)day.StayedHome);
                case 3:
                    return Money(day.DayPassPrice);
                case 4:
                    return Money(day.Income);
                case 5:
                    return Cost(day.Costs);
                case 6:
                    return Money(day.Result);
                default:
                    string mood = day.Visitors == 0 ? null : $"{(day.Satisfaction + 5) / 10}%";
                    string rest = news != null ? $"+ {news}" : day.TopComplaintGuests > 0 ? Complaint(day.TopComplaint) : null;
                    return mood == null ? rest ?? "No guests" : rest == null ? mood : $"{mood}  {rest}";
            }
        }

        /// <summary>Beside the funds (#2288): the Result of the table's row "Today", with its sign.</summary>
        public static string Trend(BusinessDay today)
        {
            string result = Money(today.Result);
            return result.TrimStart('-') == "0" ? "0 today" : $"{(today.Result > 0 ? "+" : "")}{result} today";
        }

        /// <summary>What makes it up, while the pointer is on the funds.</summary>
        public static string TrendDetail(BusinessDay today) =>
            $"Today so far   {Trend(today).Replace(" today", "")}\nIncome {Money(today.Income)}   Costs {Money(today.Costs)}\nWithout what you pay for building and loans. More in Finance.";

        // "Sat 14 Jan": the year is the panel's.
        private static string ShortDay(ResortDate date)
        {
            string day = HudFormat.Day(date);
            int year = day.LastIndexOf(' ');
            return year > 0 ? day.Substring(0, year) : day;
        }

        /// <summary>Where the resort stands with its lenders (AUD-11), in words: the rule the module lends
        /// by (Economy::RecoveredFromRestructuring), not only its most common case.
        /// <paramref name="emergency"/> says whether emergency credit is left to draw, null when none is offered.</summary>
        public static string Standing(DemandViewSnapshot? demand, long? cash, long? owed, bool overdue, bool? emergency)
        {
            if (!(cash is long money) || !(owed is long loans))
                return "The resort's book is unavailable.";
            string line = loans == 0 ? $"Cash {Money(money)}. The resort owes nothing."
                                     : $"Cash {Money(money)}. The resort owes {Money(loans)}; interest is paid at the end of each month.";
            KestrelDistressStage stage = demand?.DistressStage ?? KestrelDistressStage.Healthy;
            return stage switch
            {
                KestrelDistressStage.Illiquid when money >= 0 && overdue => line + "\nA loan is overdue. Repay it before the banks stop lending.",
                KestrelDistressStage.Illiquid => line + "\nCash has run out. Earn, close idle lifts or borrow before the shortfall lasts.",
                KestrelDistressStage.Restructuring => line + "\nThe banks lend no more until cash is not below zero" +
                    (loans == 0 ? "." : ", no loan is overdue and the resort owns at least what it owes.") +
                    (emergency == true ? " Emergency credit is open." : emergency == false ? " Emergency credit is used up." : ""),
                _ => line + "\nBorrowed money is not income: it has to be paid back out of what the resort earns."
            };
        }

        public static string Rate(uint basisPoints) => (basisPoints / 100m).ToString("0.##", CultureInfo.InvariantCulture) + " %";

        public static string LoanOffer(string name, uint rate, long term, long limit, bool emergency) =>
            $"{name}\n{Rate(rate)} a year, over {term} months, up to {Money(limit)}" + (emergency ? ", only in financial trouble" : "");

        public static string LoanOwed(string name, LoanViewRow loan) =>
            $"{name}\n{Money(loan.Principal)} of {Money(loan.OriginalPrincipal)} left at {Rate(loan.AnnualInterestBasisPoints)}, " +
            (IsOverdue(loan) ? "overdue" : $"due in {loan.TermMonths - loan.MonthsElapsed} months");

        /// <summary>Past its term with money still owed (a month end could not pay it off).</summary>
        public static bool IsOverdue(LoanViewRow loan) => loan.MonthsElapsed >= loan.TermMonths;

        /// <summary>One click's worth of a loan: a fifth of the facility, never below its smallest draw.</summary>
        public static long LoanLot(long minDraw, long maxPrincipal) => Math.Max(minDraw, maxPrincipal / 5);

        /// <summary>What a click draws when only <paramref name="left"/> may still be borrowed: 0 when that is below the smallest draw.</summary>
        public static long LotLeft(long lot, long minDraw, long left) => left < minDraw ? 0 : Math.Min(lot, left);
    }
}
