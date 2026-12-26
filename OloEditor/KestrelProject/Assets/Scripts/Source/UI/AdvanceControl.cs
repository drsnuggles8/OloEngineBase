using System;
using System.Globalization;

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
        NextWeek,
        SeasonOpening,
        FirstRun,
        ChosenDate,
        Count
    }

    public static class ClockEvents
    {
        public static uint Bit(ClockEvent eventClass) => 1u << (int)eventClass;

        /// <summary>The stop condition, as the player ticks it.</summary>
        public static string StopLabel(ClockEvent eventClass) => eventClass switch
        {
            ClockEvent.Year => "New year",
            ClockEvent.Season => "New season",
            ClockEvent.Month => "New month",
            ClockEvent.Day => "New day",
            ClockEvent.SkiSeasonClose => "Ski season closes",
            ClockEvent.SkiSeasonOpen => "Ski season opens",
            ClockEvent.LiftsOpen => "Lifts open",
            ClockEvent.LiftsClose => "Lifts close",
            ClockEvent.Scheduled => "Scheduled event",
            ClockEvent.Alert => "Resort alert",
            ClockEvent.MonthEnd => "Month's accounts close",
            _ => "Clock event"
        };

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
        /// <summary>The patrol keeps guests off until it has swept it (Patrol::HoldsRun).</summary>
        Held = 1,
        /// <summary>Guests can ski on it.</summary>
        Open = 2
    }

    /// <summary>The advance dialog's state: the target, the chosen date and the
    /// ticked stop conditions. It only ever sends a command.</summary>
    public sealed class AdvanceDialog
    {
        private static readonly CultureInfo s_Culture = CultureInfo.InvariantCulture;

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

        // The opening day and the first run with snow take more than one command (Follow).
        private const int MostFramesToStart = 120;
        private AdvanceTarget? m_UnderWay;
        // The stop conditions it was sent with: the boxes may change before the next Go.
        private uint m_StopsUnderWay;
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
                StopMask = view.DefaultStopMask;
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
                    break;
                case AdvanceTarget.NextWeek:
                {
                    ResortDate week = AddDays(today, 7);
                    target = calendar.SecondsOf(week.Year, week.Month, week.Day, calendar.LiftsOpenSecond);
                    break;
                }
                case AdvanceTarget.SeasonOpening:
                    // The clock's own ski-season opening event ends this advance: no
                    // date arithmetic here can disagree with it.
                    mask |= ClockEvents.Bit(ClockEvent.SkiSeasonOpen);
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
                    break;
            }
            return new AdvanceRequest(target ?? 0, mask);
        }

        // To the next morning on which the lifts open, which only a day of the season has.
        private static uint MorningOfTheSeason(uint stops) => (stops & ~ClockEvents.Bit(ClockEvent.SkiSeasonOpen)) | ClockEvents.Bit(ClockEvent.LiftsOpen) | ClockEvents.Bit(ClockEvent.SkiSeasonClose);

        // A run that gets its snow at night is found in the morning; by day the snow raises an alert at once.
        private static uint NextLookAtTheRuns(uint stops) => MorningOfTheSeason(stops) | ClockEvents.Bit(ClockEvent.Alert);

        private void Send(IResortStateView view, IResortCommands commands, AdvanceRequest request)
        {
            commands.RequestAdvance(request);
            m_SentAt = view.Now;
            m_Ran = m_Stopped = false;
            m_Waited = 0;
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
            if (view.Speed != SimSpeed.Paused || !view.StoppedBy.HasValue || view.Now <= m_SentAt)
            {
                // Not started yet; or the player has paused, or the command was refused.
                if (m_Ran || ++m_Waited > MostFramesToStart)
                    m_UnderWay = null;
                return null;
            }
            // One more frame: the clock is published before the scripts of a frame run, the snow's report after them.
            if (!m_Stopped)
            {
                m_Stopped = true;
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

        /// <summary>What the feed says at the end of the way to the first run.</summary>
        internal static string FirstRunNews(FirstRun run) => run switch
        {
            FirstRun.Open => "A run has enough snow and is open",
            FirstRun.Held => "A run has enough snow: it opens once the patrol has swept it",
            _ => "A run has enough snow" // the list of problems says what it still lacks
        };

        /// <summary>Send the planned request; true when a command went out.</summary>
        public bool Submit(IResortStateView view, IResortCommands commands, bool runOpened = true, bool runHasSnow = false)
        {
            AdvanceRequest? request = Plan(view, runOpened, runHasSnow);
            if (request == null)
                return false;
            Send(view, commands, request.Value);
            m_UnderWay = Target == AdvanceTarget.SeasonOpening || Target == AdvanceTarget.FirstRun ? Target : (AdvanceTarget?)null;
            m_StopsUnderWay = StopMask;
            IsOpen = false;
            ++Revision;
            return true;
        }

        public static string TargetLabel(AdvanceTarget target) => target switch
        {
            AdvanceTarget.NextMorning => "Next morning",
            AdvanceTarget.NextWeek => "In a week",
            AdvanceTarget.SeasonOpening => "Ski season opens",
            AdvanceTarget.FirstRun => "First run opens",
            _ => "Chosen date"
        };

        /// <summary>A target button's text: the selected one is marked in words, not colour.</summary>
        public string TargetButtonText(AdvanceTarget target) =>
            (Target == target ? "> " : "  ") + TargetLabel(target);

        /// <summary>A stop condition's text: ticked or not in words, not colour.</summary>
        public string StopButtonText(ClockEvent eventClass) =>
            (IsStopTicked(eventClass) ? "[x] " : "[ ] ") + ClockEvents.StopLabel(eventClass);

        public string ChosenDateText() =>
            ChosenDate.Year == 0 ? "Date unavailable" : $"Date: {HudFormat.Day(ChosenDate)}";

        /// <summary>The dialog's status line: its own problem, else the clock's last
        /// refusal of an advance, else what the advance will do.</summary>
        public string StatusText(IResortStateView view)
        {
            if (!string.IsNullOrEmpty(Problem))
                return $"Cannot advance: {Problem}";
            if (!m_Edited && !string.IsNullOrEmpty(view.AdvanceRefusal))
                return $"Advance refused: {view.AdvanceRefusal}";
            int ticked = 0;
            for (var c = ClockEvent.Year; c < ClockEvent.Count; ++c)
                ticked += IsStopTicked(c) ? 1 : 0;
            string stops = ticked == 0 ? "no stop conditions" : ticked == 1 ? "1 stop condition" : $"{ticked.ToString(s_Culture)} stop conditions";
            return $"{TargetLabel(Target)}, {stops}";
        }

        private static ResortDate AddDays(ResortDate date, int days)
        {
            ResortDate.FromDayIndex(ResortDate.DayIndex(date.Year, date.Month, date.Day) + days, out int year, out int month, out int day);
            return new ResortDate(year, month, day, date.MinuteOfDay);
        }
    }
}
