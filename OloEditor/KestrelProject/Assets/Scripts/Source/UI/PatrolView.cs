using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The ski patrol in words (#1857): one line for the resort's panel, the lines in a
    /// piste's panel, and the commands that change its two policies. Codes follow
    /// KestrelPatrolComponent.h. A resort without a patrol publishes no view and shows none.</summary>
    internal sealed class PatrolView
    {
        private const string View = "Kestrel.Patrol";
        private const string Runs = "Kestrel.PatrolRuns";
        private const uint MaxPatrollers = 256; // Patrol::kMaxPatrollers
        private const uint NoCover = uint.MaxValue;

        internal enum Sweep : uint { Closed, Pending, Sweeping, Swept }
        internal enum Order : uint { Normal, First, Waived }

        /// <summary>The Kestrel.Patrol row the texts read.</summary>
        internal struct Watch
        {
            public bool Automatic;
            public uint Patrollers, Hired, OnDuty, Sweeps, RunsHeld, AverageSeconds;
            public ulong Reached;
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

        private uint[] m_Value = new uint[0];
        private uint[] m_RunOrder = new uint[0], m_RunState = new uint[0], m_RunHeld = new uint[0], m_RunCover = new uint[0];
        private ulong[] m_Wide = new ulong[0];
        private ulong[] m_RunSegment = new ulong[0], m_RunObject = new ulong[0], m_RunAt = new ulong[0];
        private int m_RunCount;
        private ulong m_Version;
        private Watch m_Watch;

        public bool Available { get; private set; }

        /// <returns>True when anything changed.</returns>
        public bool Refresh()
        {
            ulong version = GameState.GetVersion(View);
            if (version == m_Version)
                return false;
            m_Version = version;
            Available = version != 0 && GameState.GetRowCount(View) == 1;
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
                AverageSeconds = Read("AverageResponseToday"),
                Reached = ReadWide("ReachedToday")
            };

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

        /// <summary>The line in the resort's panel, or null without a patrol, and in a new resort whose automatic
        /// patrol has no piste to work on yet.</summary>
        public string StateLine() => Available && !Idle(m_Watch) ? Line(m_Watch) : null;

        internal static bool Idle(Watch watch) => watch.Automatic && watch.Hired == 0;

        /// <summary>The patrol at its work, in one line. A hurt skier is in the list of problems and not repeated here.</summary>
        internal static string Line(Watch watch)
        {
            string crew = watch.Hired == 0 ? "No ski patrol hired" : $"Patrol {HudFormat.Number(watch.OnDuty)} on duty";
            if (watch.RunsHeld > 0 && watch.OnDuty > 0)
                return $"{crew}   |   {HudFormat.Number(watch.RunsHeld)} {(watch.RunsHeld == 1 ? "piste waits" : "pistes wait")} to be checked";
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

        /// <summary>When the patrol checks a piste, or null when it has none to do with it.</summary>
        public Order? OrderOf(ulong construction) => Available && construction != 0 && Find(construction) is RunState run ? run.Order : (Order?)null;

        /// <summary>When a piste that waits for the patrol opens: "08:12", or null while nobody is on it.</summary>
        public string OpensAt(ulong construction, ResortCalendar? calendar) =>
            Available && Find(construction) is RunState run && run.State == Sweep.Sweeping && run.Held && run.At != 0 && calendar is ResortCalendar known ? HudFormat.Time(known.DateOf(run.At)) : null;

        /// <summary>The line under a piste's switch: whether it was checked, and how fast help is there.</summary>
        public string Note(ulong construction, ResortCalendar? calendar) => Find(construction) is RunState run ? Details(run, calendar) : "";

        internal static string Details(RunState run, ResortCalendar? calendar)
        {
            string time = calendar is ResortCalendar known && run.At != 0 ? HudFormat.Time(known.DateOf(run.At)) : null;
            string check = run.State switch
            {
                Sweep.Sweeping => time == null ? "Being checked now" : run.Held ? $"Being checked, opens at {time}" : $"Being checked until {time}",
                Sweep.Swept => time == null ? "Checked today" : $"Checked at {time}",
                _ => run.Order == Order.Waived ? "It opens without a check" : "Not checked yet"
            };
            return run.CoverSeconds == NoCover ? $"{check}, nobody on duty" : $"{check}, help in {Minutes(run.CoverSeconds)}";
        }

        public bool IsAutomatic => m_Watch.Automatic;
        /// <summary>Patrollers the resort has, or wants.</summary>
        public uint Crew => m_Watch.Automatic ? m_Watch.Hired : m_Watch.Patrollers;
        /// <summary>Whether one more can be hired: a step at the most changes nothing.</summary>
        public bool CanHire => HasRoom(m_Watch);
        internal static bool HasRoom(Watch watch) => (watch.Automatic ? watch.Hired : watch.Patrollers) < MaxPatrollers;
        public string CrewNote => CrewWords(m_Watch);

        internal static string CrewWords(Watch watch) =>
            $"{HudFormat.Number(watch.Automatic ? watch.Hired : watch.Patrollers)} hired, {HudFormat.Number(watch.OnDuty)} on duty{(watch.Automatic ? ", as many as needed" : "")}";

        public bool SetOrder(ulong construction, Order order)
        {
            bool accepted = false;
            for (int i = 0; Available && i < m_RunCount; ++i)
                if (m_RunObject[i] == construction)
                    accepted |= GameCommands.Submit("Kestrel.SetRunSweep", new SetRunSweepPayload { Segment = m_RunSegment[i], Order = (uint)order }).Accepted;
            return accepted;
        }

        public bool SetCrew(CrewStep step)
        {
            if (!Available || !NextCrew(m_Watch, step, out bool automatic, out uint patrollers))
                return false;
            return GameCommands.Submit("Kestrel.SetPatrol", new SetPatrolPayload
            {
                Automatic = automatic ? 1u : 0u,
                Patrollers = patrollers,
                Sweeps = m_Watch.Sweeps
            }).Accepted;
        }

        /// <summary>From automatic, a step starts at the crew the resort hires now.</summary>
        internal static bool NextCrew(Watch watch, CrewStep step, out bool automatic, out uint patrollers)
        {
            uint current = watch.Automatic ? watch.Hired : watch.Patrollers;
            automatic = step == CrewStep.Automatic;
            patrollers = step == CrewStep.More ? Math.Min(current + 1, MaxPatrollers) : step == CrewStep.Fewer ? Math.Max(current, 1) - 1 : 0;
            return automatic ? !watch.Automatic : watch.Automatic || patrollers != current;
        }
    }
}
