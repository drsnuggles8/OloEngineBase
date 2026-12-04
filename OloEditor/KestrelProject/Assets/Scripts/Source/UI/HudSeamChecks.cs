using System;
using System.Collections.Generic;
using System.Text;

namespace Kestrel.UI
{
    // The seam test's managed half (#1753). OloEngine-Tests'
    // KestrelHudSeam.PlaceholderValuesReachTheHudAndSpeedGoesOutAsACommand loads
    // Kestrel-Scripting.dll into the real Mono runtime and calls Run(); any broken
    // expectation throws with every failure listed. It drives the presenters and
    // the placeholder through the two seam interfaces only, as the HUD does.
    public static class HudSeamChecks
    {
        private sealed class RecordingCommands : IResortCommands
        {
            public readonly List<SimSpeed> Requests = new List<SimSpeed>();
            public void RequestSpeed(SimSpeed speed) => Requests.Add(speed);
        }

        private static readonly StringBuilder s_Failures = new StringBuilder();

        public static void Run()
        {
            s_Failures.Clear();
            PlaceholderValuesReachTheDisplayedText();
            SpeedControlsEmitCommandsAndWriteNothing();
            TheSimulationAppliesARequestOnItsOwnTick();
            ABreakdownStopsTheClockAndNamesItsCause();
            TheStopConditionFiresAtTheSameInstantAtEverySpeed();
            TheFeedShowsNewestFirstAndForgetsDismissed();
            ExtremeValuesStillFormat();
            if (s_Failures.Length > 0)
                throw new InvalidOperationException("KestrelHud seam checks failed:\n" + s_Failures);
        }

        private static void Expect(bool condition, string what)
        {
            if (!condition)
                s_Failures.Append("  - ").Append(what).Append('\n');
        }

        private static void ExpectEqual<T>(T expected, T actual, string what)
        {
            if (!EqualityComparer<T>.Default.Equals(expected, actual))
                s_Failures.Append($"  - {what}: expected '{expected}', got '{actual}'\n");
        }

        private static void PlaceholderValuesReachTheDisplayedText()
        {
            IResortStateView view = new PlaceholderResort(() => 12345);
            string all = HudFormat.Indicators(view, HudIndicators.All);
            Expect(all.StartsWith("Sat 16 Dec 1950  08:20"), $"date leads the HUD line: '{all}'");
            Expect(all.Contains("Funds 12,345"), $"money comes from the view's money source: '{all}'");
            Expect(all.Contains("Guests 0"), $"no guests before opening: '{all}'");
            Expect(all.Contains("Rating 3.9 / 5"), $"rating shows on a 5 scale: '{all}'");
            Expect(all.Contains("Snowfall"), $"weather is named: '{all}'");

            string some = HudFormat.Indicators(view, HudIndicators.Money | HudIndicators.Guests);
            ExpectEqual("Funds 12,345   |   Guests 0", some, "switched-off indicators disappear");
            ExpectEqual("", HudFormat.Indicators(view, HudIndicators.None), "no indicators, empty line");
        }

        private static void SpeedControlsEmitCommandsAndWriteNothing()
        {
            var resort = new PlaceholderResort(() => 0);
            IResortStateView view = resort;
            var commands = new RecordingCommands();
            var control = new SpeedControl();

            SpeedControl.Step(view, commands, +1);
            control.Observe(view);
            control.TogglePause(view, commands);
            SpeedControl.Step(view, commands, -1); // already at the slowest level: nothing to send

            ExpectEqual(2, commands.Requests.Count, "two commands sent");
            if (commands.Requests.Count == 2)
            {
                ExpectEqual(SimSpeed.Speed2, commands.Requests[0], "faster asks for speed 2");
                ExpectEqual(SimSpeed.Paused, commands.Requests[1], "pause asks for a pause");
            }
            ExpectEqual(SimSpeed.Speed1, view.Speed, "the UI never sets the speed itself");
            ExpectEqual(0, resort.AppliedSpeedRequests, "the simulation saw no write");
            ExpectEqual("Speed 1", HudFormat.ClockState(view), "clock state in words");
        }

        private static void TheSimulationAppliesARequestOnItsOwnTick()
        {
            var resort = new PlaceholderResort(() => 0);
            resort.RequestSpeed(SimSpeed.Speed3);
            ExpectEqual(SimSpeed.Speed1, resort.Speed, "a request waits for the tick");
            resort.Advance(0);
            ExpectEqual(SimSpeed.Speed3, resort.Speed, "the tick applies it");
            resort.RequestSpeed((SimSpeed)9);
            resort.Advance(0);
            ExpectEqual(SimSpeed.Speed3, resort.Speed, "an out-of-range level is refused");
        }

