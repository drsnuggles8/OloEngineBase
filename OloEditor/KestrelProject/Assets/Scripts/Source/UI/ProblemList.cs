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
        Sweep,
        SweepOpen,
        Reputation
    }

    /// <summary>Something in the resort that does not work: what, why, and what helps (#2177). The words
    /// are the module's (Kestrel::Problems), the same in the list, in the thing's own panel and under the
    /// pointer.</summary>
    public readonly struct ResortProblem
    {
        public readonly ProblemLevel Level;
        public readonly string What;
        public readonly string Why;
        /// <summary>Empty where nothing needs to be done.</summary>
        public readonly string Helps;
        /// <summary>The lift or the placed thing to show: -1 and 0 for a problem of the whole resort.</summary>
        public readonly int Lift;
        public readonly ulong Building;
        /// <summary>How bad it is within its level.</summary>
        internal readonly long Weight;
        /// <summary>Which problem it is, and every construction record it is about: what tells a new
        /// problem from a known one whose words or number changed.</summary>
        internal readonly uint Cause;
        internal readonly ulong[] Things;

        public ResortProblem(ProblemLevel level, string what, string why, string helps, int lift = -1, ulong building = 0, long weight = 0,
                             uint cause = 0, ulong[] things = null)
        {
            Level = level;
            What = what;
            Why = why;
            Helps = helps ?? "";
            Lift = lift;
            Building = building;
            Weight = weight;
            Cause = cause;
            Things = things ?? Array.Empty<ulong>();
        }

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
        /// <summary>The list as the view holds it, or an empty one.</summary>
        public static List<ResortProblem> Collect(IResortStateView view) =>
            view is IResortProblems source && source.Problems != null ? new List<ResortProblem>(source.Problems) : new List<ResortProblem>();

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

        /// <summary>The module's rows: "level, cause, lift, things, weight, what, why, helps", separated by
        /// tabs. <paramref name="hudLift"/> turns a lift's native ID into the HUD's, or -1.</summary>
        internal static List<ResortProblem> Parse(string rows, Func<ulong, int> hudLift)
        {
            var problems = new List<ResortProblem>();
            if (string.IsNullOrEmpty(rows))
                return problems;
            foreach (string row in rows.Split('\n'))
            {
                string[] parts = row.Split('\t');
                if (parts.Length != 8)
                    throw new FormatException($"A problem has 8 fields, not {parts.Length}: '{row}'");
                string[] ids = parts[3].Length == 0 ? Array.Empty<string>() : parts[3].Split(' ');
                var things = new ulong[ids.Length];
                for (int i = 0; i < ids.Length; ++i)
                    things[i] = ulong.Parse(ids[i], CultureInfo.InvariantCulture);
                ulong lift = ulong.Parse(parts[2], CultureInfo.InvariantCulture);
                problems.Add(new ResortProblem((ProblemLevel)int.Parse(parts[0], CultureInfo.InvariantCulture), OverlayDescription.Unescape(parts[5]),
                                               OverlayDescription.Unescape(parts[6]), OverlayDescription.Unescape(parts[7]), lift == 0 ? -1 : hudLift(lift),
                                               things.Length > 0 ? things[0] : 0, long.Parse(parts[4], CultureInfo.InvariantCulture),
                                               uint.Parse(parts[1], CultureInfo.InvariantCulture), things));
            }
            return problems;
        }

        // Kestrel::Problems::Cause, the three the panel words in another place.
        private const uint NotOpen = 0, TestRun = 1, LongQueue = 7;
        // Characters that fit the status card's width in the small type, and problems that fit its height.
        private const int PanelColumns = 56;
        private const int PanelProblems = 2;

        /// <summary>Why a lift or piste does not work, for its panel's second line, or null: a queue has a
        /// card of its own.</summary>
        internal static string PanelCause(IReadOnlyList<ResortProblem> about)
        {
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
                if (problem.Cause != LongQueue)
                    return problem.Why;
            return null;
        }

        /// <summary>A panel's summary with why the thing does not work, unless it says so already, and
        /// what helps. What a closed or tested one needs is on its buttons.</summary>
        internal static string PanelSummary(string summary, IReadOnlyList<ResortProblem> about)
        {
            int told = 0;
            foreach (ResortProblem problem in about ?? Array.Empty<ResortProblem>())
            {
                if (problem.Cause == LongQueue)
                    continue;
                if (told++ == PanelProblems)
                    break;
                if (!summary.Contains(problem.Why))
                    summary += "\n" + string.Join("\n", OverlayDescription.Wrap(problem.Why, PanelColumns));
                if (problem.Helps.Length > 0 && problem.Cause != NotOpen && problem.Cause != TestRun)
                    summary += "\n" + string.Join("\n", OverlayDescription.Wrap("Helps: " + problem.Helps, PanelColumns));
            }
            return summary;
        }

        /// <summary>What the pointer says about a thing: its name, then why it does not work. Null when it
        /// works.</summary>
        internal static string Hover(string name, IReadOnlyList<ResortProblem> about, int columns) =>
            about == null || about.Count == 0 ? null : name + "\n" + string.Join("\n", OverlayDescription.Wrap(about[0].Why, columns));

        /// <summary>Why the listed thing does not work, or null when the list does not name it.</summary>
        internal static string WhyOf(IReadOnlyList<ResortProblem> problems, ulong construction)
        {
            foreach (ResortProblem problem in problems ?? Array.Empty<ResortProblem>())
                if (Array.IndexOf(problem.Things, construction) >= 0)
                    return problem.Why;
            return null;
        }
    }

    /// <summary>Which problems are worth a short notice: a serious one that was not there before (#2177).
    /// What is wrong when a game starts or is loaded waits in the list, and one that comes and goes is
    /// announced at most once a day.</summary>
    internal sealed class ProblemNotices
    {
        private readonly Dictionary<(uint Cause, ulong Thing), long> m_ToldOn = new Dictionary<(uint, ulong), long>();
        private HashSet<(uint Cause, ulong Thing)> m_Known = new HashSet<(uint, ulong)>(), m_Now = new HashSet<(uint, ulong)>();
        private bool m_Started;

        /// <summary>The notice to show now, or null; called every frame. <paramref name="problems"/> is null
        /// until there is a list.</summary>
        public string Next(IReadOnlyList<ResortProblem> problems, long day)
        {
            if (problems == null)
                return null;
            string notice = null;
            m_Now.Clear();
            foreach (ResortProblem problem in problems)
            {
                if (problem.Level != ProblemLevel.Serious)
                    continue;
                bool isNew = false;
                if (problem.Things.Length == 0)
                    isNew = Tell(problem.Cause, 0, day);
                foreach (ulong thing in problem.Things)
                    isNew |= Tell(problem.Cause, thing, day);
                if (isNew && notice == null)
                    notice = Text(problem);
            }
            (m_Known, m_Now) = (m_Now, m_Known);
            bool first = !m_Started;
            m_Started = true;
            return first ? null : notice;
        }

        // True when it was not there a moment ago and has not been told today.
        private bool Tell(uint cause, ulong thing, long day)
        {
            var key = (cause, thing);
            m_Now.Add(key);
            if (m_Known.Contains(key) || (m_ToldOn.TryGetValue(key, out long told) && told == day))
                return false;
            m_ToldOn[key] = day;
            return true;
        }

        // The notice holds one line.
        private const int Columns = 72;

        internal static string Text(ResortProblem problem)
        {
            string all = $"{problem.What}. {problem.Why}";
            return all.Length <= Columns ? all : problem.What + ".";
        }
    }

    /// <summary>The module's list, read again about once a second: the list waits for the player, so it
    /// need not follow every tick of a fast clock.</summary>
    internal sealed class NativeProblems
    {
        private const float ReadSeconds = 1.0f;
        private float m_Age = ReadSeconds;
        private string m_Rows;

        public List<ResortProblem> List { get; private set; }

        /// <returns>True when the list changed.</returns>
        public bool Refresh(float dt, Func<ulong, int> hudLift)
        {
            m_Age += dt;
            if (m_Age < ReadSeconds)
                return false;
            m_Age = 0;
            string rows = InternalCalls.Problems_GetList();
            if (rows == m_Rows)
                return false;
            m_Rows = rows;
            List = rows == null ? null : ProblemList.Parse(rows, hudLift);
            return true;
        }
    }
}
