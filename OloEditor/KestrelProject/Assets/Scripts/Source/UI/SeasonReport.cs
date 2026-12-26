using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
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
        /// <summary>What loans take until 1 November (0 once that is past) and until the season opens.</summary>
        public long LoansUntilAutumn, LoansUntilOpening;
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
                LoansUntilAutumn = At("LoansUntilAutumn"),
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
        public List<(string Name, string Text)> Lines(ResortCalendar calendar)
        {
            var lines = new List<(string, string)> { ("Guests", HudFormat.Number(Guests)) };
            if (Days > 1)
            {
                lines.Add(("Best day", $"{Signed(BestResult)} on {HudFormat.LongDay(calendar.DateOf(BestDay))}"));
                lines.Add(("Worst day", $"{Signed(WorstResult)} on {HudFormat.LongDay(calendar.DateOf(WorstDay))}"));
            }
            if (Rating is float rating)
            {
                string before = FirstRating == 1 ? $" ({ReputationText.Stars(RatingBefore)} before the season)"
                              : FirstRating == 2 ? $" (first rating {ReputationText.Stars(RatingBefore)} on {HudFormat.LongDay(calendar.DateOf(FirstRatingDay))})" : "";
                lines.Add(("Rating", ReputationText.Stars(rating) + before));
            }
            var built = new List<string>();
            if (Lifts > 0)
                built.Add(Count(Lifts, "lift", "lifts"));
            if (Pistes > 0)
                built.Add(Count(Pistes, "piste", "pistes"));
            if (Buildings > 0)
                built.Add(Count(Buildings, "building", "buildings"));
            lines.Add(("Built", built.Count == 0 ? "Nothing new" : $"{string.Join(", ", built)} for {KestrelMoney.FormatMoney(BuildingCost)}"));
            return lines;
        }

        /// <summary>What the months until the next season cost, before the player skips them. <paramref name="worry"/>: the
        /// money is not enough for it.</summary>
        public string CostsUntilThen(ResortCalendar calendar, long? money, out bool worry)
        {
            string opening = HudFormat.LongDay(new ResortDate(1950, calendar.SeasonOpenMonth, calendar.SeasonOpenDay, 0));
            string line = $"No wages and no lift costs until {opening}.";
            if (SnowWork)
                line += " Snow guns and groomers cost money when they work.";
            worry = LoansUntilOpening > 0 && money is long cash && cash < LoansUntilOpening;
            if (LoansUntilOpening == 0)
                return line;
            string autumn = $"{KestrelMoney.FormatMoney(LoansUntilAutumn)} due before 1 {HudFormat.MonthName(ResortCalendar.AutumnMonth)}";
            string later = $"{KestrelMoney.FormatMoney(LoansUntilOpening)} before {opening}";
            line += LoansUntilAutumn == LoansUntilOpening ? $" Loan: {autumn}." : LoansUntilAutumn == 0 ? $" Loan: {later}." : $" Loan: {autumn}, {later}.";
            return worry ? $"{line} You have {KestrelMoney.FormatMoney(money ?? 0)}: that is not enough." : line;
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
                LoansUntilAutumn = poor ? 2_124_000 : 124_000, LoansUntilOpening = poor ? 2_124_000 : 156_000, SnowWork = poor
            };
        }
    }
}
