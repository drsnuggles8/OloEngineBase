using System;
using System.Collections.Generic;

namespace Kestrel.UI
{
    /// <summary>What happened, for the feed (#2207): each entry has its time and, where there is one, the place a
    /// click goes to. States never enter it: how satisfied guests are, how many meals were sold and which
    /// lifts run stand in the resort's panel, and what does not work stays in the list of problems for as
    /// long as it does not. Derived from what the state views publish: presentation only, not saved.</summary>
    internal sealed class ResortEvents
    {
        /// <summary>Entries kept; the feed shows the newest few.</summary>
        internal const int Kept = 40;
        /// <summary>A queue that hovers around its limit is one event, not one every few minutes.</summary>
        internal const ulong QuietSeconds = 3600;
        /// <summary>Simulated minutes in which something just built is still new: a frame at the highest speed.</summary>
        private const int NewMinutes = 10;

        private readonly List<ResortNotification> m_All = new List<ResortNotification>();
        private readonly Dictionary<(ProblemLevel, int, ulong, string), ulong> m_Raised = new Dictionary<(ProblemLevel, int, ulong, string), ulong>();
        // The problems of the last look: one that is still there has been told, however far the clock jumped.
        private HashSet<(ProblemLevel, int, ulong, string)> m_Standing = new HashSet<(ProblemLevel, int, ulong, string)>(), m_Looked = new HashSet<(ProblemLevel, int, ulong, string)>();
        private readonly Dictionary<string, int> m_LastOf = new Dictionary<string, int>(); // a daily entry's ID by its subject
        private readonly HashSet<ulong> m_Buildings = new HashSet<ulong>();
        private readonly HashSet<int> m_Seen = new HashSet<int>();
        private string m_SpeedRefusal, m_AdvanceRefusal;
        private ulong m_Now;
        private bool m_Started, m_Welcome;
        private bool m_AwaitsBuildings; // the first look at a world saw none: the next one may bring a loaded game's
        /// <summary>A new game opens at eight in the morning; the hint is not dated in the night before.</summary>
        private const ulong FirstMorning = 8 * 3600;
        internal const string FirstSteps = "The ski season opens on 15 December. Build a lift and a piste and open both; operators come by " +
                                           "themselves. Guests come by coach, to the stop beside this slope, and walk: start near it. Then press Advance: " +
                                           "it takes you to the opening day.";
        private int m_NextId = 1;

        public void Clear() => m_All.Clear();

        /// <summary>Newest last.</summary>
        public IReadOnlyList<ResortNotification> All => m_All;

