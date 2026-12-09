using System;
using System.Collections.Generic;
using System.Text;
using OloEngine;

namespace Kestrel.UI
{
    // Managed driver for the native module's KestrelHudScript tests.
    public sealed class NativeHudSeamProbe : Entity
    {
        public int Request = -1;
        public int LastRunningSpeed;
        public int MaxSpeed;
        public bool Refused;
        public bool LateRefused;
        public bool StableRevision;
        public bool Resume;
        public bool SimulateLateRefusal;
        public bool SendToHud;
        private NativeResort m_Resort;

        private void OnCreate()
        {
            m_Resort = new NativeResort(() => 1_234_500, () => 0, () => Array.Empty<BuildingRecord>(),
                status: id => SimulateLateRefusal ? CommandStatus.Refused : GameCommands.GetStatus(id),
                refusalReason: id => SimulateLateRefusal ? "speed became unavailable" : GameCommands.GetRefusalReason(id));
        }

        private void OnUpdate(float dt)
        {
            long before = m_Resort.Revision;
            m_Resort.Refresh();
            StableRevision = before == m_Resort.Revision;
            LastRunningSpeed = (int)m_Resort.LastRunningSpeed;
            MaxSpeed = (int)m_Resort.MaxSpeed;
            if (Request >= 0)
            {
                m_Resort.RequestSpeed((SimSpeed)Request);
                if (SendToHud && FindEntityByName("Kestrel.UI.KestrelHud")?.As<KestrelHud>()?.View is IResortCommands hudCommands)
                    hudCommands.RequestSpeed((SimSpeed)Request);
                Request = -1;
            }
            if (Resume)
            {
                SpeedControl.TogglePause(m_Resort, m_Resort);
                Resume = false;
            }
            string refusal = HudFormat.SpeedRefusal(m_Resort);
            Refused = refusal?.Contains("the speed is 0") == true;
            LateRefused = refusal == "Speed refused: speed became unavailable";
        }
    }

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
            SlowerAndFasterLeaveAStoppedClockAlone();
            TheRevisionMovesOnlyWhenTheViewChanges();
            RevenueIsARunningTotalAndSnowIsKept();
            BuildingsMirrorTheBuildToolsAndFillThePanel();
            RevenueDoesNotDependOnFrameSizeOrSpeed();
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
            IResortStateView view = new PlaceholderResort(() => 1_234_500);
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
            SpeedControl.Step(view, commands, +1);
            SpeedControl.TogglePause(view, commands);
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
            resort.RequestSpeed(SimSpeed.Speed1);
            resort.Advance(0);
            // Raise the level in the same tick that reaches the stop: the clock
            // still knows it ran at 5.
            for (int i = 0; i < 200 && resort.Speed != SimSpeed.Paused; ++i)
            {
                if (resort.Date.MinuteOfDay >= PlaceholderResort.BreakdownMinute - 2)
                    resort.RequestSpeed(SimSpeed.Speed5);
                resort.Advance(1.0f);
            }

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
            SpeedControl.TogglePause(resort, resort);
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

        private static void SlowerAndFasterLeaveAStoppedClockAlone()
        {
            var resort = new PlaceholderResort(() => 0);
            resort.RequestSpeed(SimSpeed.Speed5);
            for (int i = 0; i < 200 && resort.StopReason == null; ++i)
                resort.Advance(1.0f);
            var commands = new RecordingCommands();
            SpeedControl.Step(resort, commands, -1);
            SpeedControl.Step(resort, commands, +1);
            ExpectEqual(0, commands.Requests.Count, "neither - nor = sends a command while the clock is stopped");
            Expect(resort.StopReason != null, "the stop reason stays on screen");
        }

        private static void TheRevisionMovesOnlyWhenTheViewChanges()
        {
            var resort = new PlaceholderResort(() => 0);
            resort.RequestSpeed(SimSpeed.Paused);
            resort.Advance(0);
            long paused = resort.Revision;
            resort.Advance(1.0f);
            resort.Advance(1.0f);
            ExpectEqual(paused, resort.Revision, "a paused clock with nothing changing keeps its revision");
            resort.RequestSpeed(SimSpeed.Speed1);
            resort.Advance(1.0f);
            Expect(resort.Revision != paused, "a running clock moves the revision");
        }

