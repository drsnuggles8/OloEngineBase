using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    // Advance-to with player-chosen stop conditions (#1995, D-14, T-04, AUD-02).
    // Pure: no engine calls. The HUD turns a target and the ticked stop
    // conditions into one Kestrel.AdvanceTo command; the native clock runs it,
    // stops on the same simulated instant at every speed, and says why it stopped.

    /// <summary>The clock's event classes, value for value ClockEventClass in
    /// KestrelClock.h. A stop mask holds one bit per class.</summary>
    public enum ClockEvent : uint
    {
        Year,
        Season,
        Month,
        Day,
        SkiSeasonClose,
        SkiSeasonOpen,
        LiftsOpen,
        LiftsClose,
        Scheduled,
        Alert,
        MonthEnd,
        Count
    }

    /// <summary>Where an advance goes.</summary>
    public enum AdvanceTarget
    {
        NextMorning,
        SeasonOpening,
        FirstRun,
        /// <summary>Until the resort has the amount the player typed (the owner, 2026-12-25).</summary>
        Money,
        ChosenDate,
        /// <summary>1 November, the day a new game starts on: from the page at the season's end (#2179).</summary>
        Autumn,
        /// <summary>The first morning from 1 October on when it snows in the valley, from the same page.</summary>
        FirstSnow,
        Count
    }

    /// <summary>What can stop an advance earlier.</summary>
    public enum AdvanceStop
    {
        /// <summary>An alert of the simulation, or a serious problem that was not there at the start.</summary>
        Serious,
        /// <summary>The funds fall below the amount the player typed.</summary>
        MoneyFloor,
        MonthEnd,
        Count
    }

    /// <summary>What the game knows about where an advance leads (NativeResort.Outlook).</summary>
    internal readonly struct AdvanceOutlook
    {
        /// <summary>Closed days the daily result is averaged over.</summary>
        public const int Days = 7;

        public readonly bool PisteOpened, PisteHasSnow;
        /// <summary>For the piste that opens first: days in the usual weather, null for rarely this season; and the
        /// packed snow it lacks, in centimetres.</summary>
        public readonly int? PisteDays, PisteLacks;
        /// <summary>The average result of the last closed days, or null before the first.</summary>
        public readonly long? DailyResult;

        public AdvanceOutlook(bool pisteOpened, bool pisteHasSnow, int? pisteDays, int? pisteLacks, long? dailyResult)
        {
            PisteOpened = pisteOpened;
            PisteHasSnow = pisteHasSnow;
            PisteDays = pisteDays;
            PisteLacks = pisteLacks;
            DailyResult = dailyResult;
        }
    }

    public static class ClockEvents
    {
        public static uint Bit(ClockEvent eventClass) => 1u << (int)eventClass;

        /// <summary>Why the clock stopped, when an event of this class stopped it.</summary>
        public static string Cause(uint eventClass) => (ClockEvent)eventClass switch
        {
            ClockEvent.Year => "new year",
            ClockEvent.Season => "new season",
            ClockEvent.Month => "new month",
            ClockEvent.Day => "new day",
            ClockEvent.SkiSeasonClose => "ski season closed",
            ClockEvent.SkiSeasonOpen => "ski season opened",
            ClockEvent.LiftsOpen => "lifts opened",
            ClockEvent.LiftsClose => "lifts closed",
            ClockEvent.Scheduled => "scheduled event",
            ClockEvent.Alert => "resort alert",
            ClockEvent.MonthEnd => "month end",
            _ => "clock event"
        };

        /// <summary>The snow's alert that a first run opens (Snow::kFirstRunOpenAlertCode).</summary>
        public const uint FirstRunOpen = 2169;

        /// <summary>The same, where an alert's own code says more.</summary>
        public static string Cause(uint eventClass, uint code) =>
            (ClockEvent)eventClass == ClockEvent.Alert && code == FirstRunOpen ? "a run has enough snow" : Cause(eventClass);
    }

    /// <summary>How far the open pistes with enough snow are, the best of them.</summary>
    internal enum FirstRun : uint
    {
        /// <summary>Guests do not get there or back yet.</summary>
        Snow = 0,
        /// <summary>It is swept, and guests get there or back only over a piste that is not (#2352).</summary>
        WayHeld = 1,
        /// <summary>The patrol keeps guests off until it has swept it (Patrol::HoldsRun).</summary>
        Held = 2,
        /// <summary>Guests can ski on it.</summary>
        Open = 3
    }

    /// <summary>The advance dialog's state: the target, the chosen date and the
    /// ticked stop conditions. It only ever sends a command.</summary>
    public sealed class AdvanceDialog
    {
        public bool IsOpen { get; private set; }
        public AdvanceTarget Target { get; private set; } = AdvanceTarget.NextMorning;
        public uint StopMask { get; private set; }
        public ResortDate ChosenDate { get; private set; }
        /// <summary>Why the dialog could not build a request, in words, or null.</summary>
        public string Problem { get; private set; }
        /// <summary>Changes whenever anything the dialog shows changes.</summary>
        public int Revision { get; private set; }
        // The player changed the plan since opening: an earlier refusal is about
        // another plan, so the status line describes this one instead.
        private bool m_Edited;
        // The player has chosen stop conditions: reopening keeps them.
        private bool m_StopsChosen;
        private bool m_TargetChosen;

        // Money and new problems are looked at every evening, when the day's income is in: the clock knows neither. An
        // advance that watches them goes from evening to evening, and so stops on the same one at every speed.
        internal const ulong EveningSecond = 18 * 3600;
        private readonly Func<IReadOnlyList<ResortProblem>> m_ProblemsNow;
        private readonly HashSet<(uint, ulong)> m_Known = new HashSet<(uint, ulong)>();
        private ulong m_Final, m_Evening;
        private uint m_Mask;
        private bool m_WatchesFloor, m_WatchesProblems;

        /// <summary>The amounts the player typed, in the ledger's hundredths.</summary>
        public long Goal { get; private set; }
        public long Floor { get; private set; } = 200_000;
        public bool StopsAtFloor { get; private set; } = true;
        private bool m_GoalChosen;
        /// <summary>Why the last advance ended before its target or at the money, in words, until the clock moves on.</summary>
        public string Ended { get; private set; }
        private ulong m_EndedAt;

        /// <param name="problemsNow">The list of problems as it is now, or null where there is none.</param>
        public AdvanceDialog(Func<IReadOnlyList<ResortProblem>> problemsNow = null)
        {
            m_ProblemsNow = problemsNow;
        }

        public string EndedAt(ulong now) => now == m_EndedAt ? Ended : null;

        public void SetGoal(long amount)
        {
            Goal = Math.Max(0, amount);
            m_GoalChosen = true;
            Select(AdvanceTarget.Money);
        }

        public void SetFloor(long amount)
        {
            Floor = Math.Max(0, amount);
            StopsAtFloor = true;
            Edited();
        }

        public bool IsTicked(AdvanceStop stop) => stop switch
        {
            AdvanceStop.Serious => IsStopTicked(ClockEvent.Alert),
            AdvanceStop.MoneyFloor => StopsAtFloor,
            _ => IsStopTicked(ClockEvent.MonthEnd)
        };

        public void Tick(AdvanceStop stop)
        {
            if (stop == AdvanceStop.MoneyFloor)
            {
                StopsAtFloor = !StopsAtFloor;
                Edited();
            }
            else
                Toggle(stop == AdvanceStop.Serious ? ClockEvent.Alert : ClockEvent.MonthEnd);
        }

        /// <summary>Something the panel shows has changed that is not part of the plan yet.</summary>
        public void Touch() => ++Revision;

        private void Edited()
        {
            Problem = null;
            m_Edited = true;
            ++Revision;
        }

        // The opening day and the first run with snow take more than one command (Follow).
        private const int MostFramesToStart = 120;
        private AdvanceTarget? m_UnderWay;
        // The stop conditions it was sent with: the boxes may change before the next Go.
        private uint m_StopsUnderWay;
        private long m_GoalUnderWay, m_FloorUnderWay;
        private ulong m_SentAt;
        private bool m_Ran, m_Stopped;
        private int m_Waited;
        /// <summary>Whether another command follows the one that is running.</summary>
        public bool IsUnderWay => m_UnderWay.HasValue;

        /// <summary>Open with tomorrow as the chosen date, and the stop conditions the
        /// player chose last time, or the clock's defaults until they choose.</summary>
        public void Open(IResortStateView view)
        {
            IsOpen = true;
            if (!m_StopsChosen)
                StopMask = view.DefaultStopMask & Offered;
            // A round amount above what is there.
            if (!m_GoalChosen && view.Money is long money)
                Goal = Rounded(money);
            // Before the season nobody skis: its opening is what the player waits for.
            if (!m_TargetChosen)
                Target = view.InSkiSeason ? AdvanceTarget.NextMorning : AdvanceTarget.SeasonOpening;
            Problem = null;
            m_Edited = false;
            // A date the player chose and that is still ahead stays chosen.
            bool keep = Target == AdvanceTarget.ChosenDate && ChosenDate.Year != 0 && view.ClockAvailable &&
                        ResortDate.DayIndex(ChosenDate.Year, ChosenDate.Month, ChosenDate.Day) >
                            ResortDate.DayIndex(view.Date.Year, view.Date.Month, view.Date.Day);
            if (!keep)
                ChosenDate = view.ClockAvailable ? AddDays(view.Date, 1) : default;
            ++Revision;
        }

        // What the panel offers: an advance never stops for a reason the player cannot see there.
        private static readonly uint Offered = ClockEvents.Bit(ClockEvent.Alert) | ClockEvents.Bit(ClockEvent.MonthEnd);

        internal static long Rounded(long money)
        {
            const long step = 500_000; // 5,000
            return (Math.Max(0, money) / step + 1) * step;
        }

        public void Close()
        {
            IsOpen = false;
            ++Revision;
        }

        public void Select(AdvanceTarget target)
        {
            Target = target;
            m_TargetChosen = true;
            Problem = null;
            m_Edited = true;
            ++Revision;
        }

        public void Toggle(ClockEvent eventClass)
        {
            StopMask ^= ClockEvents.Bit(eventClass);
            Problem = null;
            m_Edited = true;
            m_StopsChosen = true;
            ++Revision;
        }

        public bool IsStopTicked(ClockEvent eventClass) => (StopMask & ClockEvents.Bit(eventClass)) != 0;

        /// <summary>Move the chosen date by days, months or years. A month or year
        /// step keeps the day where the new month has it, else its last day.</summary>
        public void StepDate(int days, int months, int years)
        {
            ResortDate date = ChosenDate;
            if (date.Year == 0)
                return;
            if (months != 0 || years != 0)
            {
                int monthIndex = date.Year * 12 + (date.Month - 1) + months + years * 12;
                int year = monthIndex / 12, month = monthIndex % 12 + 1;
                if (year < 1)
                    return;
                date = new ResortDate(year, month, Math.Min(date.Day, ResortDate.DaysInMonth(year, month)), date.MinuteOfDay);
            }
            date = AddDays(date, days);
            if (date.Year < 1)
                return; // no calendar date is earlier; leave the chosen one as it was
            ChosenDate = date;
            Target = AdvanceTarget.ChosenDate;
            m_TargetChosen = true;
            Problem = null;
            m_Edited = true;
            ++Revision;
        }

        /// <summary>Build the request for the selected target, or null with Problem set.
        /// Morning is when the lifts open, so a target lands where the player starts work.</summary>
        public AdvanceRequest? Plan(IResortStateView view, bool runOpened = true, bool runHasSnow = false)
        {
            Problem = null;
            if (!view.ClockAvailable || !(view.Calendar is ResortCalendar calendar))
            {
                Problem = "the clock is unavailable";
                ++Revision;
                return null;
            }
            ResortDate today = calendar.DateOf(view.Now);
            ulong? target = null;
            uint mask = StopMask;
            switch (Target)
            {
                case AdvanceTarget.NextMorning:
                    target = calendar.SecondsOf(today.Year, today.Month, today.Day, calendar.LiftsOpenSecond);
                    if (target <= view.Now)
                        target += ResortCalendar.SecondsPerDay;
                    mask |= StopAtTheSeasonsEnd(view, calendar, target ?? 0);
                    break;
                case AdvanceTarget.Autumn:
                    target = calendar.NextMorningOf(ResortCalendar.AutumnMonth, 1, view.Now);
                    break;
                case AdvanceTarget.FirstSnow:
                    // Every morning from then on is looked at (Follow). A season that opens without snow in the valley ends it.
                    target = calendar.FirstSnowLook(view.Now);
                    mask |= ClockEvents.Bit(ClockEvent.SkiSeasonOpen);
                    break;
                case AdvanceTarget.Money:
                    if (!(view.Money is long money))
                    {
                        Problem = "the funds are unavailable";
                        ++Revision;
                        return null;
                    }
                    if (money >= Goal)
                    {
                        Problem = $"you have {KestrelMoney.FormatMoney(Goal)} already";
                        ++Revision;
                        return null;
                    }
                    // No guests come after the season: it never runs on into the summer.
                    mask |= ClockEvents.Bit(ClockEvent.SkiSeasonClose);
                    target = 0;
                    break;
                case AdvanceTarget.SeasonOpening:
                    // The clock's own ski-season opening event ends this advance: no
                    // date arithmetic here can disagree with it.
                    mask |= ClockEvents.Bit(ClockEvent.SkiSeasonOpen);
                    if (view.InSkiSeason)
                        mask |= ClockEvents.Bit(ClockEvent.SkiSeasonClose);
                    target = 0;
                    break;
                case AdvanceTarget.FirstRun:
                    if (!runOpened)
                    {
                        Problem = "no piste is open yet. Build one and open it";
                        ++Revision;
                        return null;
                    }
                    if (runHasSnow && view.InSkiSeason)
                    {
                        Problem = "a piste has enough snow already";
                        ++Revision;
                        return null;
                    }
                    mask = NextLookAtTheRuns(StopMask);
                    target = 0;
                    break;
                case AdvanceTarget.ChosenDate:
                    target = calendar.SecondsOf(ChosenDate.Year, ChosenDate.Month, ChosenDate.Day, calendar.LiftsOpenSecond);
                    if (target == null || target.Value <= view.Now)
                    {
                        Problem = $"{HudFormat.Day(ChosenDate)} is not in the future";
                        ++Revision;
                        return null;
                    }
                    mask |= StopAtTheSeasonsEnd(view, calendar, target.Value);
                    break;
            }
            return new AdvanceRequest(target ?? 0, mask);
        }

        // To the next morning on which the lifts open, which only a day of the season has.
        private static uint MorningOfTheSeason(uint stops) => (stops & ~ClockEvents.Bit(ClockEvent.SkiSeasonOpen)) | ClockEvents.Bit(ClockEvent.LiftsOpen) | ClockEvents.Bit(ClockEvent.SkiSeasonClose);

        // A run that gets its snow at night is found in the morning; by day the snow raises an alert at once.
        private static uint NextLookAtTheRuns(uint stops) => MorningOfTheSeason(stops) | ClockEvents.Bit(ClockEvent.Alert);

        // The next evening after now.
        private static ulong EveningAfter(ulong now)
        {
            ulong evening = now / ResortCalendar.SecondsPerDay * ResortCalendar.SecondsPerDay + EveningSecond;
            return evening > now ? evening : evening + ResortCalendar.SecondsPerDay;
        }

        private bool Watches => m_WatchesFloor || m_WatchesProblems || m_UnderWay == AdvanceTarget.Money;

        private void Send(IResortStateView view, IResortCommands commands, AdvanceRequest request)
        {
            m_Final = request.Target;
            m_Mask = request.StopMask;
            m_Evening = 0;
            ulong evening = EveningAfter(view.Now);
            // Over the summer nothing changes from day to day: an evening a week is enough.
            if ((m_UnderWay == AdvanceTarget.Autumn || m_UnderWay == AdvanceTarget.FirstSnow) && evening + 6 * ResortCalendar.SecondsPerDay < m_Final)
                evening += 6 * ResortCalendar.SecondsPerDay;
            if (Watches && (m_Final == 0 || evening < m_Final))
            {
                m_Evening = evening;
                request = new AdvanceRequest(m_Evening, m_Mask, request.Speed);
            }
            commands.RequestAdvance(request);
            m_SentAt = view.Now;
            m_Ran = m_Stopped = false;
            m_Waited = 0;
        }

        // The clock stops once at the season's end for the page that says how it went (#2179), so an advance that would
        // cross it names it. The end itself is midnight.
        private static uint StopAtTheSeasonsEnd(IResortStateView view, ResortCalendar calendar, ulong target) =>
            target > calendar.SeasonEndAfter(view.Now) ? ClockEvents.Bit(ClockEvent.SkiSeasonClose) : 0;

        /// <summary>Goes to a target of the season's page with the stops of the panel; what the panel shows chosen stays.</summary>
        public bool Go(IResortStateView view, IResortCommands commands, AdvanceTarget target)
        {
            (AdvanceTarget shown, bool chosen) = (Target, m_TargetChosen);
            Open(view);
            Target = target;
            bool sent = Submit(view, commands);
            (Target, m_TargetChosen) = (shown, chosen);
            Close();
            return sent;
        }

        /// <summary>Once per frame: sends what follows the command that has run. The season opens at midnight, so
        /// its first morning is a second command, and the first run with snow is looked for every morning, until
        /// the snow's own alert stops the clock during a day.
        /// Returns the target on the frame it is reached. Whatever else stops the clock ends the way there.</summary>
        public AdvanceTarget? Follow(IResortStateView view, IResortCommands commands, bool runHasSnow)
        {
            if (!(m_UnderWay is AdvanceTarget target))
                return null;
            if (view.Advancing)
            {
                m_Ran = true;
                return null;
            }
            bool evening = m_Evening != 0 && view.Now == m_Evening && view.Speed == SimSpeed.Paused && !view.StoppedBy.HasValue;
            // A morning on the way to the first snow: the clock has reached its target there.
            bool look = target == AdvanceTarget.FirstSnow && view.Now == m_Final && view.Speed == SimSpeed.Paused && !view.StoppedBy.HasValue;
            if (!evening && !look && (view.Speed != SimSpeed.Paused || !view.StoppedBy.HasValue || view.Now <= m_SentAt))
            {
                // Not started yet; or the player has paused, or the command was refused.
                if (m_Ran || (m_Final != 0 && view.Now >= m_Final) || ++m_Waited > MostFramesToStart)
                    m_UnderWay = null;
                return null;
            }
            // One more frame: the clock is published before the scripts of a frame run, the snow's report after them.
            if (!m_Stopped)
            {
                m_Stopped = true;
                return null;
            }
            if (evening)
            {
                string why = WhyStopTonight(view, target);
                if (why == null)
                {
                    Send(view, commands, new AdvanceRequest(m_Final, m_Mask));
                    return null;
                }
                m_UnderWay = null;
                Ended = why;
                m_EndedAt = view.Now;
                ++Revision;
                return target == AdvanceTarget.Money && view.Money >= m_GoalUnderWay ? target : (AdvanceTarget?)null;
            }
            if (look)
            {
                if (view.Weather?.Kind != WeatherKind.Snowfall)
                {
                    Send(view, commands, new AdvanceRequest(m_Final + ResortCalendar.SecondsPerDay, m_Mask));
                    return null;
                }
                m_UnderWay = null;
                ++Revision;
                return target;
            }
            if (target != AdvanceTarget.SeasonOpening && target != AdvanceTarget.FirstRun)
            {
                // A stop the player ticked, or the end of the season: the clock says which.
                m_UnderWay = null;
                ++Revision;
                return null;
            }
            ClockEvent by = view.StoppedBy.Value;
            // Only the snow's own alert says that a run opens by day: a run can have its snow at night or before the
            // season. Another alert ends the way there for a player who stops for alerts.
            bool opened = target == AdvanceTarget.FirstRun && by == ClockEvent.Alert && view.StopCode == ClockEvents.FirstRunOpen;
            bool onwards = target == AdvanceTarget.SeasonOpening ? by == ClockEvent.SkiSeasonOpen
                                                                 : (by == ClockEvent.LiftsOpen && !runHasSnow) || (by == ClockEvent.Alert && !opened && (m_StopsUnderWay & ClockEvents.Bit(ClockEvent.Alert)) == 0);
            if (onwards)
            {
                Send(view, commands, new AdvanceRequest(0, target == AdvanceTarget.FirstRun ? NextLookAtTheRuns(m_StopsUnderWay) : MorningOfTheSeason(m_StopsUnderWay)));
                return null;
            }
            m_UnderWay = null;
            ++Revision;
            return by == ClockEvent.LiftsOpen || opened ? target : (AdvanceTarget?)null;
        }

        // The first thing that is worth stopping for this evening, or null to go on.
        private string WhyStopTonight(IResortStateView view, AdvanceTarget target)
        {
            if (target == AdvanceTarget.Money && view.Money >= m_GoalUnderWay)
                return $"you have {KestrelMoney.FormatMoney(m_GoalUnderWay)}";
            if (m_WatchesFloor && view.Money < m_FloorUnderWay)
                return $"money fell below {KestrelMoney.FormatMoney(m_FloorUnderWay)}";
            if (!m_WatchesProblems)
                return null;
            foreach (ResortProblem problem in m_ProblemsNow())
            {
                // Before the first run opens nobody comes, and the player knows it.
                bool expected = target == AdvanceTarget.FirstRun && problem.Cause == NobodyComes.Cause;
                if (problem.Level == ProblemLevel.Serious && !expected && IsUnknown(problem))
                    return char.ToLowerInvariant(problem.What[0]) + problem.What.Substring(1);
            }
            return null;
        }

        private bool IsUnknown(ResortProblem problem)
        {
            if (problem.Things.Length == 0)
                return !m_Known.Contains((problem.Cause, 0));
            foreach (ulong thing in problem.Things)
                if (!m_Known.Contains((problem.Cause, thing)))
                    return true;
            return false;
        }

        private void Watch(IResortStateView view)
        {
            Ended = null;
            m_GoalUnderWay = Goal;
            m_FloorUnderWay = Floor;
            // It has to fall: funds that are below it from the start stop nothing.
            m_WatchesFloor = StopsAtFloor && view.Money >= Floor;
            m_WatchesProblems = IsTicked(AdvanceStop.Serious) && m_ProblemsNow != null;
            m_Known.Clear();
            if (!m_WatchesProblems)
                return;
            foreach (ResortProblem problem in m_ProblemsNow())
            {
                if (problem.Level != ProblemLevel.Serious)
                    continue;
                if (problem.Things.Length == 0)
                    m_Known.Add((problem.Cause, 0));
                foreach (ulong thing in problem.Things)
                    m_Known.Add((problem.Cause, thing));
            }
        }

        /// <summary>What the feed says at the end of the way to the first run.</summary>
        internal static string FirstRunNews(FirstRun run) => run switch
        {
            FirstRun.Open => "A run has enough snow and is open",
            FirstRun.Held => "A run has enough snow: it opens once the patrol has swept it",
            FirstRun.WayHeld => "A run has enough snow: guests can use it once the patrol has swept the way there and back",
            _ => "A run has enough snow" // the list of problems says what it still lacks
        };

        /// <summary>Send the planned request; true when a command went out.</summary>
        public bool Submit(IResortStateView view, IResortCommands commands, bool runOpened = true, bool runHasSnow = false)
        {
            AdvanceRequest? request = Plan(view, runOpened, runHasSnow);
            if (request == null)
                return false;
            Watch(view);
            m_UnderWay = Target;
            m_StopsUnderWay = StopMask;
            Send(view, commands, request.Value);
            // Nothing follows a single command.
            if (m_Evening == 0 && (Target == AdvanceTarget.NextMorning || Target == AdvanceTarget.ChosenDate || Target == AdvanceTarget.Autumn))
                m_UnderWay = null;
            IsOpen = false;
            ++Revision;
            return true;
        }

        private static ulong MorningAfter(ResortCalendar calendar, ulong now)
        {
            ulong morning = now / ResortCalendar.SecondsPerDay * ResortCalendar.SecondsPerDay + (ulong)calendar.LiftsOpenSecond;
            return morning > now ? morning : morning + ResortCalendar.SecondsPerDay;
        }

        /// <summary>A choice's name.</summary>
        public static string TargetLabel(AdvanceTarget target, IResortStateView view)
        {
            switch (target)
            {
                case AdvanceTarget.NextMorning:
                    return view.Calendar is ResortCalendar calendar && MorningAfter(calendar, view.Now) / ResortCalendar.SecondsPerDay == view.Now / ResortCalendar.SecondsPerDay ? "This morning" : "Tomorrow morning";
                case AdvanceTarget.SeasonOpening:
                    return view.InSkiSeason ? "Start of the next season" : "Start of the season";
                case AdvanceTarget.FirstRun:
                    return "First piste opens";
                case AdvanceTarget.Money:
                    return "Until I have";
                default:
                    return "Or a date";
            }
        }

        // The next opening day. The season begins at midnight, so on its first morning that is a year away.
        private static ulong OpeningAfter(ResortCalendar calendar, IResortStateView view)
        {
            ulong opening = calendar.NextMorningOf(calendar.SeasonOpenMonth, calendar.SeasonOpenDay, view.Now);
            bool begun = view.InSkiSeason && opening / ResortCalendar.SecondsPerDay == view.Now / ResortCalendar.SecondsPerDay;
            return begun ? calendar.NextMorningOf(calendar.SeasonOpenMonth, calendar.SeasonOpenDay, opening) : opening;
        }

        // "Fri 15 Dec", with the year of another year.
        private static string ShortDay(ResortDate date, ResortDate today)
        {
            string day = HudFormat.Day(date);
            return date.Year == today.Year ? day.Substring(0, day.LastIndexOf(' ')) : day;
        }

        private static string InDays(ulong at, ulong now)
        {
            ulong days = at / ResortCalendar.SecondsPerDay - now / ResortCalendar.SecondsPerDay;
            return days == 1 ? "tomorrow" : $"in {HudFormat.Number((long)days)} days";
        }

        /// <summary>The day a choice leads to, or what is known about it.</summary>
        internal string TargetNote(AdvanceTarget target, IResortStateView view, AdvanceOutlook outlook)
        {
            if (!(view.Calendar is ResortCalendar calendar))
                return "";
            ResortDate today = calendar.DateOf(view.Now);
            switch (target)
            {
                case AdvanceTarget.NextMorning:
                {
                    ResortDate morning = calendar.DateOf(MorningAfter(calendar, view.Now));
                    return $"{ShortDay(morning, today)}, {HudFormat.Time(morning)}";
                }
                case AdvanceTarget.SeasonOpening:
                {
                    ulong opening = OpeningAfter(calendar, view);
                    return $"{ShortDay(calendar.DateOf(opening), today)}, {InDays(opening, view.Now)}";
                }
                case AdvanceTarget.FirstRun:
                    if (!outlook.PisteOpened)
                        return "Build a piste and open it first";
                    // Before the season it is the opening day that is missing, not snow (IsPossible).
                    if (outlook.PisteHasSnow)
                        return view.InSkiSeason ? "One has enough snow already" : $"around {HudFormat.DayAndMonth(calendar.DateOf(OpeningAfter(calendar, view)))}, when the season starts";
                    string lacks = outlook.PisteLacks is int cm ? $"it needs {cm} cm more snow" : "its snow is not measured yet";
                    return outlook.PisteDays is int days ? $"around {HudFormat.DayAndMonth(calendar.DateOf(view.Now + (ulong)days * ResortCalendar.SecondsPerDay))}, {lacks}"
                         : outlook.PisteLacks.HasValue ? $"rarely this season, {lacks}" : lacks;
                case AdvanceTarget.Money:
                    return MoneyNote(view, calendar, outlook.DailyResult);
                default:
                    return "";
            }
        }

        // When the money is probably there, from what the last days brought. Said before it starts, also when it is not.
        private string MoneyNote(IResortStateView view, ResortCalendar calendar, long? daily)
        {
            if (!(view.Money is long money))
                return "The funds are unavailable";
            if (money >= Goal)
                return "You have that already";
            if (!view.InSkiSeason)
                return $"first income after {HudFormat.DayAndMonth(calendar.DateOf(OpeningAfter(calendar, view)))}";
            if (!(daily is long result))
                return "a date can be guessed after your first open day";
            if (result <= 0)
                return "probably not: the last days brought no money";
            ulong days = (ulong)((Goal - money + result - 1) / result);
            ulong at = view.Now + days * ResortCalendar.SecondsPerDay;
            return at >= calendar.NextMorningOf(calendar.SeasonCloseMonth, calendar.SeasonCloseDay, view.Now)
                ? "probably not before the season ends" : $"probably around {HudFormat.DayAndMonth(calendar.DateOf(at))}";
        }

        /// <summary>Whether a choice can be made now; its note says why not.</summary>
        internal static bool IsPossible(AdvanceTarget target, AdvanceOutlook outlook, bool inSeason) =>
            target != AdvanceTarget.FirstRun || (outlook.PisteOpened && !(outlook.PisteHasSnow && inSeason));

        public string ChosenDateText() => ChosenDate.Year == 0 ? "Date unavailable" : HudFormat.Day(ChosenDate);

        /// <summary>What the button that starts it says.</summary>
        public string GoText(IResortStateView view)
        {
            switch (Target)
            {
                case AdvanceTarget.NextMorning:
                    return TargetLabel(Target, view) == "This morning" ? "Go to this morning" : "Go to tomorrow";
                case AdvanceTarget.SeasonOpening:
                    return view.Calendar is ResortCalendar calendar ? $"Go to {HudFormat.DayAndMonth(calendar.DateOf(OpeningAfter(calendar, view)))}" : "Go";
                case AdvanceTarget.FirstRun:
                    return "Go until one opens";
                case AdvanceTarget.Money:
                    return $"Go until {KestrelMoney.FormatMoney(Goal)}";
                default:
                    return $"Go to {HudFormat.DayAndMonth(ChosenDate)}";
            }
        }

        /// <summary>The dialog's status line: its own problem, else the clock's last
        /// refusal of an advance, else nothing.</summary>
        public string StatusText(IResortStateView view)
        {
            if (!string.IsNullOrEmpty(Problem))
                return $"Cannot advance: {Problem}";
            if (!m_Edited && !string.IsNullOrEmpty(view.AdvanceRefusal))
                return $"Advance refused: {view.AdvanceRefusal}";
            return "";
        }

        private static ResortDate AddDays(ResortDate date, int days)
        {
            ResortDate.FromDayIndex(ResortDate.DayIndex(date.Year, date.Month, date.Day) + days, out int year, out int month, out int day);
            return new ResortDate(year, month, day, date.MinuteOfDay);
        }
    }
}
