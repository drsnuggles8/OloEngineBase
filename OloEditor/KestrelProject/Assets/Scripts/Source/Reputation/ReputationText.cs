using System;
using System.Collections.Generic;
using System.Globalization;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>Every sentence and figure of the rating panel (#1860). Pure.</summary>
    internal static class ReputationText
    {
        private static readonly CultureInfo s_Culture = CultureInfo.InvariantCulture;
        // A category from here up is praised.
        private const float PraisedStars = 4.5f;
        // Less than this is no tenth of a star.
        private const float VisibleStars = 0.05f;

        // The module's finest counts: a star is 200 points of 100 hundredths, a share is per million.
        private const int StarCount = 20_000, ShareCount = 1_000_000;

        // `value` in steps of `step` of the module's counts, a half step up. No float is exactly 4.35,
        // so the count comes back first and is rounded as the whole number it is.
        private static long Steps(double value, int count, int step) => ((long)Math.Round(value * count) + step / 2) / step;

        /// <summary>The one way a star figure is worded, here and in the top bar.</summary>
        public static string Stars(float stars) => (Steps(Math.Max(0, Math.Min(5, stars)), StarCount, StarCount / 10) / 10.0).ToString("0.0", s_Culture);

        public static string Category(ReputationCategory category) => category switch
        {
            ReputationCategory.Snow => "Snow",
            ReputationCategory.Pistes => "Pistes",
            ReputationCategory.Lifts => "Lifts",
            ReputationCategory.Comfort => "Food and shelter",
            ReputationCategory.Value => "Value",
            ReputationCategory.Safety => "Safety",
            _ => null
        };

        /// <summary>What happened, what the player can do, and the map that shows where.</summary>
        public static (string What, string Remedy, MapOverlay Map) Cause(ReputationCause cause) => cause switch
        {
            ReputationCause.BareRuns => ("Bare ground on the runs", "Make snow there, or close the run until it snows", MapOverlay.SnowDepth),
            ReputationCause.IcyRuns => ("Icy runs", "Groom them overnight", MapOverlay.SnowQuality),
            ReputationCause.CrudRuns => ("Cut-up snow", "Groom the busy runs overnight", MapOverlay.SnowQuality),
            ReputationCause.SoftRuns => ("Slush and wet snow", "Warm days do this: open higher runs", MapOverlay.SnowQuality),
            ReputationCause.TooHardRuns => ("Runs too hard for the guest", "Open an easier way down beside them", MapOverlay.RunDifficulty),
            ReputationCause.CrowdedRuns => ("Crowded runs", "Open another run beside them", MapOverlay.Guests),
            ReputationCause.NothingToSki => ("Left with nothing to ski", "Open a run and lift for their level", MapOverlay.RunDifficulty),
            ReputationCause.LongWaits => ("Long waits at the lifts", "Add or replace lifts where they queue", MapOverlay.Guests),
            ReputationCause.Hunger => ("Went hungry", "Build a hut or restaurant where they pass", MapOverlay.None),
            ReputationCause.Cold => ("Got too cold", "A hut on the way warms them up", MapOverlay.None),
            ReputationCause.Fatigue => ("Got too tired", "A hut on the way lets them rest", MapOverlay.None),
            ReputationCause.DearPass => ("The pass took half their budget", "Lower the day pass", MapOverlay.None),
            ReputationCause.Crashes => ("Crashes", "Groom ice, and rate steep runs honestly", MapOverlay.SnowQuality),
            ReputationCause.Injuries => ("Injuries", "Groom ice, and rate steep runs honestly", MapOverlay.SnowQuality),
            ReputationCause.SlowRescue => ("The injured waited for help", "Hire more patrollers in a piste's details", MapOverlay.None),
            ReputationCause.Stranded => ("Brought home by staff", "Keep a way home open until closing", MapOverlay.RunDifficulty),
            _ => (null, null, MapOverlay.None)
        };

        public static string Share(float share, bool ofRuns)
        {
            string of = ofRuns ? " of runs" : " of guests";
            return share > 0 && share < 0.01f ? "under 1 %" + of : Steps(Math.Max(0, Math.Min(1, share)), ShareCount, ShareCount / 100).ToString(s_Culture) + " %" + of;
        }

        // An average wait, for help or for a lift, is no head count: "30 % of guests" would be wrong of it.
        public static string Line(CauseReputation cause, bool today)
        {
            string what = Cause(cause.Cause).What;
            return cause.Cause == ReputationCause.SlowRescue || cause.Cause == ReputationCause.LongWaits ? what : $"{what}: {Share(today ? cause.TodayShare : cause.Share, cause.OfRuns)}";
        }

        public static string Cost(float stars) => stars < VisibleStars ? "<0.1" : "-" + Stars(stars);

        /// <summary>Every cause that takes something, the dearest first; before the resort is rated,
        /// today's most common. None is left out for being small: several can take a tenth together,
        /// and one alone can show in its category.</summary>
        public static List<CauseReputation> Drivers(IReadOnlyList<CauseReputation> causes, bool rated)
        {
            var drivers = new List<CauseReputation>();
            foreach (CauseReputation cause in causes)
                if ((rated ? cause.StarsLost : cause.TodayShare) > 0)
                    drivers.Add(cause);
            Sort(drivers, rated);
            return drivers;
        }

        // Equal ones stay in the causes' own order, so rows do not swap places.
        internal static void Sort(List<CauseReputation> causes, bool rated) => causes.Sort((a, b) =>
        {
            int order = rated ? b.StarsLost.CompareTo(a.StarsLost) : b.TodayShare.CompareTo(a.TodayShare);
            return order != 0 ? order : a.Cause.CompareTo(b.Cause);
        });

        public static string Headline(bool rated, ulong guests, ulong needed, ulong today)
        {
            if (rated)
                return $"What {HudFormat.Number((long)Math.Min(guests, long.MaxValue))} guests lived through here, the latest days counting most.";
            string soFar = $"Not rated yet: {guests} of the {needed} guests it takes have gone home.";
            return today > 0 ? soFar + " Below is today so far." : soFar;
        }

        public static string Trend(float change, uint days)
        {
            if (days == 0)
                return "";
            string span = days == 1 ? "since the day before" : $"in {days} days";
            if (Math.Abs(change) < VisibleStars)
                return "Steady " + span;
            return $"{(change > 0 ? "Up" : "Down")} {Stars(Math.Abs(change))} {span}";
        }

        public static string Praise(IReadOnlyList<CategoryReputation> categories)
        {
            var praised = new List<string>();
            foreach (CategoryReputation category in categories)
                if (category.Stars is float stars && stars >= PraisedStars)
                    praised.Add(Category(category.Category).ToLowerInvariant());
            return praised.Count == 0 ? "" : "Guests praise: " + string.Join(", ", praised) + ".";
        }

        /// <summary>The HUD's readout when there is no rating to show.</summary>
        public static string Missing(KestrelReputation reputation) => reputation.Available ? "not rated yet" : "unavailable";
    }
}