        private static void RevenueIsARunningTotalAndSnowIsKept()
        {
            var resort = new PlaceholderResort(() => 0);
            resort.RequestSpeed(SimSpeed.Speed5);
            long lastRevenue = 0;
            int lastSnow = resort.Weather.SnowDepthCm;
            int lastDay = resort.Date.Day;
            bool fell = false, snowDropped = false, resetAtMidnight = false;
            for (int i = 0; i < 3000; ++i)
            {
                if (resort.Speed == SimSpeed.Paused)
                    resort.RequestSpeed(SimSpeed.Speed5); // resume after the breakdown stop
                resort.Advance(1.0f);
                long revenue = resort.FindLift(PlaceholderResort.ChairId).RevenueToday;
                if (resort.Date.Day != lastDay)
                {
                    resetAtMidnight |= revenue < lastRevenue;
                    lastDay = resort.Date.Day;
                }
                else if (revenue < lastRevenue)
                {
                    fell = true;
                }
                lastRevenue = revenue;
                snowDropped |= resort.Weather.SnowDepthCm < lastSnow;
                lastSnow = resort.Weather.SnowDepthCm;
            }
            Expect(!fell, "revenue never falls within a day");
            Expect(resetAtMidnight, "revenue starts again at midnight");
            Expect(!snowDropped, "snow depth is kept from day to day");
        }

        // A placed building as the build mode reports it: a test fixture, not a
        // definition. The build mode's real buildings are content data
        // (Assets/Content/Buildings.olocontent, #1843).
        private static BuildingRecord PlacedTicketOfficeFixture() =>
            new BuildingRecord(42, "Ticket office", 45_000, new OloEngine.Vector3(1, 2, 3), new OloEngine.Vector3(10, 5, 8));

        private static void BuildingsMirrorTheBuildToolsAndFillThePanel()
        {
            var placed = new List<BuildingRecord> { PlacedTicketOfficeFixture() };
            var resort = new PlaceholderResort(() => 0, () => placed);
            resort.Advance(0);
            ExpectEqual(1, resort.Buildings.Count, "a placed building appears in the view");
            IBuildingView office = resort.FindBuilding(42);
            Expect(office != null, "found by its entity ID");
            if (office != null)
            {
                InfoPanelContent content = InfoPanel.ForBuilding(office);
                ExpectEqual("Ticket office", content.Title, "the panel names the building");
                Expect(content.Summary.Contains("Build cost 450"), $"the summary gives its cost: '{content.Summary}'");
                Expect(content.Badge.Glyph.Length > 0 && content.Badge.Label.Length > 0, "status is glyph plus text");
                Expect(content.Detail.StartsWith("Footprint 10 x 8 m"), $"detail on demand: '{content.Detail}'");
            }
            long before = resort.Revision;
            placed.Clear(); // undone
            resort.Advance(0);
            ExpectEqual(0, resort.Buildings.Count, "an undone building leaves the view");
            Expect(resort.Revision != before, "and the HUD is told");

            // Redo restores the same entity: it keeps its original build date.
            for (int i = 0; i < 600; ++i)
                resort.Advance(1.0f);
            placed.Add(PlacedTicketOfficeFixture());
            resort.Advance(0);
            IBuildingView redone = resort.FindBuilding(42);
            Expect(redone != null && office != null &&
                   HudFormat.Date(redone.Built) == HudFormat.Date(office.Built), "a redone building keeps its build date");
        }

        private static void RevenueDoesNotDependOnFrameSizeOrSpeed()
        {
            long RevenueAtStop(SimSpeed speed, float frame)
            {
                var resort = new PlaceholderResort(() => 0);
                resort.RequestSpeed(speed);
                for (int i = 0; i < 100000 && resort.StopReason == null; ++i)
                    resort.Advance(frame);
                return resort.FindLift(PlaceholderResort.ChairId).RevenueToday;
            }

            long slow = RevenueAtStop(SimSpeed.Speed1, 0.25f);
            ExpectEqual(slow, RevenueAtStop(SimSpeed.Speed2, 0.25f), "revenue at the stop is the same at speed 2");
            ExpectEqual(slow, RevenueAtStop(SimSpeed.Speed5, 0.37f), "and at speed 5 with uneven frames");
            Expect(slow > 0, "the chair earned something by 09:40");
        }

        private static void ExtremeValuesStillFormat()
        {
            ExpectEqual("Funds 92,233,720,368,547,758", HudFormat.Money(long.MaxValue), "largest balance");
            ExpectEqual("Funds -1,500", HudFormat.Money(-150_000), "debt keeps its sign");
            ExpectEqual("Rating 5.0 / 5", HudFormat.Rating(float.PositiveInfinity), "rating clamps");
            ExpectEqual("Rating 0.0 / 5", HudFormat.Rating(-3), "rating clamps low");
            ExpectEqual("Guests 1,000,000", HudFormat.Guests(1000000), "a million guests");
            ExpectEqual("Sat 1 Jan 10000  00:00", HudFormat.Date(new ResortDate(10000, 1, 1, 0)),
                        "the native clock can advance beyond System.DateTime's range");
        }
    }
}
