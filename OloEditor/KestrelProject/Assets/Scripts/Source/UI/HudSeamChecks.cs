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
        public bool HasStopReason;
        public bool Resume;
        public bool SimulateLateRefusal;
        public bool SendToHud;
        // The advance dialog, as a player drives it: open, choose a target, flip the
        // stop conditions in AdvanceToggleBits (ClockEvent bits), Go.
        public bool AdvanceGo;
        public int AdvanceTargetChoice = -1;
        public int AdvanceToggleBits;
        // Send the HUD a raw advance to the clock's current second, which the clock refuses.
        public bool AdvanceToNow;
        // Show "Parked Widget" with a new WidgetVisibility, as a script instance
        // created by a load sees a widget that was hidden when the game was saved.
        public bool ShowParkedWidget;
        private readonly AdvanceDialog m_Dialog = new AdvanceDialog();
        private NativeResort m_Resort;

        private void OnCreate()
        {
            m_Resort = new NativeResort(() => 1_234_500,
                status: id => SimulateLateRefusal ? CommandStatus.Refused : GameCommands.GetStatus(id),
                refusalReason: id => SimulateLateRefusal ? "speed became unavailable" : GameCommands.GetRefusalReason(id));
        }

        private void OnUpdate(float dt)
        {
            long before = m_Resort.Revision;
            m_Resort.Refresh();
            StableRevision = before == m_Resort.Revision;
            HasStopReason = m_Resort.StopReason != null;
            LastRunningSpeed = (int)m_Resort.LastRunningSpeed;
            MaxSpeed = (int)m_Resort.MaxSpeed;
            if (Request >= 0)
            {
                m_Resort.RequestSpeed((SimSpeed)Request);
                if (SendToHud && FindEntityByName("Kestrel.UI.KestrelHud")?.As<KestrelHud>()?.View is IResortCommands hudCommands)
                    hudCommands.RequestSpeed((SimSpeed)Request);
                Request = -1;
            }
            if (AdvanceGo)
            {
                m_Dialog.Open(m_Resort);
                if (AdvanceTargetChoice >= 0)
                    m_Dialog.Select((AdvanceTarget)AdvanceTargetChoice);
                for (var c = ClockEvent.Year; c < ClockEvent.Count; ++c)
                {
                    if ((AdvanceToggleBits & (int)ClockEvents.Bit(c)) != 0)
                        m_Dialog.Toggle(c);
                }
                m_Dialog.Submit(m_Resort, m_Resort);
                AdvanceGo = false;
            }
            if (ShowParkedWidget)
            {
                new WidgetVisibility().SetShown(FindEntityByName("Parked Widget"), true);
                ShowParkedWidget = false;
            }
            if (AdvanceToNow)
            {
                if (FindEntityByName("Kestrel.UI.KestrelHud")?.As<KestrelHud>()?.View is IResortCommands hud)
                    hud.RequestAdvance(new AdvanceRequest(m_Resort.Now, 0));
                AdvanceToNow = false;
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
            public readonly List<AdvanceRequest> Advances = new List<AdvanceRequest>();
            public void RequestSpeed(SimSpeed speed) => Requests.Add(speed);
            public void RequestAdvance(AdvanceRequest request) => Advances.Add(request);
        }

        private static readonly StringBuilder s_Failures = new StringBuilder();

        public static void CheckNextReturn(ulong lift, ulong expected)
        {
            ulong next = InternalCalls.Construction_GetClosedReturn(lift);
            if (next != expected)
                throw new InvalidOperationException($"Lift {lift} offers piste {next}, expected {expected}.");
        }

        public static void CheckReturnLink(ulong id, uint expected)
        {
            uint link = InternalCalls.Construction_GetOperation(id, out _, out _, out _, out _);
            if (link != expected)
                throw new InvalidOperationException($"Construction {id} has link {link}, expected {expected}.");
        }

        // The native fixture invokes this with the two live records published.
        public static void CheckFirstDescent(uint fixtureStaffing)
        {
            s_Failures.Clear();
            var hover = KestrelStyle.HoverPosition(new Vector2(1010, 535), new Vector2(1920, 1080), 1.5f, new Vector2(432, 392));
            Expect(hover.X >= 0 && hover.X + 250 <= 1280 - 432, "run name clears the legend at the First Descent bend");
            var gutterHover = KestrelStyle.HoverPosition(new Vector2(1275, 500), new Vector2(1280, 720), 1.0f, new Vector2(432, 392));
            Expect(gutterHover.X >= 0 && gutterHover.X + 250 + KestrelStyle.PanelGap <= 1280 - 432, "run name clears the legend from the right gutter");
            var resort = new NativeResort();
            resort.Refresh();
            Expect(InternalCalls.Construction_GetBase(out Vector2 center, out float radius) && radius > 0, "playable base");
            var tow = resort.FindBuilding(1);
            var piste = resort.FindBuilding(2);
            ExpectEqual("Larch Meadow", piste?.Name, "selected named return");
            foreach (var row in new[] { tow, piste })
            {
                Expect(row != null, "Built includes both constructions");
                if (row == null)
                    continue;
                uint link = InternalCalls.Construction_GetOperation(row.Id, out ulong remaining, out _, out _, out _);
                ExpectEqual(0u, link, "connected route");
                ExpectEqual(0UL, remaining, "paid test finished");
                bool isLift = row.Id == 1;
                var panel = KestrelHud.RoutePanel(resort, row, isLift, false);
                ExpectEqual("Open", panel.Badge.Label, "green after first opening");
                ExpectEqual(BadgeTone.Good, panel.Badge.Tone, "green badge");
                Expect(panel.Summary.Contains("Ctrl+L close"), "construction controls remain visible");
                var expanded = KestrelHud.RoutePanel(resort, row, isLift, true);
                Expect(expanded.Summary.Contains(panel.Summary), "expanding keeps the route controls and connection");
                if (isLift)
                {
                    Expect(expanded.Subtitle.Contains("Build cost"), "expanded tow cost");
                    if (fixtureStaffing != 0)
                        Expect(expanded.Detail.Contains("Test coverage, no wages"), "explicit lab coverage");
                    else
                        Expect(expanded.Detail.Contains("Resort limit auto") && expanded.Detail.Contains("Wage "), "paid operators");
                    Expect(expanded.Summary.Contains("Queue"), "operating line details");
                    Expect(expanded.Detail.Split('\n').Length <= 7, "staff panel fits above dock");
                }
                else
                {
                    Expect(KestrelHud.LineFor(resort, row.Id) == null, "another record cannot select the tow");
                    Expect(expanded.Detail.Contains("Open without testing"), "piste keeps construction details");
                }
                Expect(!ConstructionCommands.Undo(row.Id).Accepted, "opening is permanent");
            }
            if (s_Failures.Length != 0)
                throw new InvalidOperationException(s_Failures.ToString());
        }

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
            MissingFundsAreUnavailableNeverZero();
            BuildingStatusIsInWordsFromTheLifecycle();
            AdvanceTargetsBecomeOneCommandOnTheClocksCalendar();
            AdvanceStopConditionsAndRefusalsAreInWords();
            LiftOperationIsInWordsAndMissingValuesAreSaid();
            TestProgressComesFromTheRunsDuration();
            AQueueIsExplainedWithSharesThatAddUp();
            TheLegendsNotesTakeTheRoomThePanelLeaves();
            ThePatrolSaysWhatIsMostUrgent();
            TheProblemListIsTheModulesRows();
            ThePanelAndThePointerSayTheListsSentence();
            OnlyANewSeriousProblemIsAnnounced();
            ThemeChecks.Run();
            if (s_Failures.Length > 0)
                throw new InvalidOperationException("KestrelHud seam checks failed:\n" + s_Failures);
        }

        // The lift panel's test bar reads the site's test duration, not the first countdown it saw:
        // a run loaded half done shows half, as one watched from its start does.
        private static void TestProgressComesFromTheRunsDuration()
        {
            Expect(Math.Abs(KestrelHud.TestProgress(60, 60)) < 1e-5f, "a test run that just started shows 0 %");
            Expect(Math.Abs(KestrelHud.TestProgress(30, 60) - 0.5f) < 1e-5f, "a run loaded with 30 of 60 s left shows 50 %");
            Expect(Math.Abs(KestrelHud.TestProgress(0, 60) - 1.0f) < 1e-5f, "a finished run shows 100 %");
            Expect(Math.Abs(KestrelHud.TestProgress(90, 60)) < 1e-5f, "a countdown past the duration clamps to 0 %");
            Expect(Math.Abs(KestrelHud.TestProgress(0, 0) - 1.0f) < 1e-5f && Math.Abs(KestrelHud.TestProgress(5, 0)) < 1e-5f,
                   "an unknown duration shows done only when no time is left");
        }

        // The ski patrol (#1857): a casualty before the sweeps before the day's average, a
        // piste's sweep with its time, and the keys' next crew.
        private static void ThePatrolSaysWhatIsMostUrgent()
        {
            var watch = new PatrolView.Watch { Automatic = true, Hired = 3, OnDuty = 3, Casualties = 1, NextHelpAt = 1_240, RunsHeld = 2, Reached = 4, AverageSeconds = 400 };
            ExpectEqual("Skier hurt on Larch Meadow, help in 4 min   |   Patrol 3 on duty", PatrolView.Line(watch, 1_000, "Larch Meadow"), "help on the way");
            ExpectEqual("Skier hurt on Larch Meadow, help in under a minute   |   Patrol 3 on duty", PatrolView.Line(watch, 1_300, "Larch Meadow"), "help is due");
            watch.NextHelpFromOutside = true;
            watch.NextHelpAt = 1_000 + 38 * 60;
            watch.Casualties = 2;
            ExpectEqual("2 skiers hurt, valley rescue in 38 min   |   Patrol 3 on duty", PatrolView.Line(watch, 1_000, "Larch Meadow"), "everybody busy");
            ExpectEqual("2 skiers hurt, valley rescue in 28 min   |   Patrol 3 on duty", PatrolView.Line(watch, 1_600, "Larch Meadow"), "the wait counts down");
            ExpectEqual("Skier hurt on Larch Meadow, valley rescue in 38 min   |   No ski patrol hired",
                        PatrolView.Line(new PatrolView.Watch { Casualties = 1, NextHelpAt = 1_000 + 38 * 60, NextHelpFromOutside = true }, 1_000, "Larch Meadow"), "nobody hired, somebody hurt");
            watch.Casualties = 0;
            ExpectEqual("Patrol 3 on duty   |   2 pistes wait for the opening sweep", PatrolView.Line(watch, 1_000, ""), "morning");
            watch.RunsHeld = 0;
            ExpectEqual("Patrol 3 on duty   |   Help took 7 min on average today", PatrolView.Line(watch, 1_000, ""), "a quiet day");
            ExpectEqual("No ski patrol hired", PatrolView.Line(new PatrolView.Watch(), 1_000, ""), "nobody hired");

            var lines = new System.Collections.Generic.List<string>();
            KestrelHud.FeedLines(lines, "lifts", "patrol", true, "guests", "notices");
            ExpectEqual("lifts, patrol, guests, notices", string.Join(", ", lines), "somebody hurt comes before the day's figures");
            KestrelHud.FeedLines(lines, "lifts", "patrol", false, "guests", "notices");
            ExpectEqual("lifts, guests, notices, patrol", string.Join(", ", lines), "a quiet patrol takes no row from what is shut");
            KestrelHud.FeedLines(lines, "lifts", null, false, null, null);
            ExpectEqual("lifts", string.Join(", ", lines), "a resort with nothing else to say");

            var calendar = new ResortCalendar(1950, 1, 1, 8 * 3600 + 30 * 60);
            var run = new PatrolView.RunState { State = PatrolView.Sweep.Sweeping, At = 8 * 3600 + 12 * 60, Held = true, CoverSeconds = 200 };
            string details = PatrolView.Details(watch, run, calendar);
            Expect(details.Contains("Being swept, opens 08:12") && details.Contains("Help in 3 min") && details.Contains("Patrol auto (3)"), $"a held piste says when it opens: '{details}'");
            run.State = PatrolView.Sweep.Pending;
            run.Held = false;
            run.CoverSeconds = uint.MaxValue;
            run.Why = "Nobody has checked it today, so more guests get hurt.";
            details = PatrolView.Details(watch, run, calendar);
            Expect(details.Contains(run.Why) && details.Contains("No patroller on duty"), $"an unswept piste says so in the module's words: '{details}'");

            Expect(PatrolView.NextCrew(watch, KeyCode.PageUp, out bool automatic, out uint crew) && !automatic && crew == 4, "up from automatic adds to the crew hired now");
            Expect(PatrolView.NextCrew(watch, KeyCode.PageDown, out automatic, out crew) && !automatic && crew == 2, "down takes one away");
            Expect(!PatrolView.NextCrew(watch, KeyCode.Home, out _, out _), "already automatic: nothing to send");
            Expect(!PatrolView.NextCrew(new PatrolView.Watch(), KeyCode.PageDown, out _, out _), "nobody left to take away");
        }

        // The list of problems (#2177): the module's rows as they come, words and order untouched.
        private static void TheProblemListIsTheModulesRows()
        {
            const string rows = "3\t5\t301\t12 14\t2\tLift #12 and Lift #14 do not run\tIt has no operator.\tRaise the operator limit in its details, or set it to auto.\n" +
                                "2\t13\t0\t7\t0\tA\\tB \\\\ C lacks snow\tThere is no snow on it.\tMake snow with guns beside it, or close it until it snows.\n" +
                                "1\t21\t0\t\t120\tGuests: went hungry\t9 % of today's guests, and it costs 0.6 stars.\tBuild a hut or restaurant where they pass.";
            List<ResortProblem> problems = ProblemList.Parse(rows, line => line == 301 ? 4 : -1);
            ExpectEqual(3, problems.Count, "one problem a row");
            ExpectEqual("Lift #12 and Lift #14 do not run", problems[0].What, "what does not work");
            ExpectEqual("It has no operator.", problems[0].Why, "why, in the module's words");
            Expect(problems[0].Level == ProblemLevel.Serious && problems[0].Lift == 4 && problems[0].Building == 12 && problems[0].HasPlace, "Show goes to the first of them");
            ExpectEqual("A\tB \\ C lacks snow", problems[1].What, "a piste's name can hold anything");
            Expect(problems[1].Lift == -1 && problems[1].Building == 7, "a piste has no lift");
            Expect(!problems[2].HasPlace && problems[2].Things.Length == 0, "the guests' trouble has no place");
            ExpectEqual("It has no operator.", ProblemList.WhyOf(problems, 14), "the Built tab names every one of them");
            Expect(ProblemList.WhyOf(problems, 15) == null && ProblemList.WhyOf(null, 14) == null, "and nothing about a thing that works");
            ExpectEqual(0, ProblemList.Parse("", line => -1).Count, "nothing is wrong");
            ExpectEqual(0, ProblemList.Collect(new ClockOnly()).Count, "a view that knows of no problems has none");
            foreach (ProblemLevel level in new[] { ProblemLevel.Note, ProblemLevel.Warning, ProblemLevel.Serious })
                Expect(ProblemList.LevelName(level).Length > 0, $"{level} has a word, not only a colour");
        }

        private static void ThePanelAndThePointerSayTheListsSentence()
        {
            var noOperator = new ResortProblem(ProblemLevel.Serious, "Lift #1 does not run", "It has no operator.", "Raise the operator limit in its details, or set it to auto.", 1, 1, 0, 5, new[] { 1UL });
            var queue = new ResortProblem(ProblemLevel.Warning, "Lift #1: 90 waiting, 25 min", "At its limit.", "A second lift here.", 1, 1, 416, 7, new[] { 1UL });
            var closed = new ResortProblem(ProblemLevel.Note, "Lift #1 is not open", "It is not open.", "Test it, then open it.", 1, 1, 0, 0, new[] { 1UL });
            var resort = new PlaceholderResort(() => 0, () => new List<BuildingRecord> { PlacedTicketOfficeFixture() });
            resort.Advance(0);
            IBuildingView row = resort.FindBuilding(42);
            string[] stopped = InfoPanel.ForRoute(row, true, new[] { noOperator }, 0, true, 1_000, null).Summary.Split('\n');
            ExpectEqual(noOperator.Why, stopped[1], "the panel's second line says why");
            Expect(string.Join(" ", stopped).Contains("Helps: " + noOperator.Helps), "and what helps");
            foreach (string line in stopped)
                Expect(line.Length <= 60, $"a line fits the card: '{line}'");
            Expect(InfoPanel.ForRoute(row, true, new[] { queue }, 0, true, 1_000, null).Summary.Contains("Connected"), "a queue is told by its own card");
            Expect(InfoPanel.ForRoute(row, true, null, 0, true, 1_000, null).Summary.Contains("Connected"), "a lift without a problem runs");
            string shut = ProblemList.PanelSummary("Closed\nIt is not open.\nTest 10 before opening", new[] { closed });
            ExpectEqual("Closed\nIt is not open.\nTest 10 before opening", shut, "nothing is said twice, and the buttons say what to do");
            ExpectEqual("Lift #1\nIt has no operator.", ProblemList.Hover("Lift #1", new[] { noOperator, queue }, 44), "the pointer names the thing and says why");
            Expect(ProblemList.Hover("Lift #1", new ResortProblem[0], 44) == null, "nothing to say about a lift that works");
        }

        private static void OnlyANewSeriousProblemIsAnnounced()
        {
            ResortProblem Of(ProblemLevel level, uint cause, params ulong[] things) =>
                new ResortProblem(level, $"Lift #{things[0]} does not run", "It has no operator.", "Hire.", 1, things[0], 0, cause, things);
            var news = new ProblemNotices();
            Expect(news.Next(null, 0) == null, "no list yet");
            var start = new[] { Of(ProblemLevel.Serious, 5, 1) };
            Expect(news.Next(start, 0) == null, "what is wrong when the game starts waits in the list");
            Expect(news.Next(start, 0) == null && news.Next(start, 40) == null, "a problem that stays is not told again, however long");
            Expect(news.Next(new[] { Of(ProblemLevel.Serious, 5, 1), Of(ProblemLevel.Warning, 7, 2) }, 40) == null, "a warning is no notice");
            var joined = new[] { Of(ProblemLevel.Serious, 5, 1, 3) };
            ExpectEqual("Lift #1 does not run. It has no operator.", news.Next(joined, 41), "another lift with the same cause is news");
            Expect(news.Next(joined, 41) == null, "once");
            Expect(news.Next(start, 41) == null && news.Next(joined, 41) == null, "one that comes and goes is told once a day");
            Expect(news.Next(start, 42) == null && news.Next(joined, 42) != null, "and again another day");
            Expect(news.Next(new ResortProblem[0], 42) == null, "nothing wrong, nothing said");
            string text = ProblemNotices.Text(new ResortProblem(ProblemLevel.Serious, "Lift #1, Lift #2 and 14 more do not run", "Its line is not in the piste network.", ""));
            ExpectEqual("Lift #1, Lift #2 and 14 more do not run.", text, "a notice is one line; the list has the rest");
        }

        public static void ChangeGrooming()
        {
            s_Failures.Clear();
            var service = new SnowServiceView();
            Expect(service.Refresh() && service.HasOrder(1), "Piste order was not published");
            Expect(service.OrderLabel(1).StartsWith("Normal"), "Expected normal service");
            Expect(service.Cycle(1).Accepted, "Priority command was refused");
            if (s_Failures.Length != 0)
                throw new InvalidOperationException(s_Failures.ToString());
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
                long revenue = resort.FindLift(PlaceholderResort.ChairId).RevenueToday.Value;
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
        }

        private static void RevenueDoesNotDependOnFrameSizeOrSpeed()
        {
            long RevenueAtStop(SimSpeed speed, float frame)
            {
                var resort = new PlaceholderResort(() => 0);
                resort.RequestSpeed(speed);
                for (int i = 0; i < 100000 && resort.StopReason == null; ++i)
                    resort.Advance(frame);
                return resort.FindLift(PlaceholderResort.ChairId).RevenueToday.Value;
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
            ExpectEqual("Rating 4.3 / 5", HudFormat.Rating(4.25f), "half a tenth rounds up, as in the rating panel");
            ExpectEqual("Guests 1,000,000", HudFormat.Guests(1000000), "a million guests");
            ExpectEqual("Sat 1 Jan 10000  00:00", HudFormat.Date(new ResortDate(10000, 1, 1, 0)),
                        "the native clock can advance beyond System.DateTime's range");
        }

        private static void MissingFundsAreUnavailableNeverZero()
        {
            ExpectEqual("Funds unavailable", HudFormat.Money(null), "no book or no complete ledger publish is not a balance of 0");
            ExpectEqual("Funds 0", HudFormat.Money(0), "a real zero balance still shows as 0");
            IResortStateView view = new PlaceholderResort(() => 0);
            Expect(HudFormat.Indicators(view, HudIndicators.Money) == "Funds 0", "the indicator formats a present balance");
        }

        private static void BuildingStatusIsInWordsFromTheLifecycle()
        {
            var sketch = new TrailTool();
            sketch.Place(new Vector3(342, 0, -2070), 2, false);
            sketch.Place(new Vector3(381, 0, -2070), 0, false);
            ExpectEqual(1200u, sketch.Payload(1, 2).Widths[0], "a first piste leaves room beside the tow");
            ExpectEqual(BadgeTone.Alert, InfoPanel.BuildingBadge(BuildingLifecycle.Closed, BuildingClosures.None).Tone, "closed is red");
            ExpectEqual("Testing   60 sim s left", InfoPanel.TestStatus(60), "the clock owns the countdown");
            ExpectEqual("Test complete   Ctrl+G open", InfoPanel.TestStatus(0), "open only when ready");
            ExpectEqual("Closed", InfoPanel.BuildingBadge(BuildingLifecycle.Closed, BuildingClosures.None).Label, "red is closed");
            ExpectEqual("Test run", InfoPanel.BuildingBadge(BuildingLifecycle.TestRun, BuildingClosures.None).Label, "yellow is a test run");
            ExpectEqual("Open", InfoPanel.BuildingBadge(BuildingLifecycle.Open, BuildingClosures.None).Label, "green is open");
            ExpectEqual("Closed for now", InfoPanel.BuildingBadge(BuildingLifecycle.Open, BuildingClosures.Weather | BuildingClosures.Safety).Label,
                        "an open building can be closed for now; the module says why");
            ExpectEqual("Status unavailable", InfoPanel.BuildingBadge(null, BuildingClosures.None).Label, "no lifecycle is said, not guessed");
            var glyphs = new HashSet<string>();
            foreach (BuildingLifecycle? lifecycle in new BuildingLifecycle?[] { BuildingLifecycle.Closed, BuildingLifecycle.TestRun, BuildingLifecycle.Open, null })
                glyphs.Add(InfoPanel.BuildingBadge(lifecycle, BuildingClosures.None).Glyph);
            ExpectEqual(4, glyphs.Count, "each status has its own glyph, not only its own colour");
        }

        // A view with just what the advance dialog reads.
        private sealed class ClockOnly : IResortStateView
        {
            public ResortCalendar Cal = new ResortCalendar(1950, 1, 1, 8 * 3600 + 30 * 60);
            public ulong NowSeconds;
            public string Refusal;
            public ResortDate Date => Cal.DateOf(NowSeconds);
            public bool ClockAvailable { get; set; } = true;
            public ulong Now => NowSeconds;
            public ResortCalendar? Calendar => ClockAvailable ? Cal : (ResortCalendar?)null;
            public WeatherView? Weather => null;
            public long? Money => null;
            public int? Guests => null;
            public float? Rating => null;
            public SimSpeed Speed => SimSpeed.Paused;
            public bool Advancing => false;
            public SimSpeed LastRunningSpeed => SimSpeed.Speed1;
            public SimSpeed MaxSpeed => SimSpeed.Speed5;
            public string StopReason => null;
            public string SpeedRefusal => null;
            public string AdvanceRefusal => Refusal;
            public uint DefaultStopMask => ClockEvents.Bit(ClockEvent.Alert) | ClockEvents.Bit(ClockEvent.SkiSeasonOpen);
            public IReadOnlyList<ILiftView> Lifts { get; set; }
            public IReadOnlyList<ResortNotification> Notifications => null;
            public ILiftView FindLift(int id) => null;
            public IReadOnlyList<IBuildingView> Buildings => Array.Empty<IBuildingView>();
            public IBuildingView FindBuilding(ulong id) => null;
            public long Revision => 0;
        }

        private static void AdvanceTargetsBecomeOneCommandOnTheClocksCalendar()
        {
            const ulong day = ResortCalendar.SecondsPerDay;
            const ulong morning = 8 * 3600 + 30 * 60;
            // 20:00 on 31 Jan 1950: the next morning is in February.
            var view = new ClockOnly { NowSeconds = 30 * day + 20 * 3600 };
            var dialog = new AdvanceDialog();
            var commands = new RecordingCommands();
            dialog.Open(view);
            ExpectEqual(view.DefaultStopMask, dialog.StopMask, "the dialog opens with the clock's default stop conditions");
            Expect(dialog.Submit(view, commands), "next morning sends");
            ExpectEqual(1, commands.Advances.Count, "one command per Go");
            ExpectEqual(31 * day + morning, commands.Advances[0].Target, "next morning is tomorrow when the lifts open");
            ExpectEqual(0u, commands.Advances[0].Speed, "advance runs as fast as the clock allows");
            ExpectEqual(0, commands.Requests.Count, "advance sends no speed command");
            Expect(!dialog.IsOpen, "Go closes the dialog");

            view.NowSeconds = 31 * day + 2 * 3600; // 02:00: this morning is still ahead
            dialog.Open(view);
            dialog.Submit(view, commands);
            ExpectEqual(31 * day + morning, commands.Advances[1].Target, "before the lifts open, next morning is today's");

            dialog.Open(view);
            dialog.Select(AdvanceTarget.NextWeek);
            dialog.Submit(view, commands);
            ExpectEqual(38 * day + morning, commands.Advances[2].Target, "in a week is seven mornings on");

            dialog.Open(view);
            dialog.Select(AdvanceTarget.SeasonOpening);
            dialog.Toggle(ClockEvent.SkiSeasonOpen); // the player unticks it: the target still needs it
            dialog.Submit(view, commands);
            ExpectEqual(0ul, commands.Advances[3].Target, "the season target is the clock's own opening event, not a date");
            Expect((commands.Advances[3].StopMask & ClockEvents.Bit(ClockEvent.SkiSeasonOpen)) != 0, "the opening event ends it");
            Expect((commands.Advances[3].StopMask & ClockEvents.Bit(ClockEvent.Alert)) != 0, "the ticked conditions still apply");

            dialog.Open(view);
            ExpectEqual("Date: Thu 2 Feb 1950", dialog.ChosenDateText(), "the chosen date starts at tomorrow");
            dialog.StepDate(0, 1, 0);
            dialog.StepDate(0, 0, 1);
            dialog.StepDate(-1, 0, 0);
            ExpectEqual(AdvanceTarget.ChosenDate, dialog.Target, "changing the date chooses the date target");
            ExpectEqual("Date: Thu 1 Mar 1951", dialog.ChosenDateText(), "month, year and day steps move the date");
            dialog.Submit(view, commands);
            ulong expected = view.Cal.SecondsOf(1951, 3, 1, (int)morning).Value;
            ExpectEqual(expected, commands.Advances[4].Target, "a chosen date is that morning on the clock's calendar");
            ExpectEqual(new ResortDate(1951, 3, 1, (int)(morning / 60)).Day, view.Cal.DateOf(expected).Day, "and converts back");
            dialog.Open(view);
            ExpectEqual("Date: Thu 1 Mar 1951", dialog.ChosenDateText(), "a chosen date still ahead stays chosen on reopen");

            dialog.Select(AdvanceTarget.NextMorning);
            dialog.Open(view);
            ExpectEqual("Date: Thu 2 Feb 1950", dialog.ChosenDateText(), "with another target the date starts at tomorrow again");
            dialog.StepDate(0, 1, 0);
            dialog.StepDate(31, 0, 0);
            ExpectEqual("Date: Sun 2 Apr 1950", dialog.ChosenDateText(), "a month step from 2 Feb, then 31 days on");
            dialog.Select(AdvanceTarget.NextMorning);
            dialog.Open(view);
            dialog.StepDate(0, 0, -1);
            Expect(!dialog.Submit(view, commands), "a past date sends nothing");
            ExpectEqual(5, commands.Advances.Count, "still five commands");
            ExpectEqual("Cannot advance: Wed 2 Feb 1949 is not in the future", dialog.StatusText(view), "and says why");
            Expect(dialog.IsOpen, "the dialog stays open to fix it");

            // Steps never leave year 1: the date stays usable from the earliest calendar.
            var earliest = new ClockOnly { Cal = new ResortCalendar(1, 1, 1, (int)morning) };
            var first = new AdvanceDialog();
            first.Open(earliest);
            first.StepDate(-1, 0, 0);
            first.StepDate(-1, 0, 0);
            ExpectEqual("Date: Mon 1 Jan 1", first.ChosenDateText(), "a day step before 1 January 1 is refused");
            first.StepDate(1, 0, 0);
            ExpectEqual("Date: Tue 2 Jan 1", first.ChosenDateText(), "and the date steps on afterwards");

            view.ClockAvailable = false;
            dialog.Select(AdvanceTarget.NextMorning);
            Expect(!dialog.Submit(view, commands), "no clock, no advance");
            ExpectEqual("Cannot advance: the clock is unavailable", dialog.StatusText(view), "said in words");
        }

        // The native lift view (#1743): the HUD's statuses and causes come from the
        // published state and cause, and a value the simulation does not produce is
        // said to be unavailable, never shown as 0.
        private static void LiftOperationIsInWordsAndMissingValuesAreSaid()
        {
            ExpectEqual(LiftStatus.Running, LiftCauses.Status(LiftOperation.Closing, LiftCause.AfterHours), "a lift serving its last queue runs");
            ExpectEqual(LiftStatus.Stopped, LiftCauses.Status(LiftOperation.TestRun, LiftCause.TestRun), "a test run carries no public riders");
            ExpectEqual(LiftStatus.Stopped, LiftCauses.Status(LiftOperation.Stopped, LiftCause.NoOperators), "no operators stops it");
            ExpectEqual(LiftStatus.Closed, LiftCauses.Status(LiftOperation.Stopped, LiftCause.AfterHours), "after hours it is closed");
            ExpectEqual("No lifts built yet", HudFormat.LiftOperations(new List<ILiftView>()), "an empty lift list is a fact, not unavailable");

            var resort = new PlaceholderResort(() => 0);
            ILiftView chair = resort.FindLift(PlaceholderResort.ChairId);
            var (operations, notices) = HudFormat.ServiceAvailability(new ClockOnly { Lifts = new[] { chair } });
            Expect(!operations.Contains("Notifications"), "notification status cannot overflow a lift report");
            ExpectEqual("Notifications unavailable", notices, "the notice stays visible in its own row");
            Expect(HudFormat.LiftDetail(chair).Contains("Staff 5"), "the placeholder's staff still show");
            Expect(!HudFormat.LiftDetail(chair).Contains("Running cost today"), "a running cost the view does not hold is left out");
        }

        private sealed class Queue : ILiftQueueView
        {
            public ulong LineId => 7;
            public int Beginners => 1;
            public int Intermediates => 1;
            public int Experts => 1;
            public int OnTheirWay => 45;
            public string QueueCause { get; set; }
            public string QueueRemedy { get; set; }
        }

        private static void AQueueIsExplainedWithSharesThatAddUp()
        {
            ExpectEqual("34,33,33", string.Join(",", LiftQueueCard.Percentages(1, 1, 1)), "three equal shares add up to 100");
            ExpectEqual("62,28,10", string.Join(",", LiftQueueCard.Percentages(74, 34, 12)), "shares of a real queue");
            ExpectEqual("0,0,0", string.Join(",", LiftQueueCard.Percentages(0, 0, 0)), "an empty queue has no shares");
            ExpectEqual("0,100,0", string.Join(",", LiftQueueCard.Percentages(0, 9, 0)), "one skill is all of it");
            var lines = LiftQueueCard.Explanation(new Queue
            {
                QueueCause = "At its limit of 600 an hour: 75 joined in the last 5 min, 50 boarded.",
                QueueRemedy = "A second lift here, a type that carries more, or a run to another lift."
            });
            ExpectEqual("At its limit of 600 an hour: 75 joined in the last 5 min, 50 boarded. Helps: A second lift here, a type that carries more, or a run to another lift.",
                        string.Join(" ", lines), "the cause, then what helps, nothing dropped");
            foreach (string line in lines)
                Expect(line.Length <= 60, $"a line fits the card: '{line}'");
            ExpectEqual(1, LiftQueueCard.Explanation(new Queue { QueueCause = "Nobody is waiting.", QueueRemedy = "" }).Count, "nothing to fix, nothing offered");
        }

        private static void TheLegendsNotesTakeTheRoomThePanelLeaves()
        {
            ExpectEqual(KestrelBuildDock.NoteLines, KestrelBuildDock.NoteRoom(7, 0, 720), "no panel above: the full notes");
            int room = KestrelBuildDock.NoteRoom(7, 440, 720);
            Expect(room >= 1 && room < KestrelBuildDock.NoteLines, $"a long lift panel leaves fewer note lines: {room}");
            float legend = 30 + 7 * 18 + 6 + room * KestrelChrome.SmallType * 1.25f + 10;
            Expect(440 + KestrelStyle.PanelGap + legend + 11 <= 720, "the legend ends below the panel");
            ExpectEqual(4, KestrelBuildDock.PagesFor(13, 4), "the pages follow the room");
            // The clock's state beside the speed track: a stop reason moves the track, a speed does not.
            float body = KestrelChrome.BodyType;
            ExpectEqual(0f, KestrelHud.SpeedShift(KestrelChrome.EstimateWidth("Speed 2", body)), "a running speed fits beside the track");
            float reason = KestrelChrome.EstimateWidth("Stopped: ski season opened", body);
            Expect(19 + reason <= 66 + KestrelHud.SpeedShift(reason), "a stop reason ends before the track");
            ExpectEqual("e", string.Join(",", KestrelBuildDock.NotesPage(new List<string> { "a", "b", "c", "d", "e" }, 1, 4)), "the last page holds the rest");
        }

        private static void AdvanceStopConditionsAndRefusalsAreInWords()
        {
            var view = new ClockOnly();
            var dialog = new AdvanceDialog();
            dialog.Open(view);
            ExpectEqual("[x] Resort alert", dialog.StopButtonText(ClockEvent.Alert), "a ticked condition says so in text");
            ExpectEqual("[ ] New day", dialog.StopButtonText(ClockEvent.Day), "an unticked one too");
            dialog.Toggle(ClockEvent.Day);
            ExpectEqual("[x] New day", dialog.StopButtonText(ClockEvent.Day), "ticking is a command-free UI change");
            dialog.Close();
            dialog.Open(view);
            ExpectEqual("[x] New day", dialog.StopButtonText(ClockEvent.Day), "reopening keeps the player's stop conditions");
            ExpectEqual("> Next morning", dialog.TargetButtonText(AdvanceTarget.NextMorning), "the chosen target is marked in text");
            ExpectEqual("  In a week", dialog.TargetButtonText(AdvanceTarget.NextWeek), "the others are not");
            ExpectEqual("Next morning, 3 stop conditions", dialog.StatusText(view), "the status line summarises the plan");
            var names = new HashSet<string>();
            for (var c = ClockEvent.Year; c < ClockEvent.Count; ++c)
            {
                names.Add(ClockEvents.StopLabel(c));
                Expect(ClockEvents.Cause((uint)c) != "clock event", $"{c} has a cause in words");
            }
            ExpectEqual((int)ClockEvent.Count, names.Count, "every event class has its own label");

            view.Refusal = "the target, simulated second 0, is not in the future: the clock is at 60";
            dialog.Open(view);
            ExpectEqual("Advance refused: the target, simulated second 0, is not in the future: the clock is at 60",
                        dialog.StatusText(view), "the clock's refusal is shown with its reason");
            dialog.Select(AdvanceTarget.NextWeek);
            ExpectEqual("In a week, 3 stop conditions", dialog.StatusText(view), "once the player changes the plan, the old refusal is history");
            ExpectEqual("Advance refused: the target, simulated second 0, is not in the future: the clock is at 60",
                        HudFormat.CommandRefusals(view), "and in the feed after the dialog closed");
        }
    }
}
