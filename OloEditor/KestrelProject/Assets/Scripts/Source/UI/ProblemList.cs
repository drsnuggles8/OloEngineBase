using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.CompilerServices;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        // The list, one row a line (ProblemList.Parse); null before there is a world.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Problems_GetList();
        // What one construction record does not do, in the same rows.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Problems_GetAbout(ulong record);
        // The lifts and pistes guests walk to from this one (Problems::OnFootFrom), or empty.
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Problems_GetOnFoot(ulong record);
        // A published state value in the module's words (ProblemText).
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Problems_GetWords(uint text, uint value, float metres);
    }
}

namespace Kestrel.UI
{
    /// <summary>How bad a problem is, value for value Kestrel::Problems::Level.</summary>
    public enum ProblemLevel
    {
        /// <summary>As the player left it or as the hour wants it: said at the thing, never listed.</summary>
        Expected = 0,
        /// <summary>Worth knowing: it will not fix itself.</summary>
        Note = 1,
        /// <summary>Costs guests' patience or money now.</summary>
        Warning = 2,
        /// <summary>Something does not work at all.</summary>
        Serious = 3
    }

    /// <summary>The states the module words, value for value the Text of Problems.cpp.</summary>
    internal enum ProblemText : uint
    {
        Lift,
        LiftClosing,
        Snow,
        School,
        FoodStop,
        Reputation,
        DailyEvent
    }

    /// <summary>Something in the resort that does not work: what, why, and what helps (#2177). The words
    /// are the module's (Kestrel::Problems), the same in the list, in the thing's own panel and under the
    /// pointer.</summary>
    public readonly struct ResortProblem
    {
        public readonly ProblemLevel Level;
        public readonly string What;
        public readonly string Why;
        /// <summary>Empty where the player has nothing to do.</summary>
        public readonly string Helps;
        /// <summary>What happens without the player.</summary>
        public readonly string Outlook;
        /// <summary>The lift or the placed thing to show: -1 and 0 for a problem of the whole resort.</summary>
        public readonly int Lift;
        public readonly ulong Building;
        /// <summary>How bad it is within its level.</summary>
        internal readonly long Weight;
        /// <summary>Which problem it is, and every construction record it is about: what tells a new
        /// problem from a known one whose words or number changed.</summary>
        internal readonly uint Cause;
        internal readonly ulong[] Things;
        /// <summary>What the feed says of it, once a day, or empty: then it says <see cref="What"/> whenever it comes back.</summary>
        internal readonly string DailyEvent;

        public ResortProblem(ProblemLevel level, string what, string why, string helps, int lift = -1, ulong building = 0, long weight = 0,
                             uint cause = 0, ulong[] things = null, string dailyEvent = "", string outlook = "")
        {
            Level = level;
            What = what;
            Why = why;
            Helps = helps ?? "";
            Outlook = outlook ?? "";
            Lift = lift;
            Building = building;
            Weight = weight;
            Cause = cause;
            Things = things ?? Array.Empty<ulong>();
            DailyEvent = dailyEvent ?? "";
        }

        /// <summary>The lines under the reason: what comes by itself, then what helps. Empty when there is neither.</summary>
        public string Advice => Helps.Length == 0 ? Outlook : (Outlook.Length > 0 ? Outlook + "\n" : "") + "Helps: " + Helps;

        public bool HasPlace => Lift >= 0 || Building != 0;
    }

    /// <summary>A state view that knows what does not work.</summary>
    public interface IResortProblems
    {
        /// <summary>The worst first, or null until the module has a world to read.</summary>
        IReadOnlyList<ResortProblem> Problems { get; }
        /// <summary>Everything one placed thing does not do now, why it does not work first: also what is
        /// as the player left it. Empty when it works.</summary>
        IReadOnlyList<ResortProblem> About(ulong construction);
    }

    /// <summary>The resort's problems for the HUD. Read only: nothing here changes any state (G-17).</summary>
    public static class ProblemList
    {
        /// <summary>The list as the view holds it, with a day nobody comes to the resort, or an empty one.</summary>
        public static List<ResortProblem> Collect(IResortStateView view)
        {
            if (!(view is IResortProblems source) || source.Problems == null)
                return new List<ResortProblem>();
            var problems = new List<ResortProblem>(source.Problems);
            if ((view as IDemandView)?.Nobody is ResortProblem nobody)
            {
                // For want of snow it stands for the snow's row, too.
                problems.RemoveAll(problem => problem.Cause == NoSnow && Array.Exists(problem.Things, thing => Array.IndexOf(nobody.Things, thing) >= 0));
                int first = problems.FindIndex(problem => problem.Level != ProblemLevel.Serious);
                problems.Insert(first < 0 ? problems.Count : first, nobody);
            }
            return problems;
        }

