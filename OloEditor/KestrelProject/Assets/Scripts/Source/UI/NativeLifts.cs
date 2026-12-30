using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>A lift's operation, value for value Lifts::LiftState in KestrelLifts.h.</summary>
    public enum LiftOperation : uint
    {
        Running,
        Closing,
        TestRun,
        Stopped
    }

    /// <summary>The first shut gate, value for value Lifts::StopCause in KestrelLifts.h.</summary>
    public enum LiftCause : uint
    {
        None,
        NotInNetwork,
        NotBuilt,
        UnderConstruction,
        TestRun,
        TemporaryClosure,
        NoOperators,
        OutOfSeason,
        AfterHours,
        UnknownType,
        LineRebound,
        Wind
    }

    public static class LiftCauses
    {
        /// <summary>Why, in the module's words (Lifts::Describe), or null for a lift that runs.</summary>
        public static string Describe(LiftCause cause) => Describe(cause, 0);

        // The wind in km/h while it slows or stops the lift (#1864), else 0.
        private static string Describe(LiftCause cause, uint wind) =>
            cause == LiftCause.None && wind == 0 ? null : ProblemList.Describe(ProblemText.Lift, (uint)cause, wind);

        /// <summary>The same for a lift at work: one that closes says so, and so does one the wind slows.</summary>
        internal static string Describe(LiftOperation operation, LiftCause cause, uint wind = 0) =>
            operation == LiftOperation.Closing ? ProblemList.Describe(ProblemText.LiftClosing, (uint)cause) : Describe(cause, wind);

        /// <summary>The HUD's four statuses: running, stopped (a gate the operator or
        /// the game will reopen) or closed (not built, or not its hours).</summary>
        public static LiftStatus Status(LiftOperation operation, LiftCause cause)
        {
            if (operation == LiftOperation.Running || operation == LiftOperation.Closing)
                return LiftStatus.Running;
            return cause == LiftCause.TestRun || cause == LiftCause.TemporaryClosure || cause == LiftCause.NoOperators || cause == LiftCause.Wind
                ? LiftStatus.Stopped
                : LiftStatus.Closed;
        }
    }

    // The Kestrel.Lifts view (#1743) as the HUD's ILiftView rows. Every value is a
    // published column; what the simulation does not produce yet (wear, revenue per
    // lift) is null.
    internal sealed class NativeLifts
    {
        private const string View = "Kestrel.Lifts";

        private const string Policy = "Kestrel.LiftPolicy";
        internal const uint Automatic = 4096; // Lifts::kMaxLifts

        [StructLayout(LayoutKind.Sequential)]
        private struct LimitPayload
        {
            public uint Limit;
        }

        internal static CommandReceipt SetOperatorLimit(uint limit) =>
            GameCommands.Submit("Kestrel.SetOperatorLimit", new LimitPayload { Limit = limit });

        private sealed class Row : ILiftView, IOperatorCoverage, ILiftQueueView
        {
            public int Id { get; set; }
            public string Name { get; set; }
            public string TypeName { get; set; }
            public LiftKind Kind { get; set; }
            public int CapacityPerHour { get; set; }
            public int LengthM { get; set; }
            public int VerticalM { get; set; }
            public int? BuiltYear { get; set; }
            public LiftStatus Status { get; set; }
            public string StatusCause { get; set; }
            public int RidersPerHour { get; set; }
            public int QueueLength { get; set; }
            public int WaitMinutes { get; set; }
            public float? Condition => null; // #1864
            public long? RevenueToday => null; // passes are sold for the domain (#1751)
            public long? RunningCostToday { get; set; }
            public long? OperatingCostPerDay => null;
            public int? Staff { get; set; }
            public ulong ConstructionObject { get; set; }
            public uint OperatorLimit { get; set; }
            public uint Hired { get; set; }
            public uint OnDuty { get; set; }
            public long HourlyWage { get; set; }
            public bool FixtureStaffing { get; set; }
            public float? PowerKilowatts { get; set; }
            public ulong LineId { get; set; }
            public int Beginners { get; set; }
            public int Intermediates { get; set; }
            public int Experts => QueueLength - Beginners - Intermediates;

            // Read when a panel asks, once per published row or outlook: only the lift on screen needs it.
            private (string Cause, string Remedy, int OnTheirWay, bool TooLong)? m_Queue;
            private (string Cause, string Remedy, int OnTheirWay, bool TooLong) Queue
            {
                get
                {
                    if (!m_Queue.HasValue)
                    {
                        string[] parts = (InternalCalls.Overlay_GetQueue(LineId, out uint coming, out uint tooLong) ?? "").Split('\n');
                        m_Queue = (parts[0], parts.Length > 1 ? parts[1] : "", (int)Math.Min(coming, (uint)int.MaxValue), tooLong != 0);
                    }
                    return m_Queue.Value;
                }
            }
            public void ForgetQueue() => m_Queue = null;
            public string QueueCause => Queue.Cause;
            public string QueueRemedy => Queue.Remedy;
            public bool QueueTooLong => Queue.TooLong;
            public int OnTheirWay => Queue.OnTheirWay;
        }

        private ulong[] m_Ids = new ulong[0], m_Types = new ulong[0], m_BuiltAt = new ulong[0];
        private ulong[] m_Objects = Array.Empty<ulong>();
        private uint[] m_Staff = Array.Empty<uint>(), m_Limit = Array.Empty<uint>(), m_Policy = Array.Empty<uint>(),
                       m_Hired = Array.Empty<uint>(), m_OnDuty = Array.Empty<uint>();
        private long[] m_Wage = Array.Empty<long>();
        private uint[] m_Built = new uint[0];
        private uint[] m_Kinds = new uint[0], m_States = new uint[0], m_Causes = new uint[0], m_Rated = new uint[0], m_Actual = new uint[0],
                       m_Queue = new uint[0], m_Wait = new uint[0], m_Length = new uint[0], m_Rise = new uint[0], m_Power = new uint[0],
                       m_Beginners = new uint[0], m_Intermediates = new uint[0], m_Wind = new uint[0];
        private long[] m_Cost = new long[0];
        private readonly Dictionary<ulong, string> m_TypeNames = new Dictionary<ulong, string>();
        // The HUD selects lifts by int; native lift IDs are u64 segment IDs. Each
        // native ID gets a stable HUD ID the first time it is seen, so no lift is
        // left out and a selection survives refreshes.
        private readonly Dictionary<ulong, int> m_HudIds = new Dictionary<ulong, int>();
        private ulong m_ContentRevision = ulong.MaxValue;
        private ulong m_Version, m_GivenNames;
        private ResortCalendar? m_Calendar;

        public List<ILiftView> Rows { get; } = new List<ILiftView>();
        public Dictionary<int, ILiftView> ById { get; } = new Dictionary<int, ILiftView>();
        /// <summary>The HUD's ID of a native lift, or -1 for one it has not seen.</summary>
        public int HudId(ulong line) => m_HudIds.TryGetValue(line, out int id) ? id : -1;
        /// <summary>False until the module publishes the view.</summary>
        public bool Available { get; private set; }
        /// <summary>Whether the wind slows or stops one of them now.</summary>
        public bool InStrongWind { get; private set; }

        /// <summary>Asks the module for the queues' words again.</summary>
        public void ForgetQueues()
        {
            foreach (ILiftView lift in Rows)
                ((Row)lift).ForgetQueue();
        }

        /// <returns>True when the rows changed.</returns>
        public bool Refresh(ResortCalendar? calendar)
        {
            ulong version = GameState.GetVersion(View), given = GivenNames.Revision;
            bool calendarChanged = !Nullable.Equals(calendar, m_Calendar);
            if (version == m_Version && given == m_GivenNames && !calendarChanged && GameContent.Revision == m_ContentRevision)
                return false;
            m_Version = version;
            m_GivenNames = given;
            m_Calendar = calendar;
            RefreshTypeNames();
            Rows.Clear();
            ById.Clear();
            InStrongWind = false;
            Available = version != 0;
            if (!Available)
                return true;

            Available = GameState.ReadColumn(Policy, "OperatorLimit", ref m_Limit) == 1 &&
                        GameState.ReadColumn(Policy, "Staffing", ref m_Policy) == 1 &&
                        GameState.ReadColumn(Policy, "Hired", ref m_Hired) == 1 &&
                        GameState.ReadColumn(Policy, "OnDuty", ref m_OnDuty) == 1 &&
                        GameState.ReadColumn(Policy, "HourlyWage", ref m_Wage) == 1;
            if (!Available)
                return true;
            int count = GameState.ReadColumn(View, "LiftId", ref m_Ids);
            count = Math.Min(count, GameState.ReadColumn(View, "ConstructionObject", ref m_Objects));
            count = Math.Min(count, GameState.ReadColumn(View, "Staff", ref m_Staff));
            count = Math.Min(count, GameState.ReadColumn(View, "TypeKey", ref m_Types));
            count = Math.Min(count, GameState.ReadColumn(View, "Built", ref m_Built));
            count = Math.Min(count, GameState.ReadColumn(View, "BuiltAt", ref m_BuiltAt));
            count = Math.Min(count, GameState.ReadColumn(View, "Kind", ref m_Kinds));
            count = Math.Min(count, GameState.ReadColumn(View, "State", ref m_States));
            count = Math.Min(count, GameState.ReadColumn(View, "Cause", ref m_Causes));
            count = Math.Min(count, GameState.ReadColumn(View, "RatedPerHour", ref m_Rated));
            count = Math.Min(count, GameState.ReadColumn(View, "ActualPerHour", ref m_Actual));
            count = Math.Min(count, GameState.ReadColumn(View, "QueueLength", ref m_Queue));
            count = Math.Min(count, GameState.ReadColumn(View, "WaitSeconds", ref m_Wait));
            count = Math.Min(count, GameState.ReadColumn(View, "LengthMetres", ref m_Length));
            count = Math.Min(count, GameState.ReadColumn(View, "RiseMetres", ref m_Rise));
            count = Math.Min(count, GameState.ReadColumn(View, "QueueBeginners", ref m_Beginners));
            count = Math.Min(count, GameState.ReadColumn(View, "QueueIntermediates", ref m_Intermediates));
            count = Math.Min(count, GameState.ReadColumn(View, "CostToday", ref m_Cost));
            count = Math.Min(count, GameState.ReadColumn(View, "PowerWatts", ref m_Power));
            count = Math.Min(count, GameState.ReadColumn(View, "WindKmh", ref m_Wind));
            for (int i = 0; i < count; ++i)
            {
                if (!m_HudIds.TryGetValue(m_Ids[i], out int hudId))
                {
                    hudId = m_HudIds.Count + 1;
                    m_HudIds.Add(m_Ids[i], hudId);
                }
                var operation = (LiftOperation)m_States[i];
                var cause = (LiftCause)m_Causes[i];
                string typeName = m_TypeNames.TryGetValue(m_Types[i], out string name) ? name : null;
                var row = new Row
                {
                    Id = hudId,
                    Staff = (int)m_Staff[i],
                    ConstructionObject = m_Objects[i],
                    OperatorLimit = m_Limit[0],
                    Hired = m_Hired[0],
                    OnDuty = m_OnDuty[0],
                    HourlyWage = m_Wage[0],
                    FixtureStaffing = m_Policy[0] != 0,
                    TypeName = typeName,
                    // As the construction panel and the map name it; by type and line for a lift
                    // registered without a construction record.
                    Name = m_Objects[i] != 0 ? GivenNames.Of(m_Objects[i], $"Lift #{m_Objects[i]}") : $"{typeName ?? "Lift"} {m_Ids[i]}",
                    Kind = m_Kinds[i] == 1 ? LiftKind.Chairlift : LiftKind.SurfaceLift,
                    CapacityPerHour = (int)m_Rated[i],
                    LengthM = (int)m_Length[i],
                    VerticalM = (int)m_Rise[i],
                    BuiltYear = m_Built[i] != 0 && calendar is ResortCalendar known ? known.DateOf(m_BuiltAt[i]).Year : (int?)null,
                    Status = LiftCauses.Status(operation, cause),
                    StatusCause = LiftCauses.Describe(operation, cause, m_Wind[i]),
                    RidersPerHour = (int)m_Actual[i],
                    QueueLength = (int)m_Queue[i],
                    WaitMinutes = (int)(((ulong)m_Wait[i] + 30) / 60), // to the nearest minute
                    LineId = m_Ids[i],
                    Beginners = (int)m_Beginners[i],
                    Intermediates = (int)m_Intermediates[i],
                    RunningCostToday = m_Cost[i],
                    PowerKilowatts = m_Power[i] != 0 ? m_Power[i] / 1000.0f : (float?)null
                };
                Rows.Add(row);
                ById[row.Id] = row;
                InStrongWind |= m_Wind[i] != 0;
            }
            return true;
        }

        private void RefreshTypeNames()
        {
            if (GameContent.Revision == m_ContentRevision)
                return;
            m_ContentRevision = GameContent.Revision;
            m_TypeNames.Clear();
            if (!GameContent.IsAvailable)
                return;
            foreach (string id in GameContent.GetIds("LiftType"))
                m_TypeNames[GameContent.GetReference(id)] = GameContent.GetString(id, "Name");
        }
    }
}
