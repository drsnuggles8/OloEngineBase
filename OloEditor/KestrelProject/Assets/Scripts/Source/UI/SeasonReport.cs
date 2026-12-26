using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What a line of the season's page opens: a panel the game has already.</summary>
    internal enum SeasonDetail
    {
        None,
        /// <summary>Finance: income by source and costs by kind.</summary>
        Results,
        /// <summary>Finance: what is owed, and new loans.</summary>
        Loans,
        /// <summary>The rating: its categories and what costs the most stars.</summary>
        Rating
    }

    /// <summary>A line of the page: a name, what there is to say, and what it opens.</summary>
    internal readonly struct SeasonLine
    {
        public readonly string Name, Text;
        public readonly SeasonDetail Opens;

        public SeasonLine(string name, string text, SeasonDetail opens = SeasonDetail.None)
        {
            Name = name;
            Text = text;
            Opens = opens;
        }
    }

    /// <summary>How the last season went (#2179): the one row of Kestrel.SeasonSummary, every figure native. Money in the
    /// ledger's hundredths, days as simulated seconds of their midnight, ratings in stars.</summary>
    internal sealed class SeasonReport
    {
        public const string View = "Kestrel.SeasonSummary";

        public ulong OpenedAt, ClosedAt, BestDay, WorstDay, FirstRatingDay;
        public long Days, Guests, Earned, Spent, Result, BestResult, WorstResult;
        /// <summary>Kestrel::SeasonEnd::FirstRating: 0 none, 1 before the season, 2 the first one it brought.</summary>
        public long FirstRating;
        public float RatingBefore;
        public float? Rating;
        public long Lifts, Pistes, Buildings, BuildingCost;
        /// <summary>What loans take until the next season opens.</summary>
        public long LoansUntilOpening;
        public bool SnowWork;

        /// <summary>The row, or null before the first season is over.</summary>
        public static SeasonReport Read()
        {
            if (GameState.GetVersion(View) == 0 || GameState.GetRowCount(View) != 1)
                return null;
            var cell = new long[1];
            bool complete = true;
            long At(string column)
            {
                complete &= GameState.ReadColumn(View, column, ref cell) == 1;
                return complete ? cell[0] : 0;
            }
            var report = new SeasonReport
            {
                OpenedAt = (ulong)At("OpenedAt"),
                ClosedAt = (ulong)At("ClosedAt"),
                Days = At("Days"),
                Guests = At("Guests"),
                Earned = At("Earned"),
                Spent = At("Spent"),
                Result = At("Result"),
                BestDay = (ulong)At("BestDay"),
                BestResult = At("BestResult"),
                WorstDay = (ulong)At("WorstDay"),
                WorstResult = At("WorstResult"),
                FirstRating = At("FirstRating"),
                FirstRatingDay = (ulong)At("FirstRatingDay"),
                RatingBefore = At("RatingBefore") / 200.0f,
                Lifts = At("Lifts"),
                Pistes = At("Pistes"),
                Buildings = At("Buildings"),
                BuildingCost = At("BuildingCost"),
                LoansUntilOpening = At("LoansUntilOpening"),
                SnowWork = At("SnowWork") != 0
            };
            if (At("Rated") != 0)
                report.Rating = At("RatingAfter") / 200.0f;
            return complete ? report : null;
        }

        public static string Signed(long money) => (money > 0 ? "+" : "") + KestrelMoney.FormatMoney(money);

        public string Title(ResortCalendar calendar)
        {
            int from = calendar.DateOf(OpenedAt).Year, to = calendar.DateOf(ClosedAt).Year;
            return from == to ? $"Winter {to}" : $"Winter {from}/{to % 100:00}";
        }

        /// <summary>Its first and last day, and when not every day of it is known, how many the figures are of.</summary>
        public string Subtitle(ResortCalendar calendar)
        {
            string days = $"{HudFormat.LongDay(calendar.DateOf(OpenedAt))} to {HudFormat.LongDay(calendar.DateOf(ClosedAt - 1))}";
            long all = (long)((ClosedAt - OpenedAt + ResortCalendar.SecondsPerDay - 1) / ResortCalendar.SecondsPerDay);
            return Days >= all ? days : Days == 0 ? $"{days}. Its days are not known any more" : $"{days}. Only its last {Count(Days, "day is", "days are")} known";
        }

        private static string Count(long number, string one, string many) => $"{HudFormat.Number(number)} {(number == 1 ? one : many)}";

        /// <summary>The smaller lines: a name and what there is to say. What the game does not know has no line.</summary>
        public List<SeasonLine> Lines(ResortCalendar calendar)
        {
            var lines = new List<SeasonLine> { new SeasonLine("Guests", HudFormat.Number(Guests)) };
            if (Days > 1)
            {
                lines.Add(new SeasonLine("Best day", $"{Signed(BestResult)} on {HudFormat.LongDay(calendar.DateOf(BestDay))}"));
                lines.Add(new SeasonLine("Worst day", $"{Signed(WorstResult)} on {HudFormat.LongDay(calendar.DateOf(WorstDay))}"));
            }
            if (Rating is float rating)
            {
                string before = FirstRating == 1 ? $" ({ReputationText.Stars(RatingBefore)} before the season)"
                              : FirstRating == 2 ? $" (first rating {ReputationText.Stars(RatingBefore)} on {HudFormat.LongDay(calendar.DateOf(FirstRatingDay))})" : "";
                lines.Add(new SeasonLine("Rating", ReputationText.Stars(rating) + before, SeasonDetail.Rating));
            }
            var built = new List<string>();
            if (Lifts > 0)
                built.Add(Count(Lifts, "lift", "lifts"));
            if (Pistes > 0)
                built.Add(Count(Pistes, "piste", "pistes"));
            if (Buildings > 0)
                built.Add(Count(Buildings, "building", "buildings"));
            lines.Add(new SeasonLine("Built", built.Count == 0 ? "Nothing new" : $"{string.Join(", ", built)} for {KestrelMoney.FormatMoney(BuildingCost)}"));
            return lines;
        }

        /// <summary>What is left once the months until the next winter have taken what they take, in figures (the owner,
        /// 2026-12-26). Wages and lift costs rest until then, so that is the loans. Snow guns and groomers are named where
        /// there are any: they work whenever the weather lets them. <paramref name="helps"/>: what helps when the money
        /// is not enough, or null.</summary>
        public List<SeasonLine> UntilNextWinter(ResortCalendar calendar, long? money, out string helps)
        {
            helps = null;
            string opening = HudFormat.LongDay(new ResortDate(1950, calendar.SeasonOpenMonth, calendar.SeasonOpenDay, 0));
            var lines = new List<SeasonLine>
            {
                new SeasonLine("Money now", money is long cash ? KestrelMoney.FormatMoney(cash) : "unavailable"),
                new SeasonLine($"Loan until {opening}", LoansUntilOpening == 0 ? "none" : KestrelMoney.FormatMoney(-LoansUntilOpening), SeasonDetail.Loans)
            };
            if (SnowWork)
                lines.Add(new SeasonLine("Snow guns and groomers", "when they work"));
            if (!(money is long now))
                return lines;
            long left = now - LoansUntilOpening;
            lines.Add(new SeasonLine("Left for building", KestrelMoney.FormatMoney(left)));
            // Demolishing pays nothing back, so there is only this.
            if (left < 0)
                helps = "Helps: a new loan before you advance.";
            return lines;
        }

        /// <summary>A season for the pictures and the layout test: a good one, or one that ends with a loan it cannot pay.</summary>
        internal static SeasonReport Sample(ResortCalendar calendar, bool poor)
        {
            ulong On(int year, int month, int day) => calendar.SecondsOf(year, month, day, 0) ?? 0;
            int year = calendar.StartYear;
            return new SeasonReport
            {
                OpenedAt = On(year, 12, 15), ClosedAt = On(year + 1, 4, 15), Days = 121,
                Guests = poor ? 3_140 : 18_460, Earned = poor ? 1_130_000 : 9_876_500, Spent = poor ? 1_954_000 : 5_214_000, Result = poor ? -824_000 : 4_662_500,
                BestDay = On(year + 1, 2, 17), BestResult = poor ? 21_000 : 131_200, WorstDay = On(year + 1, 1, 9), WorstResult = poor ? -33_600 : -41_800,
                FirstRating = poor ? 1 : 2, FirstRatingDay = On(year, 12, 20), RatingBefore = 2.9f, Rating = poor ? 2.1f : 3.4f,
                Lifts = 2, Pistes = poor ? 0 : 3, Buildings = 1, BuildingCost = 8_405_000,
                LoansUntilOpening = poor ? 2_124_000 : 156_000, SnowWork = poor
            };
        }
    }
}