        /// <summary>There are open lifts, and no guest gets to any of them (#2209).</summary>
        internal static bool NobodyReachesALift(IResortStateView view)
        {
            if (!(view is IResortProblems source) || source.Problems == null || !(view is IDemandView game))
                return false;
            bool any = false;
            foreach (IBuildingView thing in view.Buildings ?? Array.Empty<IBuildingView>())
            {
                if (thing.Lifecycle != BuildingLifecycle.Open || !game.IsLift(thing.Id))
                    continue;
                any = true;
                bool cut = false;
                foreach (ResortProblem problem in source.Problems)
                    cut |= problem.Cause == NoAccess && Array.IndexOf(problem.Things, thing.Id) >= 0;
                if (!cut)
                    return false;
            }
            return any;
        }

        /// <summary>What a level is called beside its sign.</summary>
        public static string LevelName(ProblemLevel level) => level switch
        {
            ProblemLevel.Serious => "Serious",
            ProblemLevel.Warning => "Warning",
            ProblemLevel.Note => "Note",
            _ => ""
        };

        internal static string Describe(ProblemText text, uint value, float metres = 0) =>
            InternalCalls.Problems_GetWords((uint)text, value, metres) ?? "";

        /// <summary>The module's rows: "level, cause, lift, things, weight, what, why, helps, outlook, daily event", separated by
        /// tabs. <paramref name="hudLift"/> turns a lift's native ID into the HUD's, or -1.</summary>
        internal static List<ResortProblem> Parse(string rows, Func<ulong, int> hudLift)
        {
            var problems = new List<ResortProblem>();
            if (string.IsNullOrEmpty(rows))
                return problems;
            foreach (string row in rows.Split('\n'))
            {
                string[] parts = row.Split('\t');
                if (parts.Length != 10)
                    throw new FormatException($"A problem has 10 fields, not {parts.Length}: '{row}'");
                string[] ids = parts[3].Length == 0 ? Array.Empty<string>() : parts[3].Split(' ');
                var things = new ulong[ids.Length];
                for (int i = 0; i < ids.Length; ++i)
                    things[i] = ulong.Parse(ids[i], CultureInfo.InvariantCulture);
                ulong lift = ulong.Parse(parts[2], CultureInfo.InvariantCulture);
                problems.Add(new ResortProblem((ProblemLevel)int.Parse(parts[0], CultureInfo.InvariantCulture), OverlayDescription.Unescape(parts[5]),
                                               OverlayDescription.Unescape(parts[6]), OverlayDescription.Unescape(parts[7]), lift == 0 ? -1 : hudLift(lift),
                                               things.Length > 0 ? things[0] : 0, long.Parse(parts[4], CultureInfo.InvariantCulture),
                                               uint.Parse(parts[1], CultureInfo.InvariantCulture), things, OverlayDescription.Unescape(parts[9]), OverlayDescription.Unescape(parts[8])));
            }
            return problems;
        }

        // Kestrel::Problems::Cause, those the HUD treats in a way of their own: what the panel words in another place, the first and
        // the last of those that keep a lift standing and of those that cut a piste off, a piste behind one the patrol keeps shut, and what a message is about.
        internal const uint NotOpen = 0, TestRun = 1, NoLine = 3, NoOperator = 5, OutOfHours = 6, LongQueue = 7, NoAccess = 8, NoReturn = 9, ReturnClosed = 10, LiftStopped = 11, SweepPending = 12, Unswept = 13, SkierHurt = 14, NoSnow = 15, NotGroomed = 16, NoSnowMade = 17,
                            GuestTrouble = 21, Debt = 22, MoneyRunsOut = 23, GuestsHungry = 24, GuestsCold = 25, WayHeld = 26, WindStop = 27;
        // A panel is about its thing, not a list of everything.
        private const int PanelProblems = 2;

        /// <summary>Whether its beginning is an event for the feed (#2207): not a note, which can wait in the
        /// list, nor what the rating's panel adds up over the day.</summary>
        internal static bool IsNews(ResortProblem problem) => problem.Level >= ProblemLevel.Warning && problem.Cause != GuestTrouble;

        /// <summary>Why a lift or piste does not work, for its panel's second line, or null: a queue has a
        /// card of its own.</summary>
        internal static string PanelCause(IReadOnlyList<ResortProblem> about)
        {
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if (problem.Cause != LongQueue)
                    return problem.Why;
            return null;
        }

