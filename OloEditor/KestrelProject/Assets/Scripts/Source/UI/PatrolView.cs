using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The ski patrol in words (#1857): one line for the resort's panel, a hurt skier for the list of problems, the lines of a
    /// piste's details, and the keys that change its two policies. Codes follow
    /// KestrelPatrolComponent.h. A resort without a patrol publishes no view and shows none.</summary>
    internal sealed class PatrolView
    {
        private const string View = "Kestrel.Patrol";
        private const string Tasks = "Kestrel.PatrolTasks";
        private const string Runs = "Kestrel.PatrolRuns";
        private const uint MaxPatrollers = 256; // Patrol::kMaxPatrollers
        private const uint NoCover = uint.MaxValue;

        internal enum Sweep : uint { Closed, Pending, Sweeping, Swept }
        internal enum Order : uint { Normal, First, Waived }
        private enum TaskKind : uint { Crash, AvalancheRescue, AvalancheControl }
        private enum TaskState : uint { Waiting, OnTheWay, Working }

        /// <summary>The Kestrel.Patrol row the texts read.</summary>
        internal struct Watch
        {
            public bool Automatic, NextHelpFromOutside;
            public uint Patrollers, Hired, OnDuty, Sweeps, RunsHeld, Casualties, AverageSeconds;
            public ulong NextHelpAt, Reached;
        }

        /// <summary>One piste, over all its stretches: the least advanced one speaks for it.</summary>
        internal struct RunState
        {
            public Sweep State;
            public Order Order;
            public ulong At;
            public bool Held;
            public uint CoverSeconds;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct SetPatrolPayload
        {
            public uint Automatic, Patrollers, Sweeps, Reserved;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct SetRunSweepPayload
        {
            public ulong Segment;
            public uint Order, Reserved;
        }

        private uint[] m_Value = new uint[0], m_TaskKind = new uint[0], m_TaskState = new uint[0];
        private uint[] m_RunOrder = new uint[0], m_RunState = new uint[0], m_RunHeld = new uint[0], m_RunCover = new uint[0];
        private ulong[] m_Wide = new ulong[0], m_TaskObject = new ulong[0], m_TaskHelp = new ulong[0];
        private ulong[] m_RunSegment = new ulong[0], m_RunObject = new ulong[0], m_RunAt = new ulong[0];
        private int m_TaskCount, m_RunCount;
        private ulong m_Version;
        private Watch m_Watch;

        public bool Available { get; private set; }
        /// <summary>Somebody lies hurt with nobody there yet.</summary>
        public bool SomebodyHurt => Available && m_Watch.Casualties > 0;
        /// <summary>The construction record of the piste the next casualty lies on, or 0.</summary>
        public ulong CasualtyOn { get; private set; }

        /// <returns>True when anything changed.</returns>
        public bool Refresh()
        {
            ulong version = GameState.GetVersion(View);
            if (version == m_Version)
                return false;
            m_Version = version;
            Available = version != 0 && GameState.GetRowCount(View) == 1;
            CasualtyOn = 0;
            if (!Available)
                return true;
            m_Watch = new Watch
            {
                Automatic = Read("AutomaticCrew") != 0,
                Patrollers = Read("Patrollers"),
                Hired = Read("Hired"),
                OnDuty = Read("OnDuty"),
                Sweeps = Read("Sweeps"),
                RunsHeld = Read("RunsHeld"),
                Casualties = Read("Casualties"),
                AverageSeconds = Read("AverageResponseToday"),
                NextHelpAt = ReadWide("NextHelpAt"),
                NextHelpFromOutside = Read("NextHelpFromOutside") != 0,
                Reached = ReadWide("ReachedToday")
            };

            m_TaskCount = GameState.ReadColumn(Tasks, "Kind", ref m_TaskKind);
            m_TaskCount = Math.Min(m_TaskCount, GameState.ReadColumn(Tasks, "State", ref m_TaskState));
            m_TaskCount = Math.Min(m_TaskCount, GameState.ReadColumn(Tasks, "Object", ref m_TaskObject));
            m_TaskCount = Math.Min(m_TaskCount, GameState.ReadColumn(Tasks, "HelpAt", ref m_TaskHelp));
            // The one help reaches next, the earliest call of several.
            for (int i = m_TaskCount - 1; i >= 0; --i)
            {
                if ((TaskKind)m_TaskKind[i] == TaskKind.AvalancheControl || (TaskState)m_TaskState[i] == TaskState.Working)
                    continue;
                if (m_TaskHelp[i] == m_Watch.NextHelpAt)
                    CasualtyOn = m_TaskObject[i];
            }

            m_RunCount = GameState.ReadColumn(Runs, "Segment", ref m_RunSegment);
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "Object", ref m_RunObject));
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "Order", ref m_RunOrder));
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "State", ref m_RunState));
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "At", ref m_RunAt));
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "Held", ref m_RunHeld));
            m_RunCount = Math.Min(m_RunCount, GameState.ReadColumn(Runs, "CoverSeconds", ref m_RunCover));
            return true;
        }

        private uint Read(string column) => GameState.ReadColumn(View, column, ref m_Value) == 1 ? m_Value[0] : 0;
        private ulong ReadWide(string column) => GameState.ReadColumn(View, column, ref m_Wide) == 1 ? m_Wide[0] : 0;

        /// <summary>A hurt skier nobody has reached, or null. The feed says it once, as it does with every problem (#2207).</summary>
        public ResortProblem? Casualty(ulong now, string piste) => SomebodyHurt ? Hurt(m_Watch, now, piste, CasualtyOn) : (ResortProblem?)null;

        internal static ResortProblem Hurt(Watch watch, ulong now, string piste, ulong building) =>
            new ResortProblem(ProblemLevel.Serious, watch.Casualties == 1 ? $"Skier hurt on {piste}" : $"{HudFormat.Number(watch.Casualties)} skiers hurt",
                              $"{(watch.NextHelpFromOutside ? "Valley rescue" : "Help")} in {Minutes(watch.NextHelpAt - Math.Min(now, watch.NextHelpAt))}.",
                              watch.Hired == 0 ? "Hire a ski patrol: Page Up in a piste's details." : "", building: building, weight: long.MaxValue);

        /// <summary>The line in the resort's panel, or null without a patrol, and in a new resort whose automatic
        /// patrol has no piste to work on yet.</summary>
        public string StateLine(ulong now, string casualtyOn) => Available && !Idle(m_Watch) ? Line(m_Watch, now, casualtyOn) : null;

        internal static bool Idle(Watch watch) => watch.Automatic && watch.Hired == 0 && watch.Casualties == 0;

        /// <summary>The most urgent thing about the patrol, in one line.</summary>
        internal static string Line(Watch watch, ulong now, string casualtyOn)
        {
            string crew = watch.Hired == 0 ? "No ski patrol hired" : $"Patrol {HudFormat.Number(watch.OnDuty)} on duty";
            if (watch.Casualties > 0)
            {
                string who = watch.Casualties == 1 ? $"Skier hurt on {casualtyOn}" : $"{HudFormat.Number(watch.Casualties)} skiers hurt";
                string help = $"{(watch.NextHelpFromOutside ? "valley rescue" : "help")} in {Minutes(watch.NextHelpAt - Math.Min(now, watch.NextHelpAt))}";
                return $"{who}, {help}   |   {crew}";
            }
            if (watch.RunsHeld > 0 && watch.OnDuty > 0)
                return $"{crew}   |   {HudFormat.Number(watch.RunsHeld)} {(watch.RunsHeld == 1 ? "piste waits" : "pistes wait")} for the opening sweep";
            return watch.Reached > 0 ? $"{crew}   |   Help took {Minutes(watch.AverageSeconds)} on average today" : crew;
        }

        internal static string Minutes(ulong seconds) => seconds < 60 ? "under a minute" : $"{(seconds + 30) / 60} min";

        private RunState? Find(ulong construction)
        {
            RunState? found = null;
            for (int i = 0; i < m_RunCount; ++i)
            {
                if (m_RunObject[i] != construction)
                    continue;
                var run = new RunState
                {
                    State = (Sweep)m_RunState[i],
                    Order = (Order)m_RunOrder[i],
                    At = m_RunAt[i],
                    Held = m_RunHeld[i] != 0,
                    CoverSeconds = m_RunCover[i]
                };
                if (!(found is RunState known) || run.State < known.State || (run.State == known.State && run.At > known.At))
                    found = run;
            }
            return found;
        }

        /// <summary>The patrol's lines in a piste's details, or null when it has none.</summary>
        public string Describe(ulong construction, ResortCalendar? calendar) =>
            Available && construction != 0 && Find(construction) is RunState run ? Details(m_Watch, run, calendar) : null;

        internal static string Details(Watch watch, RunState run, ResortCalendar? calendar)
        {
            string time = calendar is ResortCalendar known && run.At != 0 ? HudFormat.Time(known.DateOf(run.At)) : null;
            string sweep = run.State switch
            {
                Sweep.Closed => "Swept once it opens",
                Sweep.Sweeping => time == null ? "Being swept" : run.Held ? $"Being swept, opens {time}" : $"Being swept until {time}",
                Sweep.Swept => time == null ? "Swept today" : $"Swept at {time}",
                _ => run.Held ? "Waits for its opening sweep" : "Open unswept: more crashes"
            };
            string cover = run.CoverSeconds == NoCover ? "No patroller on duty" : $"Help in {Minutes(run.CoverSeconds)}";
            string order = run.Order == Order.First ? "first" : run.Order == Order.Waived ? "do not wait" : "in turn";
            string crew = watch.Automatic ? $"auto ({HudFormat.Number(watch.Hired)})" : HudFormat.Number(watch.Patrollers);
            return $"Patrol   {sweep}   {cover}\nO  Sweep {order}   Page Up/Down  Patrol {crew}   Home auto";
        }

        /// <summary>Page Up, Page Down and Home set the resort's crew; O steps the piste's sweep order.</summary>
        public bool ApplyKey(ulong construction, KeyCode key)
        {
            if (!Available || !(Find(construction) is RunState run))
                return false;
            if (key == KeyCode.O)
            {
                bool accepted = false;
                uint next = ((uint)run.Order + 1) % 3;
                for (int i = 0; i < m_RunCount; ++i)
                    if (m_RunObject[i] == construction)
                        accepted |= GameCommands.Submit("Kestrel.SetRunSweep", new SetRunSweepPayload { Segment = m_RunSegment[i], Order = next }).Accepted;
                return accepted;
            }
            if (!NextCrew(m_Watch, key, out bool automatic, out uint patrollers))
                return false;
            return GameCommands.Submit("Kestrel.SetPatrol", new SetPatrolPayload
            {
                Automatic = automatic ? 1u : 0u,
                Patrollers = patrollers,
                Sweeps = m_Watch.Sweeps
            }).Accepted;
        }

        /// <summary>From automatic, a step starts at the crew the resort hires now.</summary>
        internal static bool NextCrew(Watch watch, KeyCode key, out bool automatic, out uint patrollers)
        {
            uint current = watch.Automatic ? watch.Hired : watch.Patrollers;
            automatic = key == KeyCode.Home;
            patrollers = key == KeyCode.PageUp ? Math.Min(current + 1, MaxPatrollers) : key == KeyCode.PageDown ? Math.Max(current, 1) - 1 : 0;
            return automatic ? !watch.Automatic : watch.Automatic || patrollers != current;
        }
    }
}
