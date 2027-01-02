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
        // The advance dialog, as a player drives it: open, choose a target, set the
        // stop conditions to AdvanceStopBits (ClockEvent bits), Go.
        public bool AdvanceGo;
        public int AdvanceTargetChoice = -1;
        public int AdvanceStopBits;
        // Days after tomorrow, for a chosen date.
        public int AdvanceDays;
        // Send the HUD a raw advance to the clock's current second, which the clock refuses.
        public bool AdvanceToNow;
        // Show "Parked Widget" with a new WidgetVisibility, as a script instance
        // created by a load sees a widget that was hidden when the game was saved.
        public bool ShowParkedWidget;
        private readonly AdvanceDialog m_Dialog = new AdvanceDialog();
        private NativeResort m_Resort;

        // Named as in the scene, or after its class in a test's own scene.
        private KestrelHud Hud() => (FindEntityByName("Kestrel HUD") ?? FindEntityByName("Kestrel.UI.KestrelHud"))?.As<KestrelHud>();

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
                if (SendToHud && Hud()?.View is IResortCommands hudCommands)
                    hudCommands.RequestSpeed((SimSpeed)Request);
                Request = -1;
            }
            if (AdvanceGo)
            {
                m_Dialog.Open(m_Resort);
                if (AdvanceTargetChoice >= 0)
                    m_Dialog.Select((AdvanceTarget)AdvanceTargetChoice);
                for (int days = 0; days < AdvanceDays; ++days)
                    m_Dialog.StepDate(1, 0, 0);
                for (var c = ClockEvent.Year; c < ClockEvent.Count; ++c)
                    if (m_Dialog.IsStopTicked(c) != ((AdvanceStopBits & (int)ClockEvents.Bit(c)) != 0))
                        m_Dialog.Toggle(c);
                if (m_Dialog.StopsAtFloor)
                    m_Dialog.Tick(AdvanceStop.MoneyFloor);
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
                if (Hud()?.View is IResortCommands hud)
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

        // What the way to the first open run is decided by, read as the HUD reads it: one refresh, no build mode.
        public static void CheckRuns(uint opened, uint snow, uint best)
        {
            var resort = new NativeResort();
            resort.Refresh();
            if (resort.BestRun != (FirstRun)best)
                throw new InvalidOperationException($"The HUD takes the best run for {resort.BestRun}, expected {(FirstRun)best}.");
            if (resort.Runs != (opened != 0, snow != 0))
                throw new InvalidOperationException($"The HUD reads {resort.Runs}, expected {(opened != 0, snow != 0)}.");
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
            Expect(InternalCalls.Construction_GetBase(out Vector2 center, out Vector2 stop) && ValleyWalk.NoGuests(center.X, center.Y).Length == 0, "guests walk from the coach to the playable base");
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
                Expect(!panel.Summary.Contains("Ctrl+") && !panel.Detail.Contains("Ctrl+"), "keys stand on the buttons' tooltips, not in the text (#2288)");
                var expanded = KestrelHud.RoutePanel(resort, row, isLift, true);
                foreach (string line in panel.Summary.Split('\n'))
                    Expect(expanded.Summary.Contains(line), $"expanding keeps the route controls and connection: {line}");
                if (isLift)
                {
                    Expect(expanded.Subtitle.Contains("Build cost"), "expanded tow cost");
                    if (fixtureStaffing != 0)
                        Expect(expanded.Detail.Contains("Test coverage, no wages"), "explicit lab coverage");
                    else
                        Expect(expanded.Detail.Contains("An operator earns "), "paid operators");
                    Expect(expanded.Summary.Contains(" waiting, "), "operating line details");
                    Expect(expanded.Detail.Split('\n').Length <= 7, "staff panel fits above dock");
                }
                else
                {
                    Expect(KestrelHud.LineFor(resort, row.Id) == null, "another record cannot select the tow");
                    Expect(expanded.Detail.Contains("Until it opens for the first time"), "piste keeps construction details");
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
            AMessageIsOneLineWithItsSignAndItsDay();
            TheFeedTakesOnlyEvents();
            HungryAndColdGuestsAreToldOnceADayEach();
            WhatIsBuiltAndServesNobodySaysWhatIsMissing();
            TheResortsPanelSaysWhatIsCounted();
            TheForecastIsARoughRange();
            EveryTooltipNamesItsKeys();
            ALiftUnderThePointerIsNamedWithItsQueueOrItsCause();
            SlowerAndFasterLeaveAStoppedClockAlone();
            ATurnedHouseIsPickedWhereItStands();
            AHeldKeyRepeatsOnlyAfterAPressOfItsOwn();
            TheRevisionMovesOnlyWhenTheViewChanges();
            RevenueIsARunningTotalAndSnowIsKept();
            BuildingsMirrorTheBuildToolsAndFillThePanel();
            RevenueDoesNotDependOnFrameSizeOrSpeed();
            ExtremeValuesStillFormat();
            MissingFundsAreUnavailableNeverZero();
            BuildingStatusIsInWordsFromTheLifecycle();
            AdvanceTargetsBecomeOneCommandOnTheClocksCalendar();
            TheOpeningDayAndTheFirstRunAreReachedInTheMorning();
            TheGoalsSayWhatToReachAndCountIt();
            AdvanceStopConditionsAndRefusalsAreInWords();
            EveryAdvanceSaysWhereItLeads();
            AnAdvanceWatchesTheMoneyAndNewTroubleEveryEvening();
            TheSeasonsPageSaysHowItWentAndWhatTheSummerCosts();
            FromTheSeasonsPageToTheAutumnOrTheFirstSnow();
            LiftOperationIsInWordsAndMissingValuesAreSaid();
            TestProgressComesFromTheRunsDuration();
            AQueueIsExplainedWithSharesThatAddUp();
            EveryPartOfAFormIsCutAndReads();
            TheLegendsNotesTakeTheRoomThePanelLeaves();
            AClickMeansTheRowThatWasPressed();
            ThePatrolSaysWhatIsMostUrgent();
            TheProblemListIsTheModulesRows();
            ThePanelAndThePointerSayTheListsSentence();
            OnlyANewProblemIsNews();
            ARunWithoutSnowSaysWhatItNeedsAndWhenItUsuallyOpens();
            TheGripsOfAPistesHoursStayInOrder();
            ThemeChecks.Run();
            if (s_Failures.Length > 0)
                throw new InvalidOperationException("KestrelHud seam checks failed:\n" + s_Failures);
        }

        private static void ARunWithoutSnowSaysWhatItNeedsAndWhenItUsuallyOpens()
        {
            var row = new PlacedThing { Id = 7, Name = "Larch Meadow" };
            var bare = new ResortProblem(ProblemLevel.Warning, "Larch Meadow lacks snow", "It has 6 of 20 cm of packed snow where it is thinnest.", "Snow guns beside it, once it is cold enough.", -1, 7, 0,
                                         ProblemList.NoSnow, new[] { 7UL }, "", "It usually opens around New Year.");
            PisteStatus waits = PisteStatus.Of(row, new[] { bare }, 0, null);
            Expect(waits.WaitsForSnow && waits.Head == "Waits for snow", $"it says what it waits for: '{waits.Head}'");
            ExpectEqual("Usually opens around New Year", waits.Why, "and until when");
            ExpectEqual(bare.Helps, waits.Helps, "and what is faster");

            PisteStatus open = PisteStatus.Of(row, null, 38, null);
            Expect(open.Sign == PisteSign.Open && open.Head == "Open" && open.Why == "38 guests are skiing here", $"an open one says who is there: '{open.Why}'");
            ExpectEqual("Nobody is skiing here now", PisteStatus.Of(row, null, 0, null).Why, "or that nobody is");
            ExpectEqual("1 guest is skiing here", PisteStatus.Of(row, null, 1, null).Why, "one is not many");

            var held = new ResortProblem(ProblemLevel.Note, "Larch Meadow waits for the patrol", "It waits until the patrol has checked it.", "Let it be checked first, or hire another patroller.", -1, 7, 0, ProblemList.SweepPending, new[] { 7UL });
            PisteStatus patrol = PisteStatus.Of(row, new[] { held }, 0, null);
            Expect(patrol.Sign == PisteSign.Waits && patrol.Topic == MessageTopic.Patrol && patrol.Why == held.Why && patrol.Helps == held.Helps, "it waits for the patrol, with the module's words");
            ExpectEqual("It is being checked and opens at 08:12", PisteStatus.Of(row, new[] { held }, 0, "08:12").Why, "and then until when");

            var stuck = new ResortProblem(ProblemLevel.Serious, "Larch Meadow has a hurt skier", "Somebody is hurt.", "Hire a patroller.", -1, 7, 0, ProblemList.SkierHurt, new[] { 7UL });
            PisteStatus trouble = PisteStatus.Of(row, new[] { stuck }, 12, null);
            Expect(trouble.Sign == PisteSign.Trouble && trouble.Level == ProblemLevel.Serious && trouble.Head == "Open" && trouble.Why == stuck.Why, "open, and something is wrong with it");

            PisteStatus both = PisteStatus.Of(row, new[] { bare, stuck }, 0, null); // as Problems::About gives them
            Expect(both.WaitsForSnow && both.Level == ProblemLevel.Serious && both.Why == "Somebody is hurt. Usually opens around New Year" && both.Helps == "Hire a patroller.", $"something serious beside the snow keeps the red sign and is said: '{both.Why}'");
            Expect(waits.Level == ProblemLevel.Warning, "for want of snow alone it is a warning");
            var way = new ResortProblem(ProblemLevel.Expected, "Larch Meadow cannot be reached before the patrol's sweep", "A piste on the way waits for the patrol's sweep.", "", -1, 7, 0, ProblemList.WayHeld, new[] { 7UL });
            PisteStatus behind = PisteStatus.Of(row, new[] { way }, 0, null);
            Expect(behind.Sign == PisteSign.Waits && behind.Topic == MessageTopic.Patrol && behind.Why == way.Why, "nobody can get to it yet, so it is not called open");
            var early = new ResortProblem(ProblemLevel.Note, "Larch Meadow opened without a check", "It opened without a check.", "", -1, 7, 0, ProblemList.Unswept, new[] { 7UL });
            Expect(PisteStatus.Of(row, new[] { early, way }, 0, null).Sign == PisteSign.Waits, "nor when something smaller stands before it in the list");
            Expect(PisteStatus.Of(row, new[] { way, stuck }, 0, null).Sign == PisteSign.Trouble, "but a hurt skier comes first");

            // Its hours (#2294), in the module's words.
            ResortProblem Hours(string why) => new ResortProblem(ProblemLevel.Expected, "Larch Meadow is closed at this hour", why, "", -1, 7, 0, ProblemList.OutsideHours, new[] { 7UL });
            PisteStatus later = PisteStatus.Of(row, new[] { Hours("Opens at 08:30."), held }, 0, null);
            Expect(later.Sign == PisteSign.Closed && later.Head == "Opens at 08:30" && later.Why == "Nobody is skiing here now", $"it says when it opens: '{later.Head}', '{later.Why}'");
            PisteStatus over = PisteStatus.Of(row, new[] { Hours("Closed for today.") }, 2, null);
            Expect(over.Head == "Closed for today" && over.Why == "2 guests are still on the way down", $"or that it is over, and who is still on it: '{over.Head}', '{over.Why}'");
            Expect(PisteStatus.Of(row, new[] { Hours("Closed for today."), stuck }, 1, null).Sign == PisteSign.Trouble, "a hurt skier comes before its hours too");
            var tooLong = new ResortProblem(ProblemLevel.Note, "Larch Meadow is open too long", "The lifts stop at 16:30 already.", "Drag the grips of its opening hours closer together.", -1, 7, 0, ProblemList.HoursTooLong, new[] { 7UL });
            PisteStatus late = PisteStatus.Of(row, new[] { tooLong }, 1, null);
            Expect(late.Head == "Open" && late.Why == "1 guest is skiing here" && late.Helps.Length == 0, $"what is odd about its hours stands under their bar only: '{late.Why}'");
            var shutWay = new ResortProblem(ProblemLevel.Expected, "Larch Meadow cannot be reached at this hour", "A piste on the way is closed at this hour.", "", -1, 7, 0, ProblemList.WayOutsideHours, new[] { 7UL });
            PisteStatus cutOff = PisteStatus.Of(row, new[] { shutWay }, 0, null);
            Expect(cutOff.Sign == PisteSign.Waits && cutOff.Head == "Out of reach now" && cutOff.Why == shutWay.Why, $"nobody can get to it at this hour: '{cutOff.Head}'");

            row.Lifecycle = BuildingLifecycle.Closed;
            var never = new ResortProblem(ProblemLevel.Note, "Larch Meadow is not open", "It is not open.", "Open it: a piste needs no test.", -1, 7, 0, ProblemList.NotOpen, new[] { 7UL });
            var again = new ResortProblem(ProblemLevel.Expected, "Larch Meadow is not open", "It is not open.", "Open it: a piste needs no test.", -1, 7, 0, ProblemList.NotOpen, new[] { 7UL });
            ExpectEqual("Not open yet", PisteStatus.Of(row, new[] { never }, 0, null).Head, "one never opened");
            ExpectEqual("You closed it", PisteStatus.Of(row, new[] { bare, again }, 0, null).Why, "and one the player closed, whatever its snow");

            // No internal words, and no keys, in what a piste says (the owner, 2026-12-25).
            var service = new PisteService { Grooming = PisteService.Order.Normal, Cost = 3_800 };
            ExpectEqual("Groomed last night for 38", service.Note(true), "what the night shift cost");
            service.Grooming = PisteService.Order.Natural;
            ExpectEqual("The snow stays as it falls and as guests leave it", service.Note(false), "switched off");
            var surface = new PisteSurface(new[] { 68, 17, 15, 0, 0 }, 3, true);
            Expect(surface.IsMeasured && surface.Percent[0] == 68 && surface.Percent[2] == 15, "shares of its snow");
            Expect(!new PisteSurface(new int[5], 0, false).IsMeasured, "nothing measured yet");
            var shape = new PisteShape { Top = 1625, Bottom = 1543, Narrowest = 12, Widest = 24, Steepest = 23.4f, Measured = "Blue" };
            Expect(shape.Drop == "82 m" && shape.Width == "12 to 24 m" && shape.Rated == "Measured as blue: the steepest part is 23 %.", $"its facts: {shape.Drop}, {shape.Width}, {shape.Rated}");
            shape.Narrowest = 23.8f;
            ExpectEqual("24 m", shape.Width, "one width is one number");
        }

        // The bar of a piste's opening hours (#2294): what its grips may do and what stands under it.
        private static void TheGripsOfAPistesHoursStayInOrder()
        {
            var day = new PisteHours { Opens = 510, Closes = 990, OpensWithLifts = true, ClosesWithLifts = true, LiftsOpen = 510, LiftsClose = 990, LightFrom = 420, LightUntil = 1010, Hint = "" };
            ExpectEqual("It follows the lifts, which run 08:30 to 16:30. It gets dark at 16:50.", day.Note, "one nobody has set");
            Expect(day.ScaleFrom == 480 && day.ScaleUntil == 1080, $"8 to 18: {day.ScaleFrom}, {day.ScaleUntil}");
            PisteHours early = day.Moved(true, 967);
            Expect(early.Closes == 960 && !early.ClosesWithLifts && early.OpensWithLifts && early.Opens == 510, $"in steps of a quarter of an hour: {early.Closes}");
            ExpectEqual("Lifts run 08:30 to 16:30. It gets dark at 16:50.", early.Note, "one with hours of its own");
            Expect(early.Moved(true, 988).ClosesWithLifts, "back at the lifts' hour it follows them again");
            Expect(day.Moved(false, 2_000).Opens == 975 && day.Moved(true, -50).Closes == 525, "the grips do not pass each other");
            Expect(day.Moved(false, -50).Opens == 0 && day.Moved(true, 2_000).Closes == 1_440, "nor leave the day");
            PisteHours night = day.Moved(true, 1_205);
            Expect(night.Closes == 1_200 && night.ScaleUntil == 1_200, $"the bar grows with it: {night.ScaleUntil}");
            night.Hint = "The lifts stop at 16:30 already. It gets dark at 16:50.";
            ExpectEqual("Lifts run 08:30 to 16:30.", night.NoteOverHint, "when it gets dark is said once");
            day.LightUntil = day.LightFrom = 0;
            ExpectEqual("It follows the lifts, which run 08:30 to 16:30.", day.Note, "without a sun to go by");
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

        // The ski patrol (#1857): the sweeps before the day's average, a
        // piste's sweep with its time, and the keys' next crew.
        private static void ThePatrolSaysWhatIsMostUrgent()
        {
            var watch = new PatrolView.Watch { Automatic = true, Hired = 3, OnDuty = 3, RunsHeld = 2, Reached = 4, AverageSeconds = 400 };
            ExpectEqual("Patrol 3 on duty   |   2 pistes wait to be checked", PatrolView.Line(watch), "morning");
            watch.RunsHeld = 0;
            ExpectEqual("Patrol 3 on duty   |   Help took 7 min on average today", PatrolView.Line(watch), "a quiet day");
            ExpectEqual("No ski patrol hired", PatrolView.Line(new PatrolView.Watch()), "nobody hired");

            Expect(PatrolView.Idle(new PatrolView.Watch { Automatic = true }) && !PatrolView.Idle(new PatrolView.Watch()), "a new resort's patrol has nothing to say");

            var calendar = new ResortCalendar(1950, 1, 1, 8 * 3600 + 30 * 60);
            var run = new PatrolView.RunState { State = PatrolView.Sweep.Sweeping, At = 8 * 3600 + 12 * 60, Held = true, CoverSeconds = 200 };
            ExpectEqual("Being checked, opens at 08:12, help in 3 min", PatrolView.Details(run, calendar), "a held piste says when it opens");
            run.State = PatrolView.Sweep.Swept;
            ExpectEqual("Checked at 08:12, help in 3 min", PatrolView.Details(run, calendar), "a checked one says when it was");
            run.State = PatrolView.Sweep.Pending;
            run.CoverSeconds = uint.MaxValue;
            ExpectEqual("Not checked yet, nobody on duty", PatrolView.Details(run, calendar), "one nobody can check says so");
            run.Order = PatrolView.Order.Waived;
            Expect(PatrolView.Details(run, calendar).StartsWith("It opens without a check"), "and one that does not wait");
            ExpectEqual("3 hired, 3 on duty, as many as needed", PatrolView.CrewWords(watch), "the crew, hired by itself");
            Expect(PatrolView.NextCrew(watch, CrewStep.More, out bool automatic, out uint crew) && !automatic && crew == 4, "one more than are hired now");
            Expect(PatrolView.NextCrew(watch, CrewStep.Fewer, out automatic, out crew) && !automatic && crew == 2, "one fewer");
            Expect(!PatrolView.NextCrew(watch, CrewStep.Automatic, out _, out _), "already automatic: nothing to send");
            Expect(!PatrolView.NextCrew(new PatrolView.Watch(), CrewStep.Fewer, out _, out _), "nobody left to take away");
            Expect(PatrolView.HasRoom(watch) && PatrolView.HasRoom(new PatrolView.Watch { Patrollers = 255 }) && !PatrolView.HasRoom(new PatrolView.Watch { Patrollers = 256 }),
                   "one more can be hired up to the most");
        }

        // The list of problems (#2177): the module's rows as they come, words and order untouched.
        private static void TheProblemListIsTheModulesRows()
        {
            const string rows = "3\t5\t301\t12 14\t2\tLift #12 and Lift #14 do not run\tIt has no operator.\tHire more operators in its details, or as many as needed.\t\t\n" +
                                "2\t15\t0\t7\t0\tA\\tB \\\\ C lacks snow\tIt has 0 of 30 cm of packed snow where it is thinnest.\t\tIt usually opens in about 20 days.\t\n" +
                                "2\t24\t0\t\t120\t330 guests go home hungry\tThey had nowhere to eat.\tBuild a hut or restaurant where they pass.\t\tGuests go home hungry.";
            List<ResortProblem> problems = ProblemList.Parse(rows, line => line == 301 ? 4 : -1);
            ExpectEqual(3, problems.Count, "one problem a row");
            ExpectEqual("Lift #12 and Lift #14 do not run", problems[0].What, "what does not work");
            ExpectEqual("It has no operator.", problems[0].Why, "why, in the module's words");
            Expect(problems[0].Level == ProblemLevel.Serious && problems[0].Lift == 4 && problems[0].Building == 12 && problems[0].HasPlace, "Show goes to the first of them");
            ExpectEqual("A\tB \\ C lacks snow", problems[1].What, "a piste's name can hold anything");
            Expect(problems[1].Advice == "It usually opens in about 20 days." && problems[0].Advice.StartsWith("Helps: Hire"), "an outlook is not called help");
            Expect(problems[1].Lift == -1 && problems[1].Building == 7, "a piste has no lift");
            Expect(!problems[2].HasPlace && problems[2].Things.Length == 0, "the guests' trouble has no place");
            Expect(problems[2].DailyEvent == "Guests go home hungry." && problems[0].DailyEvent.Length == 0, "what the feed says once a day");
            ExpectEqual("It has no operator.", ProblemList.WhyOf(problems, 14), "the Built tab names every one of them");
            var closedToday = new ClockOnly { Wrong = Array.Empty<ResortProblem>() };
            closedToday.Placed.Add(new PlacedThing { Id = 42, Name = "Ticket office", Closures = BuildingClosures.Daily });
            closedToday.Says[42] = new[] { new ResortProblem(ProblemLevel.Expected, "Ticket office is closed for now", "Closed for the day.", "") };
            ExpectEqual("Closed for the day.", BuildMenuModel.Built(new[] { PlacedTicketOfficeFixture() }, closedToday)[0].Reason, "one closed for the day says so in the Built tab, though it is no problem");
            Expect(ProblemList.WhyOf(problems, 15) == null && ProblemList.WhyOf(null, 14) == null, "and nothing about a thing that works");
            ExpectEqual(0, ProblemList.Parse("", line => -1).Count, "nothing is wrong");
            ExpectEqual(0, ProblemList.Collect(new ClockOnly()).Count, "a view that knows of no problems has none");
            foreach (ProblemLevel level in new[] { ProblemLevel.Note, ProblemLevel.Warning, ProblemLevel.Serious })
                Expect(ProblemList.LevelName(level).Length > 0, $"{level} has a word, not only a colour");
        }

        private static void ThePanelAndThePointerSayTheListsSentence()
        {
            var noOperator = new ResortProblem(ProblemLevel.Serious, "Lift #1 does not run", "It has no operator.", "Hire more operators in its details, or as many as needed.", 1, 1, 0, 5, new[] { 1UL });
            var queue = new ResortProblem(ProblemLevel.Warning, "Lift #1: 90 waiting, 25 min", "At its limit.", "A second lift here.", 1, 1, 416, 7, new[] { 1UL });
            var closed = new ResortProblem(ProblemLevel.Note, "Lift #1 is not open", "It is not open.", "Test it: it opens when the test is done.", 1, 1, 0, 0, new[] { 1UL });
            var resort = new PlaceholderResort(() => 0, () => new List<BuildingRecord> { PlacedTicketOfficeFixture() });
            resort.Advance(0);
            IBuildingView row = resort.FindBuilding(42);
            string[] stopped = InfoPanel.ForRoute(row, true, new[] { noOperator }, 0, 1_000, null).Summary.Split('\n');
            ExpectEqual(noOperator.Why, stopped[1], "the panel's second line says why");
            ExpectEqual("Helps: " + noOperator.Helps, stopped[2], "then what helps");
            ExpectEqual(3, stopped.Length, "and nothing after that");
            ExpectEqual("Open, but stopped", InfoPanel.ForRoute(new PlacedThing { Id = 1, Name = "Lift #1" }, true, new[] { noOperator }, 0, 0, null).Summary.Split('\n')[0], "an open lift that stands still says so");
            ExpectEqual("Open", InfoPanel.ForRoute(new PlacedThing { Id = 1, Name = "Lift #1" }, true, new[] { queue }, 0, 0, null).Badge.Label, "one with a queue runs");
            var closing = new ResortProblem(ProblemLevel.Expected, "Lift #1 does not run", "Closing: it serves this queue, then stops.", "", 1, 1, 0, 6, new[] { 1UL });
            ExpectEqual("Open", InfoPanel.ForRoute(new PlacedThing { Id = 1, Name = "Lift #1" }, true, new[] { closing }, 0, 0, null).Badge.Label, "one that serves its last queue, or stands for the night, is not stopped");
            ExpectEqual("Lift #1   Stopped", HudFormat.ThingHead(new PlacedThing { Id = 1, Name = "Lift #1" }, new[] { noOperator }, false, true), "and the pointer says so of one without a line");
            var afterHours = new ResortProblem(ProblemLevel.Expected, "Ski school does not run", "Lessons start when the lifts open.", "", -1, 9, 0, 6, new[] { 9UL });
            ExpectEqual("Ski school   Open", HudFormat.ThingHead(new PlacedThing { Id = 9, Name = "Ski school" }, new[] { afterHours }, false), "a building does not stand still");
            var bareRun = new ResortProblem(ProblemLevel.Warning, "Larch Meadow lacks snow", "It has 0 of 20 cm.", "", -1, 7, 0, 15, new[] { 7UL }, "", "It usually opens in about 20 days.");
            ExpectEqual("Closed\nIt has 0 of 20 cm.\nIt usually opens in about 20 days.\nMore", ProblemList.PanelSummary("Closed", new[] { bareRun }, "More"), "what comes by itself is not called help");
            Expect(InfoPanel.ForRoute(row, true, new[] { queue }, 0, 1_000, null).Summary.Contains("Guests can ride it"), "a queue is told by its own card");
            Expect(InfoPanel.ForRoute(row, true, null, 0, 1_000, null).Summary.Contains("Guests can ride it"), "a lift without a problem runs");
            const string slower = "Slower in gusts of 55 km/h across the line.";
            Expect(InfoPanel.ForRoute(row, true, null, 0, 1_000, null, slower).Summary.Contains(slower), "one the wind slows says so, in the small panel too");
            var good = new StatusBadge(">", "Open", BadgeTone.Good);
            ExpectEqual(BadgeTone.Alert, ProblemList.PanelBadge(good, new[] { queue, noOperator }).Tone, "an open lift that does not run is not shown as well");
            ExpectEqual("Open", ProblemList.PanelBadge(good, new[] { noOperator }).Label, "and it is still open");
            ExpectEqual(BadgeTone.Good, ProblemList.PanelBadge(good, new[] { queue }).Tone, "a queue has a card of its own");
            ExpectEqual(BadgeTone.Caution, ProblemList.PanelBadge(new StatusBadge("~", "Test run", BadgeTone.Caution), new[] { noOperator }).Tone, "what is not open keeps its own badge");
            string shut = ProblemList.PanelSummary("Closed\nIt is not open.", new[] { closed }, "Test 10 before opening");
            ExpectEqual("Closed\nIt is not open.\nTest 10 before opening", shut, "nothing is said twice, and the buttons say what to do");
            ExpectEqual("Lift #1\nIt has no operator.", ProblemList.Hover("Lift #1", new[] { noOperator, queue }), "the pointer names the thing and says why");
            Expect(ProblemList.Hover("Lift #1", new ResortProblem[0]) == null, "nothing to say about a lift that works");
            ExpectEqual("Ticket office   " + InfoPanel.BuildingBadge(row.Lifecycle, row.Closures).Label, HudFormat.ThingHead(row, null, false), "a piste or building gives its state after its name, as a lift does");
            ExpectEqual("Ticket office   Closed for now", HudFormat.ThingHead(row, null, true), "one the snow keeps shut is not called open");
            var held = new ResortProblem(ProblemLevel.Note, "Larch Meadow waits for the patrol", "It waits until the patrol has checked it.", "Let it be checked first, or hire another patroller.", -1, 7, 0, 12, new[] { 7UL });
            Expect(ProblemList.IsHeld(new[] { held }) && !ProblemList.IsHeld(new[] { noOperator }) && !ProblemList.IsHeld(null), "guests are kept off a piste that waits for its sweep");
            var meadow = new PlacedThing { Id = 7, Name = "Larch Meadow" };
            ExpectEqual("Larch Meadow   Closed for now", HudFormat.ThingHead(meadow, new[] { held }, false), "so the pointer does not call it open");
            ExpectEqual("Closed for now", InfoPanel.ForRoute(meadow, false, new[] { held }, 0, 0, null).Badge.Label, "nor does its panel");
            ExpectEqual("Larch Meadow   Open", HudFormat.ThingHead(meadow, null, false), "one that works is open");
            string[] telemetry = InfoPanel.ForRoute(meadow, true, new[] { noOperator }, 0, 0, resort.Lifts[0]).Summary.Split('\n');
            Expect(telemetry[telemetry.Length - 1].Contains(" waiting, "), "a lift's queue is the last line");
            // Red is for what does not work at all: the sign over the list has the colour of its worst row.
            var bare = new ResortProblem(ProblemLevel.Warning, "Larch Meadow lacks snow", "It has 0 of 20 cm.", "Wait until it snows.", -1, 7, 0, 15, new[] { 7UL });
            ExpectEqual(BadgeTone.Neutral, ProblemList.ToneOf(ProblemList.WorstOf(null)), "nothing is wrong");
            ExpectEqual(BadgeTone.Neutral, ProblemList.ToneOf(ProblemList.WorstOf(new[] { closed })), "a note is no alarm");
            ExpectEqual(BadgeTone.Caution, ProblemList.ToneOf(ProblemList.WorstOf(new[] { bare, closed })), "a warning is not red");
            ExpectEqual(BadgeTone.Alert, ProblemList.ToneOf(ProblemList.WorstOf(new[] { noOperator, bare })), "something serious is");
            var warned = new RailState(false, false, false, false, false, MapOverlay.None, 2, ProblemLevel.Warning);
            Expect(!warned.Equals(new RailState(false, false, false, false, false, MapOverlay.None, 2, ProblemLevel.Serious)), "the sign is painted again when the worst changes and the number does not");
            // A serious row threw in the theme without a form, and the rows after it kept their old words.
            foreach (KestrelForm form in Enum.GetValues(typeof(KestrelForm)))
                foreach (ProblemLevel level in Enum.GetValues(typeof(ProblemLevel)))
                    Expect(!ProblemsPanel.HasTriangle(form, level) || level == ProblemLevel.Serious, $"{form} draws a row of level {level}");
            foreach (KestrelTheme theme in KestrelThemePresets.All)
                if (theme.Form != KestrelForm.Instrument)
                {
                    PartPaint amber = KestrelForms.Paint(theme, UiPart.Alarm, ProblemList.PaintOf(ProblemLevel.Warning)), red = KestrelForms.Paint(theme, UiPart.Alarm, ProblemList.PaintOf(ProblemLevel.Serious));
                    Expect(!amber.Fill.Equals(red.Fill) || !amber.Rim.Equals(red.Rim), $"{theme.Key}: a warning's sign is not a serious one's");
                }
        }

        // What the feed makes of the list (#2207): a problem that begins, by its cause and its things.
        private static void OnlyANewProblemIsNews()
        {
            const ulong hour = 3600;
            ResortProblem Of(ProblemLevel level, uint cause, params ulong[] things) =>
                new ResortProblem(level, $"Lift #{things[0]} does not run", "It has no operator.", "Hire.", 1, things[0], 0, cause, things);
            var view = new ClockOnly { NowSeconds = 9 * hour };
            var events = new ResortEvents();
            int After(ulong seconds, params ResortProblem[] problems)
            {
                view.NowSeconds += seconds;
                events.Update(view, problems);
                return events.All.Count;
            }
            ResortProblem one = Of(ProblemLevel.Serious, 5, 1), both = Of(ProblemLevel.Serious, 5, 1, 3);
            ExpectEqual(0, After(0, one), "what is wrong when the game starts waits in the list");
            ExpectEqual(0, After(600, one), "a problem that stays is not told again");
            ExpectEqual(0, After(600, one, Of(ProblemLevel.Note, 0, 2)), "a note waits in the list");
            ExpectEqual(0, After(600, one, new ResortProblem(ProblemLevel.Warning, "Guests: icy runs", "It costs 0.6 stars today.", "Groom.", cause: 21)), "the rating's panel tells what costs stars");
            ExpectEqual(1, After(600, both), "another lift in the same row is news");
            Expect(events.All[0].SubjectBuilding == 3 && events.All[0].SubjectLiftId < 0, "and a click goes to that one, not to the first of the row");
            ExpectEqual(1, After(600, Of(ProblemLevel.Serious, 5, 3)), "the first of a row is repaired: nothing began");
            ExpectEqual(1, After(600, both), "and it comes back within the hour");
            ExpectEqual(2, After(600, both, Of(ProblemLevel.Serious, 9, 1)), "another cause at the same lift is news");
            events.All[1].Visit(out bool last);
            Expect(last, "one place, one click");
            ExpectEqual(3, After(600, both, Of(ProblemLevel.Serious, 9, 1, 7, 8)), "two lifts at once are one row");
            var visits = new List<(int, ulong)>();
            do
                visits.Add(events.All[2].Visit(out last));
            while (!last);
            Expect(visits.Count == 2 && visits[0] == (-1, 7UL) && visits[1] == (-1, 8UL), "and the row goes once to each of them, not to the one already told");

            // The list is read about once a second, but never carries a day's guests over midnight.
            const ulong day = ResortCalendar.SecondsPerDay;
            Expect(NativeResort.MayWait(day - 60, day - 1, 0.1f) && !NativeResort.MayWait(day - 60, day - 1, 1.5f), "about once a second");
            Expect(!NativeResort.MayWait(day - 1, day, 0.1f), "at once at midnight: yesterday's hungry guests are not today's");
            Expect(!NativeResort.MayWait(day, day - 1, 0.1f), "and at once for an earlier save");
        }

        public static void ChangeGrooming()
        {
            s_Failures.Clear();
            var service = new SnowServiceView();
            Expect(service.Refresh() && service.HasOrder(1), "Piste order was not published");
            Expect(service.PisteOf(1)?.Grooming == PisteService.Order.Normal, "Expected normal service");
            Expect(service.SetGrooming(1, PisteService.Order.First).Accepted, "Priority command was refused");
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
            SpeedControl.Step(view, commands, -1);

            ExpectEqual(3, commands.Requests.Count, "three commands sent");
            if (commands.Requests.Count == 3)
            {
                ExpectEqual(SimSpeed.Speed2, commands.Requests[0], "faster asks for speed 2");
                ExpectEqual(SimSpeed.Paused, commands.Requests[1], "pause asks for a pause");
                ExpectEqual(SimSpeed.Watch, commands.Requests[2], "slower than speed 1 is the watch speed");
            }
            ExpectEqual(SimSpeed.Speed1, view.Speed, "the UI never sets the speed itself");
            ExpectEqual(0, resort.AppliedSpeedRequests, "the simulation saw no write");
            ExpectEqual("Speed 1", HudFormat.ClockState(view), "clock state in words");
            Expect(!HudFormat.ClockStateIsNews(view), "which the buttons show already");
        }

        private static void TheSimulationAppliesARequestOnItsOwnTick()
        {
            var resort = new PlaceholderResort(() => 0);
            resort.RequestSpeed(SimSpeed.Speed3);
            ExpectEqual(SimSpeed.Speed1, resort.Speed, "a request waits for the tick");
            resort.Advance(0);
            ExpectEqual(SimSpeed.Speed3, resort.Speed, "the tick applies it");
            // The watch speed (#2182): the slowest, between pause and speed 1 on the track.
            resort.RequestSpeed(SimSpeed.Watch);
            resort.Advance(0);
            ExpectEqual(SimSpeed.Watch, resort.Speed, "the watch speed is a speed");
            ExpectEqual("Watch", HudFormat.ClockState(resort), "and named");
            var commands = new RecordingCommands();
            SpeedControl.Step(resort, commands, -1);
            ExpectEqual(0, commands.Requests.Count, "nothing is slower");
            SpeedControl.Step(resort, commands, +1);
            ExpectEqual(SimSpeed.Speed1, commands.Requests[0], "faster than watching is speed 1");
            SpeedControl.TogglePause(resort, resort);
            resort.Advance(0);
            SpeedControl.TogglePause(resort, resort);
            resort.Advance(0);
            ExpectEqual(SimSpeed.Watch, resort.Speed, "resuming goes back to watching");
            ExpectEqual(1, SpeedControl.Slot(SimSpeed.Watch), "beside pause");
            ExpectEqual(6, SpeedControl.Slot(SimSpeed.Speed5), "speed 5 ends the track");
            for (int slot = 0; slot < HudSpeed.Buttons; ++slot)
                ExpectEqual(slot, SpeedControl.Slot(SpeedControl.At(slot)), "every place on the track has its level");
            resort.RequestSpeed(SimSpeed.Speed3);
            resort.Advance(0);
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
                ExpectEqual(MessageLevel.Serious, MessageText.LevelOf(n.Kind), "a sign of its own, not colour alone");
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

            // Good news leaves by itself, trouble waits for the player.
            var mixed = new List<ResortNotification>
            {
                new ResortNotification(1, NotificationKind.Problem, "p", date, -1), new ResortNotification(2, NotificationKind.Warning, "w", date, -1),
                new ResortNotification(3, NotificationKind.Info, "i", date, -1)
            };
            var timed = new NotificationFeed(4);
            timed.Update(mixed);
            for (float shown = 0; shown < NotificationFeed.InfoSeconds + 1; shown += 0.5f)
            {
                timed.Tick(0.5f);
                timed.Update(mixed);
            }
            ExpectEqual(2, timed.Visible.Count, "the info row is gone after its seconds, the warning and the problem are not");
            ExpectEqual(2, timed.Visible[0].Id, "the warning is on top now");

            // Warnings and problems also leave by themselves once old enough (the Problems list keeps active ones).
            for (float shown = NotificationFeed.InfoSeconds + 1; shown < NotificationFeed.WarningSeconds + 2; shown += 1.0f)
            {
                timed.Tick(1.0f);
                timed.Update(mixed);
            }
            ExpectEqual(1, timed.Visible.Count, "old warning leaves by itself");
            ExpectEqual(1, timed.Visible[0].Id, "the serious problem stays a bit longer");
            for (float shown = NotificationFeed.WarningSeconds + 2; shown < NotificationFeed.ProblemSeconds + 2; shown += 1.0f)
            {
                timed.Tick(1.0f);
                timed.Update(mixed);
            }
            ExpectEqual(0, timed.Visible.Count, "old problem leaves by itself too");

            // DismissAll clears every notification at once.
            var batch = new NotificationFeed(4);
            batch.Update(mixed);
            ExpectEqual(3, batch.Visible.Count, "all three start visible");
            batch.DismissAll(mixed);
            batch.Update(mixed);
            ExpectEqual(0, batch.Visible.Count, "DismissAll clears all at once");

            // A serious problem whose notification expires after 120 s stays in the problem list while its cause lasts.
            var activeView = new ClockOnly { NowSeconds = 9 * 3600 };
            var activeProblem = new ResortProblem(ProblemLevel.Serious, "Lift #1 does not run", "It has no operator.", "Hire an operator.", 0, 5, 1000, ProblemList.NoOperator, new[] { 5UL });
            activeView.Wrong = new List<ResortProblem> { activeProblem };
            var activeEvents = new ResortEvents();
            activeEvents.Update(activeView, new List<ResortProblem>());
            activeView.NowSeconds += 60;
            activeEvents.Update(activeView, ProblemList.Collect(activeView));
            var activeFeed = new NotificationFeed(4);
            activeFeed.Update(activeEvents.All);
            ExpectEqual(1, activeFeed.Visible.Count, "serious problem raises a notification");
            for (float s = 0; s < NotificationFeed.ProblemSeconds + 2; s += 1.0f)
            {
                activeFeed.Tick(1.0f);
                activeFeed.Update(activeEvents.All);
            }
            ExpectEqual(0, activeFeed.Visible.Count, "the notification ages out after 120 s");
            List<ResortProblem> stillListed = ProblemList.Collect(activeView);
            ExpectEqual(1, stillListed.Count, "the problem stays in the problem list while its cause lasts");
            ExpectEqual(ProblemList.NoOperator, stillListed[0].Cause, "same active problem remains listed");
        }

        // The owner's playtest of 2026-12-25: "Usually opens in about 60 days" of 1 November still stood there on 15 December,
        // with a time and no date.
        private static void AMessageIsOneLineWithItsSignAndItsDay()
        {
            var today = new ResortDate(1950, 12, 15, 8 * 60 + 30);
            ExpectEqual("08:32", MessageText.When(new ResortDate(1950, 12, 15, 8 * 60 + 32), today), "one from today has its time alone");
            ExpectEqual("1 Nov 08:32", MessageText.When(new ResortDate(1950, 11, 1, 8 * 60 + 32), today), "one from another day says which");
            ExpectEqual("15 Dec 1949 08:32", MessageText.When(new ResortDate(1949, 12, 15, 8 * 60 + 32), today), "and one from another year, too");

            var view = new ClockOnly { NowSeconds = 9 * 3600 };
            view.LiftIds.Add(5);
            view.PisteIds.Add(6);
            ResortProblem About(uint cause, ulong thing, ProblemLevel level = ProblemLevel.Warning) =>
                new ResortProblem(level, $"Something {cause} is wrong with {thing}", "This is why.", "Do this.", -1, thing, 0, cause, thing == 0 ? null : new[] { thing });
            foreach (var (problem, topic, icon) in new[]
            {
                (About(ProblemList.NotOpen, 5), MessageTopic.Lift, "chair"), (About(ProblemList.NotOpen, 6), MessageTopic.Piste, "flag"),
                (About(ProblemList.NotOpen, 7), MessageTopic.Building, "building"), (About(ProblemList.NoSnow, 6), MessageTopic.Snow, "snow"),
                (About(ProblemList.SkierHurt, 6), MessageTopic.Patrol, "cross"), (About(ProblemList.Debt, 0), MessageTopic.Money, "money"),
                (About(ProblemList.GuestsCold, 0), MessageTopic.Guests, "figure"), (About(NobodyComes.Cause, 5), MessageTopic.Guests, "figure")
            })
            {
                ExpectEqual(topic, MessageText.TopicOf(problem, view), $"cause {problem.Cause} of {problem.Building}");
                ExpectEqual(icon, MessageText.IconOf(topic), $"the icon of {topic}");
            }

            var events = new ResortEvents();
            events.Update(view, new List<ResortProblem>());
            view.NowSeconds += 60;
            events.Update(view, new List<ResortProblem> { About(ProblemList.NoOperator, 5, ProblemLevel.Serious) });
            ResortNotification told = events.All[0];
            ExpectEqual(MessageLevel.Serious, MessageText.LevelOf(told.Kind), "what does not work at all is serious");
            ExpectEqual("Something 5 is wrong with 5", told.Head, "the line says what");
            ExpectEqual("This is why.\nHelps: Do this.", told.More, "opened it says why, and what helps");
            view.Placed.Add(new PlacedThing { Id = 5, Name = "Lift #5", Built = view.Date });
            events.Update(view, new List<ResortProblem>());
            ExpectEqual(MessageLevel.Good, MessageText.LevelOf(events.All[1].Kind), "something built is good news");
            ExpectEqual(MessageTopic.Lift, events.All[1].Topic, "about a lift");
            // Another name for the thing: its messages follow (#2286), and "Lift #5" is no part of "Lift #51".
            ((PlacedThing)view.Placed[view.Placed.Count - 1]).Name = "St. Anton";
            events.Update(view, new List<ResortProblem>());
            ExpectEqual("St. Anton built", events.All[1].Head, "the message says the new name, all of it");
            ExpectEqual("Something 5 is wrong with 5", events.All[0].Text, "and nothing else changes");
            var seen = new NotificationFeed(5);
            seen.Update(events.All);
            ((PlacedThing)view.Placed[view.Placed.Count - 1]).Name = "Berg. Nord";
            events.Update(view, new List<ResortProblem>());
            Expect(seen.Update(events.All), "a message on the screen is drawn again when a name in it changes");
            ExpectEqual("Berg. Nord built", seen.Visible[0].Head, "with the new name, all of it: the full stop is part of it");
            ExpectEqual("Berg. Nord passed its test", MessageText.Head("Berg. Nord passed its test. Open it for guests.", new[] { "Berg. Nord" }), "the sentence ends after it");
            ExpectEqual("Open it for guests.", MessageText.Rest("Berg. Nord passed its test. Open it for guests.", new[] { "Berg. Nord" }), "and the rest starts there");
            ExpectEqual("Bär and Lift #51, Bär", MessageText.Renamed("Lift #5 and Lift #51, Lift #5", "Lift #5", "Bär"), "whole names only");
            ExpectEqual("The test of St. Anton stopped", MessageText.Head("The test of St. Anton stopped. Start a new one."), "a short word's full stop ends no sentence");
            ExpectEqual("Start a new one.", MessageText.Rest("The test of St. Anton stopped. Start a new one."), "the rest starts after the sentence");
            var daily = new ResortNotification(1, NotificationKind.Warning, "Guests go home cold. A hut on the way warms them up.", today, -1);
            Expect(daily.Head == "Guests go home cold" && daily.More == "A hut on the way warms them up.", "the first sentence is the line, the rest is under it");

            // A message that found no room on the screen has not been shown.
            var feed = new NotificationFeed(5);
            var good = new List<ResortNotification> { new ResortNotification(1, NotificationKind.Good, "a", today, -1), new ResortNotification(2, NotificationKind.Good, "b", today, -1) };
            feed.Update(good);
            feed.Tick(NotificationFeed.InfoSeconds + 1, 1);
            feed.Update(good);
            Expect(feed.Visible.Count == 1 && feed.Visible[0].Id == 1, "only the one that was seen leaves");
        }

        // The owner's complaint of 2026-12-23: satisfaction, meals and a count of complaints stood in the feed.
        // Whatever the views say is so for hours makes no entry; what happens makes one, with its time and place.
        private static void TheFeedTakesOnlyEvents()
        {
            const ulong hour = 3600;
            var view = new ClockOnly
            {
                NowSeconds = 9 * hour, Money = 5_000, GuestCount = 240,
                Lifts = new ILiftView[] { new ProblemLift { Id = 1, Name = "Lift #1", Status = LiftStatus.Running, QueueLength = 12, WaitMinutes = 3 } }
            };
            var queued = new[] { new ResortProblem(ProblemLevel.Warning, "Lift #1: 48 waiting, 14 min", "At its limit.", "A second lift here.", 1, 5, 233, 7, new[] { 5UL }) };
            var tow = (ProblemLift)view.Lifts[0];
            var hut = new PlacedThing { Id = 9, Name = "Mountain hut" };
            view.Placed.Add(hut);
            var events = new ResortEvents();
            void Step(ulong seconds)
            {
                view.NowSeconds += seconds;
                events.Update(view, ProblemList.Collect(view));
            }
            Step(0);
            ExpectEqual(0, events.All.Count, "what is there when the game opens did not happen now");
            for (int i = 0; i < 48; ++i)
            {
                view.GuestCount += 10;
                view.Money += 700;
                tow.QueueLength = 5 + i % 20;
                Step(600);
            }
            ExpectEqual(0, events.All.Count, "guests, money and a queue guests accept make no entry in eight hours");

            view.Wrong = queued;
            Step(60);
            ExpectEqual(1, events.All.Count, "a wait past what guests accept is one event");
            ResortNotification queue = events.All[0];
            Expect(queue.Kind == NotificationKind.Warning && queue.SubjectLiftId == 1 && queue.HasPlace, "a warning, and a click goes to the lift");
            ExpectEqual(view.Date.MinuteOfDay, queue.When.MinuteOfDay, "with the time it happened");
            for (int i = 0; i < 20; ++i)
            {
                view.Wrong = i % 2 == 0 ? null : queued;
                Step(120);
            }
            ExpectEqual(1, events.All.Count, "a queue that hovers around the limit stays one event");

            view.Placed.Add(new PlacedThing { Id = 12, Name = "Restaurant" });
            Step(60);
            ExpectEqual("Restaurant built", events.All[events.All.Count - 1].Text, "something new stands there");
            ExpectEqual(12ul, events.All[events.All.Count - 1].SubjectBuilding, "and a click goes to it");

            int before = events.All.Count;
            view.Placed.Add(new PlacedThing { Id = 14, Name = "Old hut", Built = new ResortDate(view.Date.Year, view.Date.Month, view.Date.Day, view.Date.MinuteOfDay - 30) });
            Step(1);
            view.Placed.Add(new PlacedThing { Id = 16, Name = "Hut of a game saved while paused", Built = view.Date });
            view.Placed.Add(new PlacedThing { Id = 17, Name = "Its lift", Built = view.Date });
            Step(1);
            ExpectEqual(before, events.All.Count, "what a loaded game brings with it was not built now");
            view.Placed.Add(new PlacedThing { Id = 15, Name = "New hut", Built = view.Date });
            Step(1);
            ExpectEqual(before + 1, events.All.Count, "one more thing was");
            ExpectEqual("New hut built", events.All[events.All.Count - 1].Text, "what was is told");

            view.Refusal = "the clock is at 60";
            Step(1);
            Step(1);
            int refusals = 0;
            foreach (ResortNotification entry in events.All)
            {
                refusals += entry.Text.StartsWith("Advance refused") ? 1 : 0;
                foreach (string state in new[] { "Satisfaction", "Meals", "unavailable", "Weather (", "running," })
                    Expect(entry.Text.IndexOf(state, StringComparison.OrdinalIgnoreCase) < 0, $"'{entry.Text}' is an event, not a state");
            }
            ExpectEqual(1, refusals, "a refusal is told once");

            view.NowSeconds = hour;
            view.Placed.Add(new PlacedThing { Id = 13, Name = "Ski school" });
            events.Update(view, ProblemList.Collect(view));
            ExpectEqual(0, events.All.Count, "after an earlier save is loaded the feed starts empty");

            var loaded = new ClockOnly { NowSeconds = 9 * hour };
            var fresh = new ResortEvents();
            fresh.Update(loaded, new List<ResortProblem>());
            loaded.Placed.Add(new PlacedThing { Id = 1, Name = "Only hut", Built = loaded.Date });
            fresh.Update(loaded, new List<ResortProblem>());
            ExpectEqual(0, fresh.All.Count, "nor is a single building that comes a frame after its clock");
            loaded.Placed.Add(new PlacedThing { Id = 2, Name = "Second hut", Built = loaded.Date });
            fresh.Update(loaded, new List<ResortProblem>());
            ExpectEqual(1, fresh.All.Count, "the next one the player builds is");
        }

        // The owner, 2026-12-24: a pop-up when guests are hungry, and one of its own when they are cold.
        private static void HungryAndColdGuestsAreToldOnceADayEach()
        {
            const ulong hour = 3600, day = ResortCalendar.SecondsPerDay;
            // From how many on they are a problem is the module's rule (KestrelProblemStates).
            const string hungryEvent = "Guests go home hungry. Build a hut or restaurant where they pass.", coldEvent = "Guests go home cold. A hut or restaurant on the way warms them up.";
            var queue = new ResortProblem(ProblemLevel.Warning, "Lift #1: 317 waiting, 38 min", "At its limit.", "A second lift here.", 1, 5, 633, 7, new[] { 5UL });
            ResortProblem Home(uint cause, ulong count, string how, string daily) =>
                new ResortProblem(ProblemLevel.Warning, $"{count} guests go home {how}", "They had nowhere to go.", "Build a hut.", cause: cause, dailyEvent: daily);
            var view = new ClockOnly { NowSeconds = 9 * hour };
            var events = new ResortEvents();
            int Told(string text)
            {
                int count = 0;
                foreach (ResortNotification entry in events.All)
                    count += entry.Text == text ? 1 : 0;
                return count;
            }
            void At(ulong now, ulong hungryGuests, ulong coldGuests, bool queues = false)
            {
                view.NowSeconds = now;
                var wrong = new List<ResortProblem>();
                if (queues)
                    wrong.Add(queue);
                if (hungryGuests > 0)
                    wrong.Add(Home(24, hungryGuests, "hungry", hungryEvent));
                if (coldGuests > 0)
                    wrong.Add(Home(25, coldGuests, "cold", coldEvent));
                view.Wrong = wrong;
                events.Update(view, ProblemList.Collect(view));
            }
            At(9 * hour, 0, 0);
            At(11 * hour, 0, 20);
            ExpectEqual(1, Told(coldEvent), "said when it begins");
            ExpectEqual(0, Told(hungryEvent), "cold is not hungry");
            At(14 * hour, 324, 90);
            At(14 * hour + 60, 0, 0);
            At(16 * hour, 330, 95, queues: true);
            ExpectEqual(1, Told(coldEvent), "each once a day");
            ExpectEqual(1, Told(hungryEvent), "however the counts go");

            // The three stand together, and the two leave by themselves; the queue's waits for the player.
            var feed = new NotificationFeed(4);
            feed.Update(events.All);
            ExpectEqual(3, feed.Visible.Count, "none pushes another out");
            Expect(feed.Visible[1].Kind == NotificationKind.Warning && !feed.Visible[1].HasPlace, "a warning without a place");
            feed.Tick(NotificationFeed.PassingSeconds + 1);
            feed.Update(events.All);
            ExpectEqual(1, feed.Visible.Count, "gone after a minute");
            ExpectEqual(1, feed.Visible[0].SubjectLiftId, "but not the queue's");

            // Midnight clears the counts; the next days tell it again, and never twice in the feed.
            At(day + hour, 0, 0);
            for (ulong next = 1; next <= 5; ++next)
                At(next * day + 15 * hour, 400, 60);
            ExpectEqual(1, Told(hungryEvent), "days that pass in seconds leave one entry");
            ExpectEqual(6, events.All[events.All.Count - 1].When.Day, "the last day's");
        }

        // The owner's first games: a run without snow, a day nobody came and a lift never opened looked like
        // a game that does nothing. The module has the rows; here is what the feed and a day without guests make of them.
        private static void WhatIsBuiltAndServesNobodySaysWhatIsMissing()
        {
            const ulong day = ResortCalendar.SecondsPerDay, hour = 3600;
            const ulong lift = 3, run = 4;
            ResortProblem Row(ProblemLevel level, uint cause, ulong thing, string what, string helps, string outlook = "") =>
                new ResortProblem(level, what, "Why.", helps, thing == lift ? 1 : -1, thing, 0, cause, new[] { thing }, "", outlook);
            ResortProblem untested = Row(ProblemLevel.Note, ProblemList.NotOpen, lift, "Lift #3 is not open", "Test it: it opens when the test is done.");
            ResortProblem unopened = Row(ProblemLevel.Note, ProblemList.NotOpen, run, "Larch Meadow is not open", "Open it: a piste needs no test.");
            ResortProblem dry = Row(ProblemLevel.Warning, ProblemList.NoSnow, run, "Larch Meadow lacks snow", "", "It usually opens in about 20 days.");
            ResortProblem noWay = Row(ProblemLevel.Expected, ProblemList.ReturnClosed, lift, "Lift #3 has no open way back", "", "Wait until it snows.");
            var view = new ClockOnly { NowSeconds = 8 * hour, InSkiSeason = false };
            var tow = new PlacedThing { Id = lift, Name = "Lift #3", Lifecycle = BuildingLifecycle.Closed, Built = view.Date };
            var meadow = new PlacedThing { Id = run, Name = "Larch Meadow", Lifecycle = BuildingLifecycle.Closed, Built = view.Date };
            view.Placed.Add(tow);
            view.Placed.Add(meadow);
            view.LiftIds.Add(lift);
            view.PisteIds.Add(run);
            var events = new ResortEvents();
            List<ResortProblem> Look(ulong now)
            {
                view.NowSeconds = now;
                List<ResortProblem> problems = ProblemList.Collect(view);
                events.Update(view, problems);
                return problems;
            }
            int Told(string start)
            {
                int count = 0;
                foreach (ResortNotification entry in events.All)
                    count += entry.Text.StartsWith(start, StringComparison.Ordinal) ? 1 : 0;
                return count;
            }
            view.Wrong = new[] { untested, unopened };
            Look(8 * hour);
            Look(10 * hour);
            ExpectEqual(0, events.All.Count, "nobody is told while they are building before the season");

            // Forgotten until the season: one entry for both, and no second one while days pass in seconds.
            view.InSkiSeason = true;
            Look(44 * day + 9 * hour);
            Look(45 * day + 9 * hour);
            ExpectEqual(1, events.All.Count, "one entry for two things");
            ExpectEqual(1, Told("2 things you built are not open yet"), "which says how many");
            var single = new ResortEvents();
            view.Wrong = Array.Empty<ResortProblem>();
            single.Update(view, ProblemList.Collect(view));
            view.Wrong = new[] { unopened };
            view.NowSeconds += 60;
            single.Update(view, ProblemList.Collect(view));
            ExpectEqual("Larch Meadow is not open. Open it: a piste needs no test.", single.All[single.All.Count - 1].Text, "a single one is named, with what to do");

            // A loaded game's buildings come a frame after its clock: what is wrong with them is not news.
            var loaded = new ClockOnly { NowSeconds = view.NowSeconds, Wrong = Array.Empty<ResortProblem>() };
            var quiet = new ResortEvents();
            quiet.Update(loaded, ProblemList.Collect(loaded));
            loaded.Placed.Add(tow);
            loaded.Placed.Add(meadow);
            loaded.Wrong = new[] { dry, unopened };
            quiet.Update(loaded, ProblemList.Collect(loaded));
            ExpectEqual(0, quiet.All.Count, "nor on its second look");
            var guns = Row(ProblemLevel.Warning, ProblemList.NoSnow, 9, "Upper Run lacks snow", "Snow guns beside it.", "It usually opens around New Year.");
            loaded.Wrong = new[] { dry, unopened, guns };
            loaded.NowSeconds += 60;
            quiet.Update(loaded, ProblemList.Collect(loaded));
            ExpectEqual("Upper Run lacks snow. " + guns.Outlook, quiet.All[quiet.All.Count - 1].Text, "with snow guns the forecast is told, too");

            // Opened, and the snow keeps the run closed.
            tow.Lifecycle = meadow.Lifecycle = BuildingLifecycle.Open;
            view.Wrong = new[] { dry };
            view.Says[run] = new[] { dry };
            view.Says[lift] = new[] { noWay };
            Look(46 * day + 9 * hour);
            ExpectEqual(1, Told("Larch Meadow lacks snow. It usually opens in about 20 days."), "told with the days");
            dry = Row(ProblemLevel.Warning, ProblemList.NoSnow, run, "Larch Meadow lacks snow", "", "It usually opens in about 7 days.");
            view.Wrong = new[] { dry };
            view.Says[run] = new[] { dry };
            Look(50 * day + 9 * hour);
            ExpectEqual(1, Told("Larch Meadow lacks snow"), "told once, however the days change");

            // Nobody comes: the row of the lift that is closest to serving them, or of its piste, word for word.
            ResortProblem? Nobody(params ResortProblem[] saysTheLift)
            {
                view.Says[lift] = saysTheLift;
                foreach (ResortProblem problem in Look(view.Now + 60))
                    if (problem.What == NobodyComes.What)
                        return problem;
                return null;
            }
            view.Demand = new DemandToday(19, 0, 500, 500);
            Expect(Nobody(noWay) == null, "nineteen are no proof");
            view.Demand = new DemandToday(80, 0, 500, 500);
            ulong nine = view.NowSeconds;
            view.NowSeconds = nine / day * day + 8 * hour + 30 * 60 - 60;
            Expect(Nobody(noWay) == null, "as the lifts open the counts are the day before's");
            view.NowSeconds = nine;
            ResortProblem? snow = Nobody(noWay);
            ExpectEqual("Larch Meadow lacks snow. Why.", snow?.Why, "the snow, as the piste's own row has it");
            Expect(snow?.Level == ProblemLevel.Warning, "the winter does it: a warning, like the piste without snow");
            ExpectEqual("It usually opens in about 7 days.", snow?.Advice, "with its days, and nothing called help");
            ExpectEqual(run, snow?.Building, "and it shows the run");
            List<ResortProblem> list = Look(view.Now);
            Expect(list.Count == 1 && list[0].What == NobodyComes.What, "one row for one cause: the piste's own is in it");
            view.Wrong = new[] { untested, dry };
            list = Look(view.Now);
            Expect(list.Count == 2 && list[0].What == NobodyComes.What && list[1].What == untested.What, "and nothing else goes");
            view.Wrong = new[] { dry };
            ExpectEqual(1, Told("Nobody comes today. Larch Meadow lacks snow."), "told once that day");
            Look(51 * day + 9 * hour);
            ExpectEqual(1, Told(NobodyComes.What), "the next day's takes its place");
            ExpectEqual(52, (int)(ResortDate.DayIndex(events.All[events.All.Count - 1].When.Year, events.All[events.All.Count - 1].When.Month, events.All[events.All.Count - 1].When.Day) -
                                  ResortDate.DayIndex(1950, 1, 1)) + 1, "with its date");
            int told = Told("Larch Meadow lacks snow");
            view.Demand = null;
            ExpectEqual(1, Look(51 * day + 14 * hour).Count, "without it the piste has its row again");
            ExpectEqual(told, Told("Larch Meadow lacks snow"), "which is no news");
            view.Demand = new DemandToday(80, 0, 500, 500);
            view.NowSeconds = 51 * day + 9 * hour;
            Look(view.Now);
            view.ClosedReturn = run;
            view.Says[run] = new[] { unopened };
            ResortProblem? shut = Nobody(noWay);
            Expect(shut?.Why == "Larch Meadow is not open." && shut?.Helps == unopened.Helps, "a piste the player has to open");
            view.ClosedReturn = 0;
            view.Says[run] = new[] { Row(ProblemLevel.Note, ProblemList.SweepPending, run, "Larch Meadow waits for the patrol", "Let it be checked first, or hire another patroller.") };
            Expect(Nobody() == null, "every morning begins with the patrol's round");
            // Other pistes: one without snow, and one nobody gets to.
            view.Placed.Add(new PlacedThing { Id = 5, Name = "Dry Run" });
            view.Placed.Add(new PlacedThing { Id = 8, Name = "Far Run" });
            view.PisteIds.Add(5);
            view.PisteIds.Add(8);
            view.Says[5] = new[] { Row(ProblemLevel.Warning, ProblemList.NoSnow, 5, "Dry Run lacks snow", "", "It rarely opens this season.") };
            view.Says[8] = new[] { Row(ProblemLevel.Expected, ProblemList.NoAccess, 8, "Far Run is out of guests' reach", "") };
            Expect(Nobody() == null, "whatever another run lacks");
            view.NowSeconds = 51 * day + 10 * hour;
            ExpectEqual("Larch Meadow waits for the patrol.", Nobody()?.Why, "the patrol, once it takes long");
            ResortProblem storm = Row(ProblemLevel.Warning, ProblemList.ReturnClosed, lift, "Lift #3 has no open way back", "Open the closed piste on the way down.");
            ExpectEqual("Lift #3 has no open way back.", Nobody(storm)?.Why, "closed for the weather, not for want of snow elsewhere");
            view.PisteIds.Remove(5);
            view.Says[run] = new[] { dry };
            view.Says[8] = new[] { new ResortProblem(ProblemLevel.Warning, "Far Run lacks snow", "Why.", "", -1, 8, -1, ProblemList.NoSnow, new[] { 8UL }), Row(ProblemLevel.Warning, ProblemList.NoReturn, 8, "Far Run has no way back", "") };
            ExpectEqual("Larch Meadow lacks snow. Why.", Nobody(noWay)?.Why, "not the one nobody gets to, though it has more snow");
            view.PisteIds.Remove(8);
            view.Says.Remove(run);
            ExpectEqual("Lift #3 is out of guests' reach.", Nobody(Row(ProblemLevel.Note, ProblemList.NoAccess, lift, "Lift #3 is out of guests' reach", "Start a lift where guests arrive."))?.Why, "too far away");
            // Finance says so too (#2209), only while no open lift is within reach.
            IReadOnlyList<ResortProblem> listed = view.Wrong;
            view.Wrong = Array.Empty<ResortProblem>();
            Expect(!ProblemList.NobodyReachesALift(view), "guests get to the lift");
            view.Wrong = new[] { new ResortProblem(ProblemLevel.Note, "Lift #3 is out of guests' reach", "Why.", "", -1, lift, -1, ProblemList.NoAccess, new[] { lift }) };
            Expect(ProblemList.NobodyReachesALift(view), "no guest gets to the only open lift");
            view.Wrong = listed;
            Expect(Nobody() == null, "in the first hours they may be on their way");
            view.NowSeconds = 51 * day + 13 * hour;
            Expect(Nobody()?.Why.Contains("this morning") == true, "after them the day is lost");
            Expect(Nobody(Row(ProblemLevel.Expected, 6, lift, "Lift #3 does not run", ""))?.Why.Contains("this morning") == true, "also when the lifts have closed for the day");
            view.Demand = new DemandToday(80, 0, 90_000, 6_000);
            Expect(Nobody() is ResortProblem dear && dear.Why.Contains("900") && dear.Why.Contains("60") && !dear.HasPlace, "a pass nobody buys");
            view.Demand = new DemandToday(80, 1, 500, 500);
            Expect(Nobody(noWay) == null, "one guest came");
            view.Demand = new DemandToday(80, 0, 500, 500);
            ResortProblem noOperator = Row(ProblemLevel.Serious, 5, lift, "Lift #3 does not run", "Hire more operators in its details, or as many as needed.");
            Expect(Nobody(noOperator) == null, "a lift that stands still has its own row");
            view.Says[run] = new[] { dry };
            Expect(Nobody(noWay, noOperator) == null, "also when its piste lacks snow: that is not the only reason");
            view.Says.Remove(run);
            view.Placed.Add(new PlacedThing { Id = 6, Name = "Lift #6" });
            view.LiftIds.Add(6);
            Expect(Nobody(noOperator)?.Why.Contains("this morning") == true, "and does not speak for one that runs");
            // A round over both lifts: the one that runs serves nobody, for the reason the other one gives.
            view.PisteIds.Add(run);
            view.Says[run] = new[] { Row(ProblemLevel.Expected, ProblemList.LiftStopped, run, "Larch Meadow has no running lift", "") };
            Expect(Nobody(noOperator) == null, "unless its round needs the other one");
            // Swept itself, behind a piste that is not: the one that waits is the reason.
            view.Says[run] = new[] { Row(ProblemLevel.Expected, ProblemList.WayHeld, run, "Larch Meadow cannot be reached before the patrol's sweep", "") };
            view.Placed.Add(new PlacedThing { Id = 10, Name = "Upper Run" });
            view.PisteIds.Add(10);
            view.Says[10] = new[] { Row(ProblemLevel.Note, ProblemList.SweepPending, 10, "Upper Run waits for the patrol", "Sweep it first, or hire another patroller.") };
            ExpectEqual("Upper Run waits for the patrol.", Nobody()?.Why, "a piste behind one that is held is not free");
        }

        private static void TheResortsPanelSaysWhatIsCounted()
        {
            var day = new GuestDay { SatisfactionPercent = 62, Meals = 14, FoodIncome = 124_000 };
            ExpectEqual("None", day.ComplaintLine(), "no complaint is said, not shown as 0");
            day.Complaints[5] = 12;
            day.Complaints[0] = 3;
            ExpectEqual("12 about the weather, 3 about queues", day.ComplaintLine(), "a number says what it counts, the most common first");
            var view = new ClockOnly { GuestCount = 240, Lifts = new List<ILiftView>() };
            var rows = ResortPanel.Read(view, day);
            ExpectEqual("62 %, the average of today's guests", rows[0].Text, "satisfaction");
            ExpectEqual("14 sold for 1,240", rows[2].Text, "meals and what they brought in");
            ExpectEqual("No lifts built yet", rows[3].Text, "how the lifts run");
            ExpectEqual("Unavailable", rows[4].Text, "a forecast nobody has made is not a day without guests");
            rows = ResortPanel.Read(view, day, "Tomorrow: nobody can come", "On patrol");
            ExpectEqual("Guests to expect", rows[4].Name, "the forecast has a row of its own");
            ExpectEqual("Tomorrow: nobody can come", rows[4].Text, "and its words");
            ExpectEqual("Ski patrol", rows[5].Name, "above the patrol's");
            ExpectEqual("No guests yet today", ResortPanel.Read(view, null)[0].Text, "before the first guest");
            view.GuestCount = null;
            ExpectEqual("Unavailable", ResortPanel.Read(view, null)[0].Text, "without the view it is said, never shown as 0");
        }

        private static void TheForecastIsARoughRange()
        {
            var friday = new ResortDate(1950, 12, 15, 600);
            ExpectEqual("Tomorrow, Saturday: about 100 to 300 guests", HudFormat.GuestsToExpect(friday, (100, 300), (100, 300)), "one line for one day");
            var saturday = new ResortDate(1950, 12, 16, 600);
            ExpectEqual("Tomorrow: about 80 to 200 guests\nSaturday 23 Dec: about 150 to 400 guests", HudFormat.GuestsToExpect(saturday, (80, 200), (150, 400)),
                        "on a Saturday the next one is a week away");
            var overNewYear = new ResortDate(1950, 12, 31, 0);
            ExpectEqual("Tomorrow: nobody can come\nSaturday 6 Jan: about 14,000 to 20,000 guests", HudFormat.GuestsToExpect(overNewYear, (0, 0), (14_000, 20_000)),
                        "0 to 0 is no range, and long numbers are grouped");
            ExpectEqual("Tomorrow: up to about 30 guests\nSaturday 6 Jan: about 10 guests", HudFormat.GuestsToExpect(overNewYear, (0, 30), (10, 10)), "no range from 0, none from a number to itself");
        }

        private static void EveryTooltipNamesItsKeys()
        {
            foreach (HudTooltip tip in HudTooltips.All)
            {
                Expect(tip.Keys.Length > 0, $"{tip.Widget} is listed for its keys");
                foreach (string key in tip.Keys)
                    Expect(tip.Text.Contains(key), $"the tooltip of {tip.Widget} says {key}: {tip.Text}");
            }
            var pointer = new TooltipPointer(_ => null);
            Expect(!pointer.Rest(TooltipPointer.RestSeconds * 2, "A"), "the pointer has only just arrived");
            Expect(pointer.Rest(TooltipPointer.RestSeconds, "A"), "it has rested on the same control");
            Expect(!pointer.Rest(TooltipPointer.RestSeconds, "B") && !pointer.Rest(1, null), "another control, or none, starts again");
            Expect(TooltipPointer.IsHovered(1, true, () => false), "an interactable hovered button shows its tooltip");
            Expect(TooltipPointer.IsHovered(2, true, () => false), "an interactable pressed button keeps its tooltip");
            Expect(!TooltipPointer.IsHovered(0, true, () => true), "an interactable unhovered button does not bypass UIInputSystem");
            Expect(TooltipPointer.IsHovered(3, false, () => true), "a disabled button under the pointer still shows its tooltip");
            Expect(!TooltipPointer.IsHovered(3, false, () => false), "a disabled button away from the pointer shows no tooltip");
            var (parentPos, parentSize) = CanvasRect.Resolve(
                new OloEngine.Vector2(0, 0), new OloEngine.Vector2(1280, 720),
                new OloEngine.Vector2(1, 0), new OloEngine.Vector2(1, 0),
                new OloEngine.Vector2(-11, 52), new OloEngine.Vector2(255, 300),
                new OloEngine.Vector2(1, 0), new OloEngine.Vector2(1, 1));
            var (childPos, childSize) = CanvasRect.Resolve(
                parentPos, parentSize,
                new OloEngine.Vector2(0, 0), new OloEngine.Vector2(0, 0),
                new OloEngine.Vector2(12, 73), new OloEngine.Vector2(73, 50),
                new OloEngine.Vector2(0, 0), new OloEngine.Vector2(1, 1));
            Expect(Math.Abs(childPos.X - 1026) < 0.01f && Math.Abs(childPos.Y - 125) < 0.01f &&
                   Math.Abs(childSize.X - 73) < 0.01f && Math.Abs(childSize.Y - 50) < 0.01f,
                   "nested button rects resolve in canvas coordinates");
        }

        private static void ALiftUnderThePointerIsNamedWithItsQueueOrItsCause()
        {
            var lift = new ProblemLift { Id = 1, Name = "Lift #1", Status = LiftStatus.Running, QueueLength = 9, WaitMinutes = 1 };
            ExpectEqual("Lift #1   Running\n9 waiting, 1 min   0 riders/h", HudFormat.LiftHover(lift), "a running lift");
            ExpectEqual("Lift #1   Running\n9 waiting, 1 min   0 riders/h\nNo piste leads from its top back to its bottom.", HudFormat.LiftHover(lift, "No piste leads from its top back to its bottom."), "a running lift nobody can come back from");
            lift.Status = LiftStatus.Closed;
            lift.QueueLength = 0;
            lift.StatusCause = "Test it: it opens when the test is done.";
            ExpectEqual("Lift #1   Closed\nTest it: it opens when the test is done.", HudFormat.LiftHover(lift, "It is not open."), "a closed one says one thing: what opens it");
            // Each pattern of a map is drawn in its legend, and no two alike.
            var icons = new HashSet<string>();
            foreach (OloEngine.TerrainOverlayPattern pattern in Enum.GetValues(typeof(OloEngine.TerrainOverlayPattern)))
                icons.Add(new OverlayLegendEntry(pattern, "", new OloEngine.Vector4(1, 0, 0, 1), "").Icon);
            ExpectEqual(Enum.GetValues(typeof(OloEngine.TerrainOverlayPattern)).Length, icons.Count, "a pattern shares its legend icon");
        }

        private sealed class PlacedThing : IBuildingView
        {
            public ulong Id { get; set; }
            public string Name { get; set; }
            public long BuildCost => 0;
            public ResortDate? Built { get; set; }
            public BuildingLifecycle? Lifecycle { get; set; } = BuildingLifecycle.Open;
            public BuildingClosures Closures { get; set; }
            public (int Opens, int Closes)? OperatingHours => null;
            public OloEngine.Vector3 Center => OloEngine.Vector3.Zero;
            public OloEngine.Vector3 Size => OloEngine.Vector3.Zero;
        }

        // A 40 x 10 m house, turned a quarter: straight down beside its old long side it is met, over its old end it is not.
        private static void ATurnedHouseIsPickedWhereItStands()
        {
            var size = new OloEngine.Vector3(40, 8, 10);
            var down = new OloEngine.Vector3(0, -1, 0);
            bool Met(float x, float z, double heading) =>
                KestrelHud.RayTurnedBox(new OloEngine.Vector3(100 + x, 50, 200 + z), down, new OloEngine.Vector3(100, 0, 200), size, (float)heading, out _);
            Expect(Met(17, 0, 0) && !Met(0, 17, 0), "an unturned house lies along X");
            Expect(!Met(17, 0, Math.PI / 2) && Met(0, 17, Math.PI / 2), "turned a quarter it lies along Z");
            // Its long axis points from (c, -s).
            Expect(Met(12, -12, Math.PI / 4) && !Met(12, 12, Math.PI / 4), "and it turns the way the building is drawn");
        }

        private static void AHeldKeyRepeatsOnlyAfterAPressOfItsOwn()
        {
            var turning = new HoldRepeat(0.3f, 0.15f);
            int Acts(int frames)
            {
                int acts = 0;
                for (int i = 0; i < frames; ++i)
                    acts += turning.Step(false, true, 0.01f) ? 1 : 0;
                return acts;
            }
            Expect(turning.Step(true, true, 0.01f), "a press acts at once");
            ExpectEqual(0, Acts(40), "and not again for a moment");
            ExpectEqual(2, Acts(30), "then every 0.15 seconds");
            turning.Release();
            ExpectEqual(0, Acts(100), "held on while the interface was away, it does nothing");
            turning.Step(false, false, 0.01f);
            Expect(turning.Step(true, true, 0.01f), "until it is pressed afresh");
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
            var clear = new WeatherView(WeatherKind.Clear, -6, new WeatherForecast(0.57f, -13, -2));
            string calm = HudFormat.Weather(clear.With(strongWind: false));
            ExpectEqual(HudFormat.Weather(clear), calm, "a calm day says nothing about the wind");
            ExpectEqual(calm.Replace(", tomorrow", ", strong wind, tomorrow"), HudFormat.Weather(clear.With(strongWind: true)), "wind that slows or stops a lift is named");
            Expect(calm.Contains(", tomorrow"), "and the forecast stays");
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
            var closedBuilding = new PlacedThing { Id = 42, Name = "Ticket Office", Lifecycle = BuildingLifecycle.Closed };
            InfoPanelContent buildingPanel = BuildingService.Describe(closedBuilding, InfoPanel.ForBuilding(closedBuilding), null);
            Expect(buildingPanel.Summary.Contains("Closed") && !buildingPanel.Summary.Contains("Test"), "a closed building panel mentions no test");
            ExpectEqual("On its test run, 1 min left", InfoPanel.TestStatus(60), "the clock owns the countdown");
            ExpectEqual("Test waits for the clock, 1 min left", InfoPanel.TestStatus(60, paused: true), "a paused lift test says it waits for the clock");
            ExpectEqual("The test is done: open it", InfoPanel.TestStatus(0), "open only when ready");
            ExpectEqual("The test is done: open it", InfoPanel.TestStatus(0, paused: true), "a finished test is ready even while paused");
            ExpectEqual("", ValleyWalk.Text(ValleyWalk.Way.NoCoach, 0), "no coach, no minutes");
            ExpectEqual("1 min on foot from the coach", ValleyWalk.Text(ValleyWalk.Way.OnFoot, 12), "a short walk is a minute");
            ExpectEqual("5 min on foot from the coach", ValleyWalk.Text(ValleyWalk.Way.OnFoot, 241), "minutes round up");
            ExpectEqual("16 min on foot from the coach: too far. Guests come here only by a run.", ValleyWalk.Text(ValleyWalk.Way.TooFar, 901), "too far to walk");
            ExpectEqual("Nobody walks up here. Guests come only by a run.", ValleyWalk.Text(ValleyWalk.Way.None, 0), "no way on foot");
            ExpectEqual("", ValleyWalk.NoGuests(ValleyWalk.Way.OnFoot, 900), "guests walk there");
            ExpectEqual("No guests: 16 min on foot from the coach, too far to walk", ValleyWalk.NoGuests(ValleyWalk.Way.TooFar, 901), "the first lift, too far away");
            ExpectEqual("No guests: nobody walks up here from the coach", ValleyWalk.NoGuests(ValleyWalk.Way.None, 0), "the first lift, on a slope");
            // A camera that looks along +Z, half a metre to each side and up at one metre: 90 degrees wide.
            var ahead = new Vector3(0, 0, 1);
            var edge = new Vector3(0.70710678f, 0, 0.70710678f);
            var top = new Vector3(0, 0.44721360f, 0.89442719f);
            Vector2 seen = ArrivalMarker.Seen(new Vector3(50, 25, 100), ahead, edge, top);
            Expect(Math.Abs(seen.X - 0.75f) < 0.001f && Math.Abs(seen.Y - 0.25f) < 0.001f, $"a place right of the middle and above it: {seen.X}, {seen.Y}");
            Vector2 canvas = new Vector2(1280, 720), plate = new Vector2(160, 40), low = new Vector2(75, 52), high = new Vector2(1269, 670);
            Vector2 on = ArrivalMarker.Place(new Vector2(0.5f, 0.5f), canvas, plate, low, high, out ArrivalMarker.Way way);
            Expect(way == ArrivalMarker.Way.Here && Math.Abs(on.X - 560) < 0.01f && Math.Abs(on.Y - 320) < 0.01f, "it stands on its place");
            // To each side, and where the camera passes over the place: a metre aside is still below, before and behind.
            foreach ((Vector3 At, ArrivalMarker.Way Way) place in new[] { (new Vector3(-200, 0, 100), ArrivalMarker.Way.Left), (new Vector3(200, 0, 100), ArrivalMarker.Way.Right),
                                                                          (new Vector3(0, 100, 100), ArrivalMarker.Way.Up), (new Vector3(0, -100, 100), ArrivalMarker.Way.Down),
                                                                          (new Vector3(1, -250, 0.001f), ArrivalMarker.Way.Down), (new Vector3(25, -250, -10), ArrivalMarker.Way.Down),
                                                                          (new Vector3(-25, -250, 10), ArrivalMarker.Way.Down), (new Vector3(0, -10, -100), ArrivalMarker.Way.Down),
                                                                          (new Vector3(400, -100, -100), ArrivalMarker.Way.Right), (new Vector3(-400, -100, -100), ArrivalMarker.Way.Left) })
            {
                on = ArrivalMarker.Place(ArrivalMarker.Seen(place.At, ahead, edge, top), canvas, plate, low, high, out way);
                ExpectEqual(place.Way, way, $"out of the picture it points the way: {place.At.X}, {place.At.Y}, {place.At.Z}");
                Expect(on.X >= low.X && on.Y >= low.Y && on.X + plate.X <= high.X && on.Y + plate.Y <= high.Y, "and stays in the room the HUD leaves");
            }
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
        private sealed class ClockOnly : IResortStateView, IResortProblems, IDemandView
        {
            /// <summary>What the module would list.</summary>
            public IReadOnlyList<ResortProblem> Wrong;
            public IReadOnlyList<ResortProblem> Problems => Wrong;
            /// <summary>What the module says of one thing.</summary>
            public readonly Dictionary<ulong, ResortProblem[]> Says = new Dictionary<ulong, ResortProblem[]>();
            public IReadOnlyList<ResortProblem> About(ulong construction) => Says.TryGetValue(construction, out ResortProblem[] it) ? it : Array.Empty<ResortProblem>();
            public readonly HashSet<ulong> LiftIds = new HashSet<ulong>(), PisteIds = new HashSet<ulong>();
            public bool IsLift(ulong building) => LiftIds.Contains(building);
            public bool IsPiste(ulong building) => PisteIds.Contains(building);
            public ulong ClosedReturn;
            public ulong ClosedReturnOf(ulong lift) => ClosedReturn;
            public DemandToday? Demand { get; set; }
            public ResortProblem? Nobody => NobodyComes.Today(this, this, this);
            public ResortCalendar Cal = new ResortCalendar(1950, 1, 1, 8 * 3600 + 30 * 60);
            public ulong NowSeconds;
            public string Refusal;
            public ResortDate Date => Cal.DateOf(NowSeconds);
            public bool ClockAvailable { get; set; } = true;
            public ulong Now => NowSeconds;
            public ResortCalendar? Calendar => ClockAvailable ? Cal : (ResortCalendar?)null;
            public WeatherView? Weather { get; set; }
            public long? Money { get; set; }
            public int? GuestCount;
            public readonly List<IBuildingView> Placed = new List<IBuildingView>();
            public int? Guests => GuestCount;
            public float? Rating => null;
            public SimSpeed Speed => SimSpeed.Paused;
            public bool Advancing { get; set; }
            public bool InSkiSeason { get; set; } = true;
            public ClockEvent? StoppedBy { get; set; }
            public uint StopCode { get; set; }
            public SimSpeed LastRunningSpeed => SimSpeed.Speed1;
            public SimSpeed MaxSpeed => SimSpeed.Speed5;
            public string StopReason => null;
            public string SpeedRefusal => null;
            public string AdvanceRefusal => Refusal;
            public uint DefaultStopMask => ClockEvents.Bit(ClockEvent.Alert) | ClockEvents.Bit(ClockEvent.SkiSeasonOpen);
            public IReadOnlyList<ILiftView> Lifts { get; set; }
            public IReadOnlyList<ResortNotification> Notifications => null;
            public ILiftView FindLift(int id) => null;
            public IReadOnlyList<IBuildingView> Buildings => Placed;
            public IBuildingView FindBuilding(ulong id) => Placed.Find(thing => thing.Id == id);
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
            ExpectEqual(ClockEvents.Bit(ClockEvent.Alert), dialog.StopMask, "of the clock's default stop conditions it takes those it shows");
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
            dialog.StepDate(6, 0, 0);
            dialog.Submit(view, commands);
            ExpectEqual(38 * day + morning, commands.Advances[2].Target, "a date is its morning");
            dialog.Select(AdvanceTarget.NextMorning);

            dialog.Open(view);
            dialog.Select(AdvanceTarget.SeasonOpening);
            dialog.Submit(view, commands);
            ExpectEqual(0ul, commands.Advances[3].Target, "the season target is the clock's own opening event, not a date");
            Expect((commands.Advances[3].StopMask & ClockEvents.Bit(ClockEvent.SkiSeasonOpen)) != 0, "the opening event ends it");
            Expect((commands.Advances[3].StopMask & ClockEvents.Bit(ClockEvent.Alert)) != 0, "the ticked conditions still apply");

            dialog.Open(view);
            ExpectEqual("Thu 2 Feb 1950", dialog.ChosenDateText(), "the chosen date starts at tomorrow");
            dialog.StepDate(0, 1, 0);
            dialog.StepDate(0, 0, 1);
            dialog.StepDate(-1, 0, 0);
            ExpectEqual(AdvanceTarget.ChosenDate, dialog.Target, "changing the date chooses the date target");
            ExpectEqual("Thu 1 Mar 1951", dialog.ChosenDateText(), "month, year and day steps move the date");
            dialog.Submit(view, commands);
            ulong expected = view.Cal.SecondsOf(1951, 3, 1, (int)morning).Value;
            ExpectEqual(expected, commands.Advances[4].Target, "a chosen date is that morning on the clock's calendar");
            ExpectEqual(new ResortDate(1951, 3, 1, (int)(morning / 60)).Day, view.Cal.DateOf(expected).Day, "and converts back");
            dialog.Open(view);
            ExpectEqual("Thu 1 Mar 1951", dialog.ChosenDateText(), "a chosen date still ahead stays chosen on reopen");

            dialog.Select(AdvanceTarget.NextMorning);
            dialog.Open(view);
            ExpectEqual("Thu 2 Feb 1950", dialog.ChosenDateText(), "with another target the date starts at tomorrow again");
            dialog.StepDate(0, 1, 0);
            dialog.StepDate(31, 0, 0);
            ExpectEqual("Sun 2 Apr 1950", dialog.ChosenDateText(), "a month step from 2 Feb, then 31 days on");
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
            ExpectEqual("Mon 1 Jan 1", first.ChosenDateText(), "a day step before 1 January 1 is refused");
            first.StepDate(1, 0, 0);
            ExpectEqual("Tue 2 Jan 1", first.ChosenDateText(), "and the date steps on afterwards");

            view.ClockAvailable = false;
            dialog.Select(AdvanceTarget.NextMorning);
            Expect(!dialog.Submit(view, commands), "no clock, no advance");
            ExpectEqual("Cannot advance: the clock is unavailable", dialog.StatusText(view), "said in words");
        }

        // The season opens at midnight. Both targets of a new game go on from there, one command after
        // another, to a morning on which the lifts open.
        private static void TheOpeningDayAndTheFirstRunAreReachedInTheMorning()
        {
            const ulong day = ResortCalendar.SecondsPerDay;
            const ulong morning = 8 * 3600 + 30 * 60;
            var view = new ClockOnly { NowSeconds = 8 * 3600, InSkiSeason = false };
            var dialog = new AdvanceDialog();
            var commands = new RecordingCommands();
            void Stop(ulong at, ClockEvent by)
            {
                view.Advancing = true;
                ExpectEqual(null, dialog.Follow(view, commands, false), "nothing follows while it runs");
                view.Advancing = false;
                view.NowSeconds = at;
                view.StoppedBy = by;
                ExpectEqual(null, dialog.Follow(view, commands, false), "the snow's report comes a frame later");
            }

            dialog.Open(view);
            ExpectEqual(AdvanceTarget.SeasonOpening, dialog.Target, "before the season its opening is offered first");
            dialog.Submit(view, commands);
            ExpectEqual(null, dialog.Follow(view, commands, false), "the command is not applied yet");
            Stop(44 * day, ClockEvent.SkiSeasonOpen);
            ExpectEqual(null, dialog.Follow(view, commands, false), "midnight is not the opening day's morning");
            ExpectEqual(2, commands.Advances.Count, "it goes on by itself");
            Expect((commands.Advances[1].StopMask & ClockEvents.Bit(ClockEvent.LiftsOpen)) != 0, "until the lifts open");
            Stop(44 * day + morning, ClockEvent.LiftsOpen);
            ExpectEqual(AdvanceTarget.SeasonOpening, dialog.Follow(view, commands, false), "and is there in the morning");
            Expect(!dialog.IsUnderWay, "and done");

            view.InSkiSeason = true;
            var fresh = new AdvanceDialog();
            fresh.Open(view);
            ExpectEqual(AdvanceTarget.NextMorning, fresh.Target, "in the season the next morning is offered first");

            commands.Advances.Clear();
            dialog.Open(view);
            dialog.Select(AdvanceTarget.FirstRun);
            Expect(!dialog.Submit(view, commands, runOpened: false), "without an open piste there is nothing to wait for");
            ExpectEqual("Cannot advance: no piste is open yet. Build one and open it", dialog.StatusText(view), "and it says so");
            Expect(dialog.Submit(view, commands), "with one it goes");
            Stop(45 * day + morning, ClockEvent.LiftsOpen);
            ExpectEqual(null, dialog.Follow(view, commands, false), "no snow yet");
            ExpectEqual(2, commands.Advances.Count, "so on to the next morning");
            Stop(46 * day + morning, ClockEvent.LiftsOpen);
            ExpectEqual(AdvanceTarget.FirstRun, dialog.Follow(view, commands, true), "a run has enough snow");
            ExpectEqual(2, commands.Advances.Count, "and no command follows");

            dialog.Open(view);
            dialog.Submit(view, commands);
            Stop(46 * day + morning + 3600, ClockEvent.Alert);
            ExpectEqual(null, dialog.Follow(view, commands, false), "an alert ends the way there");
            Expect(!dialog.IsUnderWay, "for good");
            ExpectEqual(3, commands.Advances.Count, "nothing follows an alert");

            // A run that gets its snow during a day ends the way there at once, whatever the player ticked.
            dialog.Open(view);
            if (dialog.IsStopTicked(ClockEvent.Alert))
                dialog.Toggle(ClockEvent.Alert);
            dialog.Submit(view, commands);
            Expect((commands.Advances[3].StopMask & ClockEvents.Bit(ClockEvent.Alert)) != 0, "the first look waits for the snow's alert");
            Stop(47 * day + morning, ClockEvent.LiftsOpen);
            ExpectEqual(null, dialog.Follow(view, commands, false), "no snow in the morning");
            Expect((commands.Advances[4].StopMask & ClockEvents.Bit(ClockEvent.Alert)) != 0, "and so does every further one");
            Stop(47 * day + 9 * 3600, ClockEvent.Alert);
            ExpectEqual(null, dialog.Follow(view, commands, false), "another alert, which the player does not stop for");
            ExpectEqual(6, commands.Advances.Count, "so it goes on");
            Stop(47 * day + 9 * 3600 + 60, ClockEvent.Alert);
            ExpectEqual(null, dialog.Follow(view, commands, true), "also with snow on the run: at night or before the season nobody can ski on it");
            ExpectEqual(7, commands.Advances.Count, "and goes on");
            view.StopCode = ClockEvents.FirstRunOpen;
            Stop(47 * day + 10 * 3600, ClockEvent.Alert);
            ExpectEqual(AdvanceTarget.FirstRun, dialog.Follow(view, commands, true), "at ten the run opens, and the clock stands");
            ExpectEqual(7, commands.Advances.Count, "it does not go on to the next morning");
            dialog.Open(view);
            Expect(!dialog.Submit(view, commands, runHasSnow: true), "there is nothing to wait for any more");
            ExpectEqual("Cannot advance: a piste has enough snow already", dialog.StatusText(view), "and it says so");
            Expect(AdvanceDialog.FirstRunNews(FirstRun.Held).EndsWith("once the patrol has swept it") && AdvanceDialog.FirstRunNews(FirstRun.Open).EndsWith("and is open") &&
                   AdvanceDialog.FirstRunNews(FirstRun.Snow).EndsWith("enough snow"),
                   "the feed calls no run open that the patrol still keeps shut");
            // A swept run behind another one that waits is not the one to be swept (#2352).
            FirstRun With(params uint[] causes) => NativeResort.StateOf(Array.ConvertAll(causes, cause => new ResortProblem(ProblemLevel.Expected, "", "", "", -1, 7, 0, cause, new[] { 7UL })));
            Expect(With() == FirstRun.Open && With(ProblemList.SweepPending) == FirstRun.Held && With(ProblemList.WayHeld) == FirstRun.WayHeld && With(ProblemList.NoReturn, ProblemList.WayHeld) == FirstRun.Snow,
                   "each state of a run with snow");
            Expect(FirstRun.Open > FirstRun.Held && FirstRun.Held > FirstRun.WayHeld && FirstRun.WayHeld > FirstRun.Snow, "the best one is told");
            ExpectEqual("A run has enough snow: guests can use it once the patrol has swept the way there and back", AdvanceDialog.FirstRunNews(FirstRun.WayHeld), "and what is really missing");
            ExpectEqual("a run has enough snow", ClockEvents.Cause((uint)ClockEvent.Alert, ClockEvents.FirstRunOpen), "and says why");

            // The box as it stood when the search began decides, not one changed since without a new Go.
            view.StopCode = 1751;
            foreach (bool stopForAlerts in new[] { true, false })
            {
                dialog.Open(view);
                if (dialog.IsStopTicked(ClockEvent.Alert) != stopForAlerts)
                    dialog.Toggle(ClockEvent.Alert);
                commands.Advances.Clear();
                Expect(dialog.Submit(view, commands), "the search begins");
                dialog.Open(view);
                dialog.Toggle(ClockEvent.Alert);
                dialog.Toggle(ClockEvent.Month);
                dialog.Close();
                Stop(view.NowSeconds + 3600, ClockEvent.Alert);
                ExpectEqual(null, dialog.Follow(view, commands, false), "an alert that opens no run");
                ExpectEqual(!stopForAlerts, dialog.IsUnderWay, "it ends the search only if the player had asked for that");
                ExpectEqual(stopForAlerts ? 1 : 2, commands.Advances.Count, "and else goes on");
                if (!stopForAlerts)
                    ExpectEqual(commands.Advances[0].StopMask, commands.Advances[1].StopMask, "with the same stop conditions");
                dialog.Toggle(ClockEvent.Month);
            }
            ExpectEqual("resort alert", ClockEvents.Cause((uint)ClockEvent.Alert, 1751), "another alert keeps its name");
        }

        private static void TheGoalsSayWhatToReachAndCountIt()
        {
            string Lines(GoalsState state)
            {
                var text = new List<string>();
                foreach (Goal goal in state.Goals)
                    text.Add($"{goal.Text} {goal.Count}".Trim());
                return string.Join("; ", text);
            }
            ExpectEqual("Build a lift 0/1", Lines(new GoalsState(GoalStep.BuildLift)), "a new game shows one goal");
            ExpectEqual("Build a piste and open it 0/1; Test the lift 0/1", Lines(new GoalsState(GoalStep.OpenLiftAndPiste)), "then two");
            ExpectEqual("Build a piste and open it 1/1; Test the lift 0/1", Lines(new GoalsState(GoalStep.OpenLiftAndPiste, pisteOpen: true)),
                        "each with its own count");
            ExpectEqual("Build a ticket office 0/1", Lines(new GoalsState(GoalStep.TicketOffice)), "then the ticket office");
            ExpectEqual("Advance to the start of the season", Lines(new GoalsState(GoalStep.SeasonStart)), "which has nothing to count");
            ExpectEqual("Give your guests something to eat 0/1", Lines(new GoalsState(GoalStep.FeedGuests)), "then the last one");
            ExpectEqual("", Lines(GoalsState.None), "and then none");
            Expect(!new GoalsState(GoalStep.BuildLift, folded: true).Equals(new GoalsState(GoalStep.BuildLift)), "folding the list up is a change to show");

            var view = new ClockOnly { InSkiSeason = false, NowSeconds = 8 * 3600 };
            var events = new ResortEvents();
            for (int look = 0; look < 3; ++look)
                events.Update(view, new List<ResortProblem>());
            ExpectEqual(0, events.All.Count, "a new game starts without a text about its first steps");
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
            ExpectEqual(LiftStatus.Stopped, LiftCauses.Status(LiftOperation.Stopped, LiftCause.Wind), "strong wind stops it");
            ExpectEqual("Gusts of 72 km/h across the line.", LiftCauses.Describe(LiftOperation.Stopped, LiftCause.Wind, 72), "and it says how strong");
            ExpectEqual("Slower in gusts of 55 km/h across the line.", LiftCauses.Describe(LiftOperation.Running, LiftCause.None, 55), "less wind slows it");
            Expect(LiftCauses.Describe(LiftOperation.Running, LiftCause.None) == null, "and a lift in no wind says nothing");
            ExpectEqual("", LiftTool.WindNote(-1), "no weather, no words about it");
            ExpectEqual("Sheltered: the wind hardly ever stops it", LiftTool.WindNote(0.4f), "a sheltered line");
            ExpectEqual("The wind stops it on about 1 day a winter", LiftTool.WindNote(1.2f), "one day");
            ExpectEqual("The wind stops it on about 1 day a winter", LiftTool.WindNote(0.5f), "half a day is not none");
            ExpectEqual("The wind stops it on about 12 days a winter", LiftTool.WindNote(11.6f, 14), "an open ridge");
            ExpectEqual("The wind stops it on about 7 days a winter, up to 14 in a windy one", LiftTool.WindNote(6.8f, 14), "one with a wide spread");
            ExpectEqual("No lifts built yet", HudFormat.LiftOperations(new List<ILiftView>()), "an empty lift list is a fact, not unavailable");

            var resort = new PlaceholderResort(() => 0);
            ILiftView chair = resort.FindLift(PlaceholderResort.ChairId);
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
            public bool QueueTooLong => false;
        }

        private static void AQueueIsExplainedWithSharesThatAddUp()
        {
            ExpectEqual("34,33,33", string.Join(",", LiftQueueCard.Percentages(1, 1, 1)), "three equal shares add up to 100");
            ExpectEqual("62,28,10", string.Join(",", LiftQueueCard.Percentages(74, 34, 12)), "shares of a real queue");
            ExpectEqual("0,0,0", string.Join(",", LiftQueueCard.Percentages(0, 0, 0)), "an empty queue has no shares");
            ExpectEqual("0,100,0", string.Join(",", LiftQueueCard.Percentages(0, 9, 0)), "one skill is all of it");
            string words = LiftQueueCard.Explanation(new Queue
            {
                QueueCause = "At its limit of 600 an hour: 75 joined in the last 5 min, 50 boarded.",
                QueueRemedy = "A second lift here, a type that carries more, or a run to another lift."
            });
            ExpectEqual("At its limit of 600 an hour: 75 joined in the last 5 min, 50 boarded.\nHelps: A second lift here, a type that carries more, or a run to another lift.",
                        words, "the cause, then what helps, nothing dropped");
            ExpectEqual("Nobody is waiting.", LiftQueueCard.Explanation(new Queue { QueueCause = "Nobody is waiting.", QueueRemedy = "" }), "nothing to fix, nothing offered");
            // Counted out in figures (#2095): 112 guests at four a figure, two thirds of them within the
            // ten minutes guests accept when the wait is fifteen.
            ExpectEqual((4, 19, 9), LiftQueueCard.Count(112, 15, 10), "112 waiting 15 min");
            ExpectEqual((1, 12, 0), LiftQueueCard.Count(12, 3, 10), "a short queue is one figure each");
            ExpectEqual((1, 0, 0), LiftQueueCard.Count(0, 0, 10), "nobody waits, nobody stands there");
            foreach (int waiting in new[] { 1, 29, 30, 31, 61, 199, 312, 999, 5000, 123456 })
            {
                var (per, within, past) = LiftQueueCard.Count(waiting, 24, 10);
                Expect(within + past <= LiftQueueCard.MostFigures && (within + past) * per >= waiting && (within + past - 1) * per < waiting,
                       $"{waiting} guests: {within + past} figures of {per}");
            }
        }

        private sealed class ProblemLift : ILiftView, ILiftQueueView, IOperatorCoverage
        {
            public int Id { get; set; }
            public string Name { get; set; }
            public string TypeName => "T-bar";
            public LiftKind Kind => LiftKind.TBar;
            public int CapacityPerHour => 900;
            public int LengthM => 400;
            public int VerticalM => 120;
            public int? BuiltYear => null;
            public LiftStatus Status { get; set; }
            public string StatusCause { get; set; }
            public int RidersPerHour => 0;
            public int QueueLength { get; set; }
            public int WaitMinutes { get; set; }
            public float? Condition => null;
            public long? RevenueToday => null;
            public long? RunningCostToday => null;
            public long? OperatingCostPerDay => null;
            public int? Staff => 0;
            public float? PowerKilowatts => null;
            public ulong LineId => (ulong)Id;
            public int Beginners => 0;
            public int Intermediates => QueueLength;
            public int Experts => 0;
            public int OnTheirWay => 0;
            public string QueueCause { get; set; }
            public string QueueRemedy { get; set; }
            public bool QueueTooLong => false;
            public ulong ConstructionObject { get; set; }
            public uint OperatorLimit => 0;
            public uint Hired => 0;
            public uint OnDuty => 0;
            public long HourlyWage => 0;
            public bool FixtureStaffing => false;
        }

        // Every part a form cuts, in every theme with one: usable numbers, and an ink that reads at 4.5:1
        // on the plate at rest, under the pointer, pressed and out of use (#2095).
        private static void EveryPartOfAFormIsCutAndReads()
        {
            foreach (KestrelTheme theme in KestrelThemePresets.All)
            {
                if (theme.Form == KestrelForm.Instrument)
                    continue;
                foreach (UiPart part in Enum.GetValues(typeof(UiPart)))
                {
                    PartShape shape = KestrelForms.Shape(theme.Form, part);
                    Expect(Enum.IsDefined(typeof(OloEngine.UIOutline), shape.Outline) && shape.Rim >= 0 && shape.Rim < 12 && shape.Depth >= 0 &&
                           shape.Sheen >= 0 && shape.Sheen <= 1 && shape.LineInset >= 0 && shape.Size > -1, $"{theme.Key} {part} is cut within its plate");
                }
                var pressable = new[] { UiPart.Arm, UiPart.Disc, UiPart.Button, UiPart.Tab, UiPart.Row, UiPart.Order, UiPart.Trial };
                foreach (UiPart part in Enum.GetValues(typeof(UiPart)))
                {
                    foreach (UiPaint paint in Enum.GetValues(typeof(UiPaint)))
                    {
                        PartPaint p = KestrelForms.Paint(theme, part, paint);
                        // A clear part shows the board it stands on. A gradient from the middle keeps its ink there.
                        bool across = p.HasEnd && !KestrelForms.Shape(theme.Form, part).Radial;
                        foreach (OloEngine.Vector4 fill in new[] { p.Fill, p.Hover, p.Pressed, across ? p.End : p.Fill })
                        {
                            float ratio = KestrelStyle.ContrastRatio(p.Ink, KestrelStyle.CompositeOver(fill, theme.Surface));
                            Expect(ratio >= 4.5f, $"{theme.Key} {part} {paint}: ink at {ratio:0.00}:1");
                        }
                        if (Array.IndexOf(pressable, part) >= 0 && (paint == UiPaint.Plain || paint == UiPaint.Main))
                            Expect(!p.Fill.Equals(p.Hover), $"{theme.Key} {part} {paint} answers the pointer");
                    }
                }
            }
        }

        private static void TheLegendsNotesTakeTheRoomThePanelLeaves()
        {
            const float above = 30 + 7 * 18 + 6;
            float line = KestrelChrome.SmallType * 1.36f;
            ExpectEqual(KestrelBuildDock.NoteLines, KestrelBuildDock.NoteRoom(above, 0, 720, line), "no panel above: the full notes");
            int room = KestrelBuildDock.NoteRoom(above, 440, 720, line);
            Expect(room >= 1 && room < KestrelBuildDock.NoteLines, $"a long lift panel leaves fewer note lines: {room}");
            Expect(440 + KestrelStyle.PanelGap + above + room * line + 10 + HudLayout.Margin <= 720, "the legend ends below the panel");
            ExpectEqual(1, KestrelBuildDock.NoteRoom(3 * above, 440, 720, 3 * line), "at a large text size at least one line, and the legend scrolls");
            ExpectEqual(4, KestrelBuildDock.PagesFor(13, 4), "the pages follow the room");
            ExpectEqual("e", string.Join(",", KestrelBuildDock.NotesPage(new List<string> { "a", "b", "c", "d", "e" }, 1, 4)), "the last page holds the rest");
        }

        private static void AClickMeansTheRowThatWasPressed()
        {
            var rows = new RowClicks<int>(2);
            Expect(rows.Note(0, true, false, false, 7) == null, "a press is no click");
            Expect(rows.Note(0, true, false, false, 9) == null, "another item moves into the row while the button is down");
            Expect(rows.Note(0, false, false, true, 9) == 7, "the click is the pressed item's");
            rows.Note(0, true, false, false, 9);
            Expect(rows.Note(0, false, false, true, 9) == 9, "the next click is the row's new item's");
            rows.Note(0, true, false, false, 7);
            rows.Note(0, false, true, false, 9);
            rows.Note(0, true, false, false, 9);
            Expect(rows.Note(0, false, false, true, 9) == 7, "leaving the button and coming back is still the same press");
            rows.Note(1, true, false, false, null);
            Expect(rows.Note(1, false, false, true, 9) == null, "a row that was empty when pressed gives nothing");

            // A message's cross lies on its line. Message 7 is pressed on the cross and 9 moves into its place.
            var lines = new RowClicks<int>(1);
            var onCross = new bool[1];
            (int? Dismissed, int? Opened) Press(bool cross, bool line, bool down, bool closes, bool opens, int shown) =>
                MessagesPanel.Press(lines, onCross, 0, cross, line, down, closes, opens, shown);
            Press(true, false, true, false, false, 7);
            Press(true, true, true, false, false, 9);
            Expect(Press(false, false, false, true, true, 9) == (7, null), "the cross clears the message it was pressed on and opens none");
            Press(true, false, true, false, false, 7);
            Press(false, true, true, false, false, 9);
            Expect(Press(false, false, false, false, true, 9) == (null, null), "begun on the cross and let go beside it does nothing");
            Press(false, true, true, false, false, 7);
            Press(false, true, true, false, false, 9);
            Expect(Press(false, false, false, false, true, 9) == (null, 7), "beside the cross it opens the message that was pressed");
        }

        private static void AdvanceStopConditionsAndRefusalsAreInWords()
        {
            var view = new ClockOnly();
            var dialog = new AdvanceDialog();
            dialog.Open(view);
            Expect(dialog.IsTicked(AdvanceStop.Serious) && dialog.IsTicked(AdvanceStop.MoneyFloor) && !dialog.IsTicked(AdvanceStop.MonthEnd), "what is ticked at first");
            dialog.Tick(AdvanceStop.MonthEnd);
            Expect(dialog.IsStopTicked(ClockEvent.MonthEnd), "a tick is the clock's own event");
            dialog.Close();
            dialog.Open(view);
            Expect(dialog.IsTicked(AdvanceStop.MonthEnd), "reopening keeps the player's stop conditions");
            ExpectEqual("", dialog.StatusText(view), "nothing is in the way");
            for (var c = ClockEvent.Year; c < ClockEvent.Count; ++c)
                Expect(ClockEvents.Cause((uint)c) != "clock event", $"{c} has a cause in words");

            view.Refusal = "the target, simulated second 0, is not in the future: the clock is at 60";
            dialog.Open(view);
            ExpectEqual("Advance refused: the target, simulated second 0, is not in the future: the clock is at 60",
                        dialog.StatusText(view), "the clock's refusal is shown with its reason");
            dialog.Select(AdvanceTarget.SeasonOpening);
            ExpectEqual("", dialog.StatusText(view), "once the player changes the plan, the old refusal is history");
            ExpectEqual("Advance refused: the target, simulated second 0, is not in the future: the clock is at 60",
                        HudFormat.AdvanceRefusal(view), "and in the feed after the dialog closed");
        }

        // Each choice says where it leads (#2288), from what the game knows and never as a promise.
        private static void EveryAdvanceSaysWhereItLeads()
        {
            const ulong day = ResortCalendar.SecondsPerDay;
            var view = new ClockOnly { Cal = new ResortCalendar(1950, 11, 1, 8 * 3600 + 30 * 60), NowSeconds = 10 * 3600, InSkiSeason = false, Money = 1_864_000 };
            var dialog = new AdvanceDialog();
            dialog.Open(view);
            string Note(AdvanceTarget target, bool opened = true, bool snow = false, int? days = 59, int? lacks = 14, long? daily = null) =>
                dialog.TargetNote(target, view, new AdvanceOutlook(opened, snow, days, lacks, daily));
            ExpectEqual("Tomorrow morning", AdvanceDialog.TargetLabel(AdvanceTarget.NextMorning, view), "after the lifts have opened");
            ExpectEqual("Thu 2 Nov, 08:30", Note(AdvanceTarget.NextMorning), "its day and hour");
            ExpectEqual("Fri 15 Dec, in 44 days", Note(AdvanceTarget.SeasonOpening), "the opening day");
            ExpectEqual("Go to 15 Dec", dialog.GoText(view), "and the button says it, too");
            ExpectEqual("around 30 Dec, it needs 14 cm more snow", Note(AdvanceTarget.FirstRun), "an estimate, and why");
            ExpectEqual("rarely this season, it needs 14 cm more snow", Note(AdvanceTarget.FirstRun, days: null), "or that it seldom happens");
            ExpectEqual("Build a piste and open it first", Note(AdvanceTarget.FirstRun, opened: false), "what is missing");
            Expect(!AdvanceDialog.IsPossible(AdvanceTarget.FirstRun, new AdvanceOutlook(false, false, null, null, null), false), "and then it cannot be chosen");
            ExpectEqual("around 15 Dec, when the season starts", Note(AdvanceTarget.FirstRun, snow: true), "with the snow there it waits for the opening day");
            Expect(AdvanceDialog.IsPossible(AdvanceTarget.FirstRun, new AdvanceOutlook(true, true, null, null, null), false), "and can be chosen");
            ExpectEqual(2_000_000L, dialog.Goal, "a round amount above the funds is offered");
            ExpectEqual("first income after 15 Dec", Note(AdvanceTarget.Money), "before the season");

            view.InSkiSeason = true;
            view.NowSeconds = 60 * day + 10 * 3600; // 31 December
            ExpectEqual("One has enough snow already", Note(AdvanceTarget.FirstRun, snow: true), "in the season there is nothing to wait for");
            dialog.SetGoal(2_500_000);
            ExpectEqual(AdvanceTarget.Money, dialog.Target, "typing an amount chooses it");
            ExpectEqual("probably around 6 Jan", Note(AdvanceTarget.Money, daily: 106_000), "six days at what the last ones brought");
            ExpectEqual("probably not: the last days brought no money", Note(AdvanceTarget.Money, daily: -500), "said before it starts");
            ExpectEqual("probably not before the season ends", Note(AdvanceTarget.Money, daily: 1_000), "nor in time");
            ExpectEqual("a date can be guessed after your first open day", Note(AdvanceTarget.Money), "nothing is known yet");
            view.NowSeconds = 60 * day + 6 * 3600;
            ExpectEqual("This morning", AdvanceDialog.TargetLabel(AdvanceTarget.NextMorning, view), "before the lifts open it is today's");
            view.NowSeconds = 44 * day + 6 * 3600; // 15 December, before the lifts open: the season has begun at midnight
            ExpectEqual("Sat 15 Dec 1951, in 365 days", Note(AdvanceTarget.SeasonOpening), "the next season is a year away, not this morning");

            bool untouched = true;
            ExpectEqual("Bär", NameField.Apply("", "Lift #1", "Bär", ref untouched, out char end), "what is typed takes the old name's place");
            ExpectEqual("Bä", NameField.Apply("Bär", "Lift #1", "\b", ref untouched, out end), "and backspace works on it");
            untouched = true;
            ExpectEqual("Lift #", NameField.Apply("", "Lift #1", "\b", ref untouched, out end), "backspace first takes the old name up");
            ExpectEqual(32, NameField.Apply("Lift #", "Lift #1", new string('x', 50), ref untouched, out end).Length, "no more than signs and lists hold");
            Expect(NameField.Accepted("  ", "Lift #1") == null && NameField.Accepted("Lift #1", "Lift #1") == null, "no name keeps the old one");
            ExpectEqual("Bär 2", NameField.Accepted(" Bär 2 ", "Lift #1"), "without the spaces around it");

            ExpectEqual("25", AmountField.Apply("2", "5x-", out char finish), "only digits are taken");
            ExpectEqual('\0', finish, "and it goes on");
            ExpectEqual("2", AmountField.Apply("25", "\b\r", out finish), "backspace takes one away");
            ExpectEqual('\r', finish, "Enter keeps it");
            ExpectEqual("12345678", AmountField.Apply("", "1234567890", out _), "no more than the field holds");
            Expect(AmountField.Amount("") == null && AmountField.Amount("25000") == 2_500_000, "nothing typed changes nothing");
        }

        // The owner, 2026-12-26 (#2179): one page at the season's end, in figures and short lines.
        private static void TheSeasonsPageSaysHowItWentAndWhatTheSummerCosts()
        {
            var calendar = new ResortCalendar(1950, 11, 1, 8 * 3600 + 30 * 60);
            SeasonReport good = SeasonReport.Sample(calendar, false), poor = SeasonReport.Sample(calendar, true);
            ExpectEqual("Winter 1950/51", good.Title(calendar), "which winter");
            ExpectEqual("15 December to 14 April", good.Subtitle(calendar), "its first and its last day");
            List<SeasonLine> lines = good.Lines(calendar);
            ExpectEqual("Guests|Best day|Worst day|Rating|Built", string.Join("|", lines.ConvertAll(line => line.Name)), "what it counts");
            ExpectEqual("18,460|+1,312 on 17 February|-418 on 9 January|3.4 (first rating 2.9 on 20 December)|2 lifts, 3 pistes, 1 building for 84,050",
                        string.Join("|", lines.ConvertAll(line => line.Text)), "and what it says");
            ExpectEqual("2.1 (2.9 before the season)", poor.Lines(calendar)[3].Text, "a later winter begins with a rating");
            ExpectEqual("None|None|None|Rating|None", string.Join("|", lines.ConvertAll(line => line.Opens.ToString())), "only a line that has more to show opens");
            string Table(SeasonReport report, long? money, out string helps) =>
                string.Join("|", report.UntilNextWinter(calendar, money, out helps).ConvertAll(line => $"{line.Name}: {line.Text}"));
            ExpectEqual("Money now: 11,736|Loan until 15 December: -1,560|Left for building: 10,176", Table(good, 1_173_600, out string helps), "what the summer leaves");
            Expect(helps == null, "and nothing to warn of");
            ExpectEqual(SeasonDetail.Loans, good.UntilNextWinter(calendar, 0, out _)[1].Opens, "the loan leads to the loans");
            ExpectEqual("Money now: 3,000|Loan until 15 December: -21,240|Snow guns and groomers: when they work|Left for building: -18,240", Table(poor, 300_000, out helps), "a loan it cannot pay is seen before the player goes on");
            ExpectEqual("Helps: a new loan before you advance.", helps, "with what helps");
            poor.LoansUntilOpening = 0;
            poor.SnowWork = false;
            ExpectEqual("Money now: 100|Loan until 15 December: none|Left for building: 100", Table(poor, 10_000, out helps), "without a loan nothing is due");
            Expect(helps == null, "and there is nothing to warn of");
            ExpectEqual("Money now: unavailable|Loan until 15 December: none", Table(poor, null, out helps), "no figure is made up");
            poor.Days = 81;
            ExpectEqual("15 December to 14 April. Only its last 81 days are known", poor.Subtitle(calendar), "totals of a part say that they are");
            poor.Rating = null;
            poor.Lifts = poor.Pistes = poor.Buildings = 0;
            ExpectEqual("Guests|Best day|Worst day|Built", string.Join("|", poor.Lines(calendar).ConvertAll(line => line.Name)), "what is not known is left out");
            ExpectEqual("Nothing new", poor.Lines(calendar)[3].Text, "nothing was built");
        }

        private static void FromTheSeasonsPageToTheAutumnOrTheFirstSnow()
        {
            const ulong day = ResortCalendar.SecondsPerDay, morning = 8 * 3600 + 30 * 60, end = 165 * day; // 15 April 1951
            uint close = ClockEvents.Bit(ClockEvent.SkiSeasonClose);
            var view = new ClockOnly { Cal = new ResortCalendar(1950, 11, 1, (int)morning), NowSeconds = end - 6 * 3600, Money = 1_000_000 };
            var commands = new RecordingCommands();
            var dialog = new AdvanceDialog();

            // An advance that would cross the season's end stops there; one that would not names no such stop.
            dialog.Open(view);
            dialog.Submit(view, commands);
            Expect((commands.Advances[0].StopMask & close) != 0, "the last evening's next morning is after the end");
            view.NowSeconds -= day;
            dialog.Open(view);
            dialog.Submit(view, commands);
            Expect((commands.Advances[1].StopMask & close) == 0, "the morning before is not");
            view.NowSeconds = 9 * 3600;
            view.InSkiSeason = false;
            dialog.Open(view);
            dialog.StepDate(170, 0, 0);
            dialog.Submit(view, commands);
            Expect((commands.Advances[2].StopMask & close) != 0, "a date after the season, chosen before it began, stops at its end, too");

            // Without the money to watch it is one command.
            view.NowSeconds = end;
            view.InSkiSeason = false;
            view.StoppedBy = ClockEvent.SkiSeasonClose;
            dialog = new AdvanceDialog();
            dialog.Open(view);
            dialog.Tick(AdvanceStop.MoneyFloor);
            dialog.Select(AdvanceTarget.Money);
            commands.Advances.Clear();
            Expect(dialog.Go(view, commands, AdvanceTarget.Autumn), "it goes");
            ExpectEqual(365 * day + morning, commands.Advances[0].Target, "to the morning of 1 November");
            ExpectEqual(AdvanceTarget.Money, dialog.Target, "the panel keeps what the player chose there");
            Expect(!dialog.IsOpen && !dialog.IsUnderWay, "and nothing follows");

            AdvanceTarget? Arrive(ulong at)
            {
                view.Advancing = true;
                dialog.Follow(view, commands, false);
                view.Advancing = false;
                view.StoppedBy = null;
                view.NowSeconds = at;
                ExpectEqual(null, dialog.Follow(view, commands, false), "one more frame for the weather");
                return dialog.Follow(view, commands, false);
            }
            commands.Advances.Clear();
            view.Weather = new WeatherView(WeatherKind.Rain, 6, null);
            dialog.Go(view, commands, AdvanceTarget.FirstSnow);
            ExpectEqual(334 * day + morning, commands.Advances[0].Target, "straight to the morning of 1 October");
            Expect((commands.Advances[0].StopMask & ClockEvents.Bit(ClockEvent.SkiSeasonOpen)) != 0, "and never past the opening");
            ExpectEqual(null, Arrive(334 * day + morning), "rain");
            ExpectEqual(335 * day + morning, commands.Advances[1].Target, "so on to the next morning");
            view.Weather = new WeatherView(WeatherKind.Snowfall, -2, null);
            ExpectEqual(AdvanceTarget.FirstSnow, Arrive(335 * day + morning), "it snows");
            Expect(!dialog.IsUnderWay && commands.Advances.Count == 2, "there");

            // A floor under the money is watched on the way to the snow, too.
            commands.Advances.Clear();
            view.NowSeconds = 334 * day + 6 * 3600;
            view.Weather = new WeatherView(WeatherKind.Clear, 6, null);
            dialog.Tick(AdvanceStop.MoneyFloor);
            dialog.Go(view, commands, AdvanceTarget.FirstSnow);
            ExpectEqual(null, Arrive(334 * day + morning), "no snow");
            ExpectEqual(334 * day + AdvanceDialog.EveningSecond, commands.Advances[1].Target, "the evening comes before the next morning");
            ExpectEqual(null, Arrive(334 * day + AdvanceDialog.EveningSecond), "nothing wrong");
            ExpectEqual(335 * day + morning, commands.Advances[2].Target, "then the morning");
            dialog.Tick(AdvanceStop.MoneyFloor);

            // And over the summer, too: once a week.
            commands.Advances.Clear();
            view.NowSeconds = end;
            dialog.Tick(AdvanceStop.MoneyFloor);
            dialog.Go(view, commands, AdvanceTarget.Autumn);
            ExpectEqual(end + 6 * day + AdvanceDialog.EveningSecond, commands.Advances[0].Target, "a week on");
            ExpectEqual(null, Arrive(end + 6 * day + AdvanceDialog.EveningSecond), "nothing wrong");
            ExpectEqual(end + 13 * day + AdvanceDialog.EveningSecond, commands.Advances[1].Target, "and another");
            view.Money = 100_000;
            ExpectEqual(null, Arrive(end + 13 * day + AdvanceDialog.EveningSecond), "it does not get there");
            ExpectEqual("money fell below 2,000", dialog.EndedAt(view.Now), "and says why");
        }

        // The owner, 2026-12-25: advance until I have an amount of money. The clock knows no money, so every evening is
        // looked at, and the same evening ends it at every speed.
        private static void AnAdvanceWatchesTheMoneyAndNewTroubleEveryEvening()
        {
            const ulong day = ResortCalendar.SecondsPerDay;
            const ulong evening = AdvanceDialog.EveningSecond;
            var wrong = new List<ResortProblem> { new ResortProblem(ProblemLevel.Serious, "Lift #1 does not run", "It has no operator.", "Hire one.", 1, 1, 0, ProblemList.NoOperator, new[] { 1UL }) };
            var view = new ClockOnly { NowSeconds = 9 * 3600, Money = 1_000_000 };
            var commands = new RecordingCommands();
            var dialog = new AdvanceDialog(() => wrong);
            AdvanceTarget? Evening(ulong at)
            {
                view.Advancing = true;
                dialog.Follow(view, commands, false);
                view.Advancing = false;
                view.StoppedBy = null;
                view.NowSeconds = at;
                ExpectEqual(null, dialog.Follow(view, commands, false), "one more frame for the views");
                return dialog.Follow(view, commands, false);
            }
            dialog.Open(view);
            dialog.SetGoal(1_200_000);
            Expect(dialog.Submit(view, commands), "it goes");
            ExpectEqual(evening, commands.Advances[0].Target, "to this evening");
            Expect((commands.Advances[0].StopMask & ClockEvents.Bit(ClockEvent.SkiSeasonClose)) != 0, "and never past the season");
            view.Money = 1_100_000;
            ExpectEqual(null, Evening(evening), "not there yet");
            ExpectEqual(day + evening, commands.Advances[1].Target, "so on to the next one, whatever was wrong before");
            view.Money = 1_210_000;
            dialog.SetGoal(5_000_000); // for the next time: the one under way keeps its own
            ExpectEqual(AdvanceTarget.Money, Evening(day + evening), "there");
            ExpectEqual("you have 12,000", dialog.EndedAt(view.Now), "and it says why it stopped");
            dialog.SetGoal(1_200_000);
            Expect(!dialog.IsUnderWay && commands.Advances.Count == 2, "nothing follows");
            Expect(dialog.EndedAt(view.Now + 60) == null, "until the clock moves on");

            dialog.Open(view);
            Expect(!dialog.Submit(view, commands), "the amount is there already");
            ExpectEqual("Cannot advance: you have 12,000 already", dialog.StatusText(view), "and it says so");

            // On the way to a date: the floor, then new trouble.
            dialog.SetFloor(1_000_000);
            dialog.StepDate(9, 0, 0);
            dialog.Submit(view, commands);
            ExpectEqual(2 * day + evening, commands.Advances[2].Target, "a date is watched, too");
            view.Money = 990_000;
            ExpectEqual(null, Evening(2 * day + evening), "it does not get there");
            ExpectEqual("money fell below 10,000", dialog.EndedAt(view.Now), "because of the floor");
            dialog.Open(view);
            dialog.Submit(view, commands);
            view.Money = 980_000;
            ExpectEqual(null, Evening(3 * day + evening), "funds that were below it from the start stop nothing");
            Expect(dialog.IsUnderWay, "it goes on");
            wrong.Add(new ResortProblem(ProblemLevel.Serious, "The resort owes money", "Its cash is below zero.", "Borrow.", cause: ProblemList.Debt));
            Evening(4 * day + evening);
            ExpectEqual("the resort owes money", dialog.EndedAt(view.Now), "something serious that is new");

            // A plan with nothing to watch is one command to its end, as before.
            var plain = new AdvanceDialog(() => wrong);
            plain.Open(view);
            plain.Tick(AdvanceStop.Serious);
            plain.Tick(AdvanceStop.MoneyFloor);
            plain.StepDate(9, 0, 0);
            commands.Advances.Clear();
            plain.Submit(view, commands);
            ExpectEqual(view.Cal.SecondsOf(plain.ChosenDate.Year, plain.ChosenDate.Month, plain.ChosenDate.Day, view.Cal.LiftsOpenSecond).Value, commands.Advances[0].Target, "straight to the morning");
            Expect(!plain.IsUnderWay, "and nothing follows");

            // Nobody comes before the first piste opens: that stops no way there.
            wrong.Clear();
            var first = new AdvanceDialog(() => wrong);
            first.Open(view);
            first.Select(AdvanceTarget.FirstRun);
            first.Submit(view, commands);
            wrong.Add(new ResortProblem(ProblemLevel.Serious, NobodyComes.What, "Larch Meadow lacks snow.", "", cause: NobodyComes.Cause));
            dialog = first;
            Evening(5 * day + evening);
            Expect(first.IsUnderWay, "it waits for the snow");
        }
    }
}