        private static void ABreakdownStopsTheClockAndNamesItsCause()
        {
            var resort = new PlaceholderResort(() => 0);
            var control = new SpeedControl();
            resort.RequestSpeed(SimSpeed.Speed5);
            for (int i = 0; i < 200 && resort.Speed != SimSpeed.Paused; ++i)
            {
                control.Observe(resort); // as the HUD does every frame
                resort.Advance(1.0f);
            }
            control.Observe(resort);

            ExpectEqual(SimSpeed.Paused, resort.Speed, "the breakdown stops the clock");
            ExpectEqual("Stopped: The Weisshorn T-bar has broken down", HudFormat.ClockState(resort), "stop reason shown");
            ExpectEqual(1, resort.Notifications.Count, "one notification");
            if (resort.Notifications.Count == 1)
            {
                ResortNotification n = resort.Notifications[0];
                Expect(n.Text.StartsWith("The Weisshorn T-bar has broken down."), $"names its cause: '{n.Text}'");
                ExpectEqual(PlaceholderResort.TBarId, n.SubjectLiftId, "points at the lift");
                StatusBadge badge = HudFormat.NotificationBadge(n.Kind);
                Expect(badge.Glyph.Length > 0 && badge.Label == "Problem", "text plus icon, not colour alone");
            }
            ILiftView tbar = resort.FindLift(PlaceholderResort.TBarId);
            StatusBadge liftBadge = HudFormat.LiftBadge(tbar.Status);
            ExpectEqual("!", liftBadge.Glyph, "broken-down glyph");
            Expect(HudFormat.LiftSummary(tbar).StartsWith("Broken down: Drive bullwheel bearing failed"),
                   "the summary leads with status and cause");

            // The player resumes; the reason clears and the clock runs at the speed it
            // had when the simulation stopped it, not at speed 1.
            control.TogglePause(resort, resort);
            resort.Advance(0);
            ExpectEqual(SimSpeed.Speed5, resort.Speed, "resume after a stop condition returns to the speed before it");
            ExpectEqual(null, resort.StopReason, "resuming clears the stop reason");
        }

        private static void TheStopConditionFiresAtTheSameInstantAtEverySpeed()
        {
            // Principle 5: speed changes the rate, not the outcome. Run to the stop at
            // speed 1 and at speed 5 with uneven frame times; both stop at one instant.
            string StopAt(SimSpeed speed, float frame)
            {
                var resort = new PlaceholderResort(() => 0);
                resort.RequestSpeed(speed);
                for (int i = 0; i < 100000 && resort.StopReason == null; ++i)
                    resort.Advance(frame);
                return HudFormat.Date(resort.Date) + " / " + HudFormat.LiftSummary(resort.FindLift(PlaceholderResort.TBarId));
            }

            // 0.37 s at speed 5 is 3.7 simulated minutes a frame, which does not divide
            // the 80 minutes to the breakdown: a clock that ran past the event would
            // stop at 09:42, not 09:40. (0.5 s steps land on it exactly by coincidence.)
            ExpectEqual(StopAt(SimSpeed.Speed1, 0.016f), StopAt(SimSpeed.Speed5, 0.37f), "same state at the stop");
            Expect(StopAt(SimSpeed.Speed5, 0.37f).StartsWith("Sat 16 Dec 1950  09:40"), "the stop is at the event's own minute");
        }

        private static void TheFeedShowsNewestFirstAndForgetsDismissed()
        {
            var date = new ResortDate(1950, 12, 16, 600);
            var all = new List<ResortNotification>();
            for (int i = 1; i <= 6; ++i)
                all.Add(new ResortNotification(i, NotificationKind.Info, $"n{i}", date, -1));
            var feed = new NotificationFeed(4);
            Expect(feed.Update(all), "first update changes the feed");
            ExpectEqual(6, feed.Visible[0].Id, "newest first");
            ExpectEqual(3, feed.Visible[3].Id, "four rows");
            Expect(!feed.Update(all), "no change, no rebuild");
            feed.Dismiss(6);
            Expect(feed.Update(all), "dismissing changes the feed");
            ExpectEqual(5, feed.Visible[0].Id, "dismissed one gone");
            ExpectEqual(2, feed.Visible[3].Id, "the next older fills in");
        }

        private static void ExtremeValuesStillFormat()
        {
            ExpectEqual("Funds 9,223,372,036,854,775,807", HudFormat.Money(long.MaxValue), "largest balance");
            ExpectEqual("Funds -1,500", HudFormat.Money(-1500), "debt keeps its sign");
            ExpectEqual("Rating 5.0 / 5", HudFormat.Rating(float.PositiveInfinity), "rating clamps");
            ExpectEqual("Rating 0.0 / 5", HudFormat.Rating(-3), "rating clamps low");
            ExpectEqual("Guests 1,000,000", HudFormat.Guests(1000000), "a million guests");
        }
    }
}