        /// <summary>Adds what happened since the last call. The first call, and one after the clock went back
        /// (another world, an earlier save), only learns what is there.</summary>
        public void Update(IResortStateView view, IReadOnlyList<ResortProblem> problems)
        {
            if (view == null || !view.ClockAvailable)
                return;
            bool learn = !m_Started || view.Now < m_Now;
            if (learn)
            {
                m_All.Clear();
                m_Raised.Clear();
                m_Standing.Clear();
                m_LastOf.Clear();
                m_Buildings.Clear();
                m_Seen.Clear();
                // Once, in a new game that starts before its first season.
                m_Welcome = !view.InSkiSeason && view.Now < ResortCalendar.SecondsPerDay &&
                            (view.Buildings?.Count ?? 0) == 0 && (view.Lifts?.Count ?? 0) == 0;
            }
            m_Started = true;
            m_Now = view.Now;

            // Every load starts the HUD anew, so this is all a loaded game can bring. The player builds one thing at a time;
            // a loaded game brings all of its own at once, sometimes a frame after its clock.
            IBuildingView added = null;
            int appeared = 0;
            foreach (IBuildingView building in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                if (!m_Buildings.Add(building.Id))
                    continue;
                added = building;
                ++appeared;
            }
            bool loading = learn || m_AwaitsBuildings;
            m_AwaitsBuildings = learn && appeared == 0;
            if (appeared == 1 && !loading && IsNew(view, added))
                Add(view.Date, NotificationKind.Info, $"{added.Name} built", building: added.Id);
            // One look later than the first, when a loaded game would have shown what stands there.
            if (m_Welcome && !learn && view.Now >= FirstMorning)
            {
                m_Welcome = false;
                if (m_Buildings.Count == 0 && (view.Lifts?.Count ?? 0) == 0)
                    Add(view.Date, NotificationKind.Hint, FirstSteps);
            }

            m_Looked.Clear();
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
            {
                bool daily = problem.DailyEvent != null;
                // A note does not cost anything yet: the list has it, the feed only when it asks to be told.
                if (problem.Level == ProblemLevel.Note && !daily && problem.Told == null)
                    continue;
                (ProblemLevel, int, ulong, string) key = problem.Topic != null ? (ProblemLevel.Note, -1, 0ul, problem.Topic)
                                                                               : (problem.Level, problem.Lift, problem.Building, problem.DailyEvent ?? "");
                m_Looked.Add(key);
                bool quiet = m_Raised.TryGetValue(key, out ulong last) &&
                             (daily ? view.Now / ResortCalendar.SecondsPerDay == last / ResortCalendar.SecondsPerDay : m_Standing.Contains(key) || view.Now - last < QuietSeconds);
                m_Raised[key] = view.Now;
                if (quiet || learn)
                    continue;
                if (daily)
                {
                    // Yesterday's goes: days that pass in seconds must not fill the feed with it.
                    string subject = problem.Topic ?? problem.DailyEvent;
                    if (m_LastOf.TryGetValue(subject, out int yesterday))
                        m_All.RemoveAll(old => old.Id == yesterday);
                    m_LastOf[subject] = m_NextId;
                    Add(view.Date, NotificationKind.Warning, problem.DailyEvent, problem.Lift, problem.Building, passes: true);
                }
                else if (problem.Told != null)
                    Add(view.Date, NotificationKind.Warning, problem.Told, problem.Lift, problem.Building, passes: true);
                else
                    Add(view.Date, problem.Level == ProblemLevel.Serious ? NotificationKind.Problem : NotificationKind.Warning, problem.What, problem.Lift, problem.Building);
            }

            (m_Standing, m_Looked) = (m_Looked, m_Standing);

            // What the simulation itself reports, once it does (#1864).
            foreach (ResortNotification notification in view.Notifications ?? Array.Empty<ResortNotification>())
                if (m_Seen.Add(notification.Id) && !learn)
                    Add(notification.When, notification.Kind, notification.Text, notification.SubjectLiftId, notification.SubjectBuilding);

            Refused(view.Date, HudFormat.SpeedRefusal(view), ref m_SpeedRefusal, learn);
            Refused(view.Date, HudFormat.AdvanceRefusal(view), ref m_AdvanceRefusal, learn);
        }

        // The only building of a loaded game was built at its own time.
        private static bool IsNew(IResortStateView view, IBuildingView building)
        {
            if (!(building.Built is ResortDate built) || built.Year == 0)
                return true;
            long days = ResortDate.DayIndex(view.Date.Year, view.Date.Month, view.Date.Day) - ResortDate.DayIndex(built.Year, built.Month, built.Day);
            return days * 24 * 60 + view.Date.MinuteOfDay - built.MinuteOfDay <= NewMinutes;
        }

        private void Refused(ResortDate when, string refusal, ref string last, bool learn)
        {
            if (refusal != null && refusal != last && !learn)
                Add(when, NotificationKind.Warning, refusal);
            last = refusal;
        }

        public void Add(ResortDate when, NotificationKind kind, string text, int lift = -1, ulong building = 0, bool passes = false)
        {
            m_All.Add(new ResortNotification(m_NextId++, kind, text, when, lift, building) { Passes = passes });
            if (m_All.Count > Kept)
                m_All.RemoveRange(0, m_All.Count - Kept);
        }
    }
}
