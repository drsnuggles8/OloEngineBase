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
        /// <summary>Simulated minutes in which something just built is still new: more than a frame at any speed.</summary>
        private const int NewMinutes = 10;

        private readonly List<ResortNotification> m_All = new List<ResortNotification>();
        private readonly Dictionary<(ProblemLevel, uint, ulong), ulong> m_Raised = new Dictionary<(ProblemLevel, uint, ulong), ulong>();
        // The problems of the last look: one that is still there has been told, however far the clock jumped.
        private HashSet<(ProblemLevel, uint, ulong)> m_Standing = new HashSet<(ProblemLevel, uint, ulong)>(), m_Looked = new HashSet<(ProblemLevel, uint, ulong)>();
        private readonly Dictionary<uint, int> m_LastOf = new Dictionary<uint, int>(); // a daily entry's ID by its cause
        private readonly Dictionary<ulong, string> m_Buildings = new Dictionary<ulong, string>(); // with the name it had at the last look
        private readonly HashSet<int> m_Seen = new HashSet<int>();
        private string m_SpeedRefusal, m_AdvanceRefusal;
        private ulong m_Now;
        private bool m_Started;
        private bool m_AwaitsBuildings; // the first look at a world saw none: the next one may bring a loaded game's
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
            }
            m_Started = true;
            m_Now = view.Now;

            // Every load starts the HUD anew, so this is all a loaded game can bring. The player builds one thing at a time;
            // a loaded game brings all of its own at once, sometimes a frame after its clock.
            IBuildingView added = null;
            int appeared = 0;
            foreach (IBuildingView building in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                if (m_Buildings.TryGetValue(building.Id, out string known))
                {
                    m_Buildings[building.Id] = building.Name;
                    if (known != building.Name)
                        Renamed(building.Id, known, building.Name);
                    continue;
                }
                m_Buildings.Add(building.Id, building.Name);
                added = building;
                ++appeared;
            }
            bool loading = learn || (m_AwaitsBuildings && appeared > 0);
            m_AwaitsBuildings = learn && appeared == 0;
            if (appeared == 1 && !loading && IsNew(view, added))
                Add(view.Date, NotificationKind.Good, $"{added.Name} built", building: added.Id, topic: MessageText.TopicOf(added.Id, view));

            m_Looked.Clear();
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
            {
                if (!ProblemList.IsNews(problem))
                    continue;
                bool daily = problem.DailyEvent.Length > 0;
                // By what is wrong and with which thing, not by the row: things with one cause share a row, and
                // the first of them can change while nothing new happened.
                bool isNew = false;
                ulong which = 0; // the first new one of the row
                List<ulong> others = null; // and the rest of the new ones
                if (problem.Things.Length == 0)
                    isNew = Raise(problem.Level, problem.Cause, 0, daily, view.Now);
                foreach (ulong thing in problem.Things)
                {
                    if (!Raise(problem.Level, problem.Cause, thing, daily, view.Now))
                        continue;
                    isNew = true;
                    if (which == 0)
                        which = thing;
                    else
                        (others ??= new List<ulong>()).Add(thing);
                }
                // A day nobody comes for want of snow stands for the snow's own row: that is not news when it is back at midnight.
                if (problem.Cause == NobodyComes.Cause)
                    foreach (ulong thing in problem.Things)
                        Raise(problem.Level, ProblemList.NoSnow, thing, false, view.Now);
                if (!isNew || loading)
                    continue;
                if (daily)
                {
                    // Yesterday's goes: days that pass in seconds must not fill the feed with it.
                    if (m_LastOf.TryGetValue(problem.Cause, out int yesterday))
                        m_All.RemoveAll(old => old.Id == yesterday);
                    m_LastOf[problem.Cause] = m_NextId;
                    Add(view.Date, NotificationKind.Warning, problem.DailyEvent, problem.Lift, problem.Building, passes: true, topic: MessageText.TopicOf(problem, view));
                }
                else
                {
                    // What comes by itself is said with it, and the entry goes after a minute.
                    string forecast = problem.Outlook;
                    Add(view.Date, problem.Level == ProblemLevel.Serious ? NotificationKind.Problem : NotificationKind.Warning,
                        forecast.Length > 0 ? $"{problem.What}. {forecast}" : problem.What,
                        // A click goes to the one it is about, which need not be the first of its row.
                        which == 0 || which == problem.Building ? problem.Lift : -1, which != 0 ? which : problem.Building, passes: forecast.Length > 0, others: others,
                        named: problem.Things, topic: MessageText.TopicOf(problem, view), more: problem.Advice.Length > 0 ? $"{problem.Why}\n{problem.Advice}" : problem.Why);
                }
            }
            if (ForgottenThings.InSeason(view, problems) is (string text, ulong forgotten) && Raise(ProblemLevel.Note, ForgottenThings.Cause, 0, false, view.Now) && !loading)
                Add(view.Date, NotificationKind.Warning, text, building: forgotten, passes: true, topic: MessageText.TopicOf(forgotten, view));
            (m_Standing, m_Looked) = (m_Looked, m_Standing);

            // What the simulation itself reports, once it does (#1864).
            foreach (ResortNotification notification in view.Notifications ?? Array.Empty<ResortNotification>())
                if (m_Seen.Add(notification.Id) && !learn)
                    Add(notification.When, notification.Kind, notification.Text, notification.SubjectLiftId, notification.SubjectBuilding, topic: notification.Topic, more: notification.More);

            Refused(view.Date, HudFormat.SpeedRefusal(view), ref m_SpeedRefusal, learn);
            Refused(view.Date, HudFormat.AdvanceRefusal(view), ref m_AdvanceRefusal, learn);
        }

        // True for one that was not there at the last look or within the last hour, or today for one told once a day.
        private bool Raise(ProblemLevel level, uint cause, ulong thing, bool daily, ulong now)
        {
            var key = (level, cause, thing);
            m_Looked.Add(key);
            bool quiet = m_Raised.TryGetValue(key, out ulong last) &&
                         (daily ? now / ResortCalendar.SecondsPerDay == last / ResortCalendar.SecondsPerDay : m_Standing.Contains(key) || now - last < QuietSeconds);
            m_Raised[key] = now;
            return !quiet;
        }

        // What the things a message is about are called now.
        private List<string> NamesOf(ulong building, ulong subject, IReadOnlyList<ulong> named)
        {
            var names = new List<string>();
            void Take(ulong thing)
            {
                if (thing != 0 && m_Buildings.TryGetValue(thing, out string name))
                    names.Add(name);
            }
            Take(building);
            Take(subject);
            foreach (ulong thing in named ?? Array.Empty<ulong>())
                Take(thing);
            return names;
        }

        // The messages about a thing call it what it is called now.
        private void Renamed(ulong building, string from, string to)
        {
            for (int i = 0; i < m_All.Count; ++i)
            {
                bool names = m_All[i].SubjectBuilding == building;
                foreach (ulong thing in m_All[i].Named)
                    names |= thing == building;
                if (names)
                    m_All[i] = m_All[i].Renamed(from, to, NamesOf(building, m_All[i].SubjectBuilding, m_All[i].Named));
            }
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
                Add(when, NotificationKind.Warning, refusal, topic: MessageTopic.Clock);
            last = refusal;
        }

        public void Add(ResortDate when, NotificationKind kind, string text, int lift = -1, ulong building = 0, bool passes = false,
                        MessageTopic topic = MessageTopic.Lift, string more = null, IReadOnlyList<ulong> others = null, IReadOnlyList<ulong> named = null)
        {
            m_All.Add(new ResortNotification(m_NextId++, kind, text, when, lift, building, topic, more, NamesOf(0, building, named)) { Passes = passes, Others = others ?? Array.Empty<ulong>(), Named = named ?? Array.Empty<ulong>() });
            if (m_All.Count > Kept)
                m_All.RemoveRange(0, m_All.Count - Kept);
        }
    }
}
