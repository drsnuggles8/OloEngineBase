using System;
using System.Collections.Generic;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>The rating panel's sentences and figures, run by Kestrel-Tests through Mono (#1860).
    /// Pure: no game module and no scene. Throws on the first broken expectation.</summary>
    public static class ReputationChecks
    {
        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException("Reputation check failed: " + description);
        }

        private static CauseReputation Cause(ReputationCause cause, bool ofRuns, float share, float lost, float today = 0) =>
            new CauseReputation(cause, ReputationCategory.Snow, ofRuns, share, today, lost);

        public static void Text()
        {
            Require(ReputationText.Stars(4.04f) == "4.0" && ReputationText.Stars(4.25f) == "4.3" && ReputationText.Stars(9) == "5.0" &&
                    ReputationText.Stars(-1) == "0.0", "stars are 0 to 5 with one decimal");
            Require(ReputationText.Share(0.234f, true) == "23 % of runs" && ReputationText.Share(0.004f, false) == "under 1 % of guests" &&
                    ReputationText.Share(0, false) == "0 % of guests", "a small share is not shown as none");
            Require(ReputationText.Line(Cause(ReputationCause.IcyRuns, true, 0.23f, 0.4f, today: 0.5f), today: false) == "Icy runs: 23 % of runs" &&
                    ReputationText.Line(Cause(ReputationCause.IcyRuns, true, 0.23f, 0.4f, today: 0.5f), today: true) == "Icy runs: 50 % of runs",
                    "a driver names how many it touched");
            Require(ReputationText.Line(Cause(ReputationCause.SlowRescue, false, 0.5f, 0.2f), today: false) == "The injured waited for help",
                    "an average wait is not a number of guests");
            Require(ReputationText.Line(Cause(ReputationCause.LongWaits, false, 0.5f, 0.2f), today: false) == "Long waits at the lifts",
                    "nor is an average queue");
            Require(ReputationText.Cost(0.42f) == "-0.4" && ReputationText.Cost(0.05f) == "-0.1", "a cost carries its minus sign");
            Require(ReputationText.Cost(0.04f) == "<0.1", "a small cost is not shown as none");
            // The top bar and the panel say the same of every score the module can publish, and it is the
            // score's own tenths: 870 is 4.35 stars, a half rounded up.
            for (uint score = 0; score <= 1_000; ++score)
            {
                uint tenths = (score + 10) / 20;
                Require(ReputationText.Stars(score / 200.0f) == $"{tenths / 10}.{tenths % 10}", $"score {score} is {ReputationText.Stars(score / 200.0f)}");
                Require(HudFormat.Rating(score / 200.0f) == $"Rating {ReputationText.Stars(score / 200.0f)} / 5",
                        $"score {score}: {HudFormat.Rating(score / 200.0f)}, the panel {ReputationText.Stars(score / 200.0f)}");
            }
            for (uint thousandths = 10; thousandths <= 1_000; ++thousandths)
                Require(ReputationText.Share(thousandths * 1_000 / 1_000_000.0f, false) == $"{(thousandths + 5) / 10} % of guests",
                        $"{thousandths} in a thousand: {ReputationText.Share(thousandths * 1_000 / 1_000_000.0f, false)}");

            for (ReputationCategory category = ReputationCategory.Snow; category <= ReputationCategory.Safety; ++category)
                Require(!string.IsNullOrEmpty(ReputationText.Category(category)), $"{category} has a name");
            Require(ReputationText.Category(ReputationCategory.Safety + 1) == null, "six categories");
            for (ReputationCause cause = ReputationCause.BareRuns; cause <= ReputationCause.PistesEarly; ++cause)
            {
                (string what, string remedy, MapOverlay _) = ReputationText.Cause(cause);
                Require(!string.IsNullOrEmpty(what) && !string.IsNullOrEmpty(remedy), $"{cause} says what happened and what helps");
            }
            Require(ReputationText.Cause(ReputationCause.PistesEarly + 1).What == null, "seventeen causes");
            Require(ReputationText.Cause(ReputationCause.IcyRuns).Map == MapOverlay.SnowQuality && ReputationText.Cause(ReputationCause.BareRuns).Map == MapOverlay.SnowDepth &&
                    ReputationText.Cause(ReputationCause.LongWaits).Map == MapOverlay.Guests, "what lies on the mountain is shown on the mountain");

            Require(ReputationText.Headline(false, 32, 50, 0) == "Not rated yet: 32 of the 50 guests it takes have gone home.", "a new resort says how far it is");
            Require(ReputationText.Headline(false, 32, 50, 7).EndsWith("Below is today so far.") && ReputationText.Headline(true, 1_234, 50, 7).Contains("1,234 guests"),
                    "the headline says whose experience it is");
            Require(ReputationText.Trend(0.31f, 7) == "Up 0.3 in 7 days" && ReputationText.Trend(-0.2f, 1) == "Down 0.2 since the day before" &&
                    ReputationText.Trend(0.01f, 3) == "Steady in 3 days" && ReputationText.Trend(1, 0) == "", "the trend names its span");

            var categories = new[]
            {
                new CategoryReputation(ReputationCategory.Snow, 25, 4.8f, 0, null), new CategoryReputation(ReputationCategory.Lifts, 20, 3.0f, 0, null),
                new CategoryReputation(ReputationCategory.Value, 10, 4.5f, 0, null), new CategoryReputation(ReputationCategory.Safety, 10, null, 0, null)
            };
            Require(ReputationText.Praise(categories) == "Guests praise: snow, value.", ReputationText.Praise(categories));
            Require(ReputationText.Praise(new CategoryReputation[0]) == "", "no praise is no sentence");

            var causes = new List<CauseReputation>
            {
                Cause(ReputationCause.LongWaits, false, 0.1f, 0.2f), Cause(ReputationCause.IcyRuns, true, 0.1f, 0.5f), Cause(ReputationCause.Hunger, false, 0.1f, 0.2f, today: 0.9f)
            };
            ReputationText.Sort(causes, rated: true);
            Require(causes[0].Cause == ReputationCause.IcyRuns && causes[1].Cause == ReputationCause.LongWaits, "the dearest first, equal ones in a fixed order");
            ReputationText.Sort(causes, rated: false);
            Require(causes[0].Cause == ReputationCause.Hunger, "before a rating, today's most common first");

            // 4 % of runs on ice and queues at 4 % of the worst: a tenth together, neither alone.
            var small = new[] { Cause(ReputationCause.IcyRuns, true, 0.04f, 0.04f), Cause(ReputationCause.LongWaits, false, 0.04f, 0.04f), Cause(ReputationCause.Hunger, false, 0, 0) };
            List<CauseReputation> drivers = ReputationText.Drivers(small, rated: true);
            Require(drivers.Count == 2 && drivers[0].Cause == ReputationCause.IcyRuns && drivers[1].Cause == ReputationCause.LongWaits, "a reduced rating names what reduced it");
            // One injury in 200 guests is a fifth of the safety stars, on the first day too.
            var rare = new[] { Cause(ReputationCause.Injuries, false, 0, 0, today: 0.005f) };
            Require(ReputationText.Drivers(rare, rated: false).Count == 1, "a rare trouble today is named");

            Require(ReputationText.Missing(new KestrelReputation()) == "unavailable", "a world without reputation is not an unrated resort");
        }
    }
}