        /// <summary>A panel's badge: a thing that is open and does not work is not shown as well.</summary>
        internal static StatusBadge PanelBadge(StatusBadge badge, IReadOnlyList<ResortProblem> about)
        {
            if (badge.Tone != BadgeTone.Good)
                return badge;
            var worst = ProblemLevel.Expected;
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if (problem.Cause != LongQueue && problem.Level > worst)
                    worst = problem.Level;
            return worst switch
            {
                ProblemLevel.Serious => new StatusBadge("!", badge.Label, BadgeTone.Alert),
                ProblemLevel.Warning => new StatusBadge("=", badge.Label, BadgeTone.Caution),
                _ => badge
            };
        }

        /// <summary>A panel's summary with why the thing does not work, unless it says so already, and
        /// what helps, then <paramref name="keys"/>. What a closed or tested one needs is on its buttons.</summary>
        internal static string PanelSummary(string summary, IReadOnlyList<ResortProblem> about, string keys = null)
        {
            int told = 0;
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
            {
                if (problem.Cause == LongQueue)
                    continue;
                if (told++ == PanelProblems)
                    break;
                if (!summary.Contains(problem.Why))
                    summary += "\n" + problem.Why;
                if (problem.Advice.Length > 0 && problem.Cause != NotOpen && problem.Cause != TestRun)
                    summary += "\n" + problem.Advice;
            }
            return string.IsNullOrEmpty(keys) ? summary : summary + "\n" + keys;
        }

        /// <summary>What the pointer says about a thing: its name and state, then why it does not work. Null when it
        /// works.</summary>
        internal static string Hover(string head, IReadOnlyList<ResortProblem> about) =>
            about == null || about.Count == 0 ? null : head + "\n" + about[0].Why;

        internal static ResortProblem? Find(IReadOnlyList<ResortProblem> about, uint cause)
        {
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if (problem.Cause == cause)
                    return problem;
            return null;
        }

        /// <summary>Why an open lift stands still, or null: not out of hours, when it stands as it should.</summary>
        internal static ResortProblem? Stopped(IReadOnlyList<ResortProblem> about)
        {
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if ((problem.Cause >= NoLine && problem.Cause < OutOfHours) || problem.Cause == WindStop)
                    return problem;
            return null;
        }

        internal static bool StandsStill(IReadOnlyList<ResortProblem> about) => Stopped(about) != null;

        /// <summary>Whether guests do not get to it, or not back: its lift is closed or stands still, for one.</summary>
        internal static bool IsCutOff(IReadOnlyList<ResortProblem> about)
        {
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if (problem.Cause >= NoAccess && problem.Cause <= LiftStopped)
                    return true;
            return false;
        }

        /// <summary>Whether guests are kept off an open piste until the patrol has swept it.</summary>
        internal static bool IsHeld(IReadOnlyList<ResortProblem> about) => Find(about, SweepPending) != null;

        /// <summary>The same for a piste that is swept itself, behind one that is not. It is open, and nobody gets to it.</summary>
        internal static bool IsWayHeld(IReadOnlyList<ResortProblem> about) => Find(about, WayHeld) != null;

        /// <summary>How bad the worst of a list is.</summary>
        internal static ProblemLevel WorstOf(IReadOnlyList<ResortProblem> problems)
        {
            var worst = ProblemLevel.Expected;
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
                if (problem.Level > worst)
                    worst = problem.Level;
            return worst;
        }

        /// <summary>A level's colour: red is for what does not work at all, and for nothing else.</summary>
        internal static BadgeTone ToneOf(ProblemLevel level) => level switch
        {
            ProblemLevel.Serious => BadgeTone.Alert,
            ProblemLevel.Warning => BadgeTone.Caution,
            _ => BadgeTone.Neutral
        };

        /// <summary>The same on a part of a form.</summary>
        internal static UiPaint PaintOf(ProblemLevel level) => level switch
        {
            ProblemLevel.Serious => UiPaint.Stop,
            ProblemLevel.Warning => UiPaint.Trial,
            _ => UiPaint.Plain
        };

        /// <summary>Why the listed thing does not work, or null when the list does not name it.</summary>
        internal static string WhyOf(IReadOnlyList<ResortProblem> problems, ulong construction)
        {
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
                if (Array.IndexOf(problem.Things, construction) >= 0)
                    return problem.Why;
            return null;
        }
    }

    /// <summary>The module's list as it was last read (NativeResort.RefreshProblems).</summary>
    internal sealed class NativeProblems
    {
        private string m_Rows;

        /// <summary>Null until there is a world.</summary>
        public List<ResortProblem> List { get; private set; }

        /// <returns>True when the list changed.</returns>
        public bool Refresh(Func<ulong, int> hudLift)
        {
            string rows = InternalCalls.Problems_GetList();
            if (rows == m_Rows)
                return false;
            m_Rows = rows;
            List = rows == null ? null : ProblemList.Parse(rows, hudLift);
            return true;
        }
    }
}
