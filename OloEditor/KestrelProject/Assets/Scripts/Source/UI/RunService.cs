using System;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What the module says about every built toboggan run today: the Kestrel.FunRuns view (#2185).</summary>
    internal sealed class RunService
    {
        private const string View = "Kestrel.FunRuns";

        internal struct Row
        {
            public uint Riders, Rides, Again, Falls, TopSpeed, Fun, OnIt, Wear, WallCm, WalkMinutes, Warning;
            public bool Snow, Lift;
            public long HirePrice;
        }

        private ulong[] m_Ids;
        private uint[] m_Riders, m_Rides, m_Again, m_Falls, m_Top, m_Fun, m_OnIt, m_Wear, m_Wall, m_Snow, m_Warning, m_Walk, m_Lift;
        private long[] m_Hire;
        private int m_Count;
        private ulong m_Version;

        private void Refresh()
        {
            ulong version = GameState.GetVersion(View);
            if (version == m_Version)
                return;
            m_Version = version;
            m_Count = GameState.ReadColumn(View, "Id", ref m_Ids);
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "RidersToday", ref m_Riders));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "RidesToday", ref m_Rides));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "AgainToday", ref m_Again));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "FallsToday", ref m_Falls));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "TopSpeed", ref m_Top));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Fun", ref m_Fun));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "OnIt", ref m_OnIt));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Wear", ref m_Wear));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "WallCm", ref m_Wall));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Snow", ref m_Snow));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Warning", ref m_Warning));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "WalkMinutes", ref m_Walk));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Lift", ref m_Lift));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "HirePrice", ref m_Hire));
        }

        /// <summary>Today's numbers of one run, or nothing when it is not built.</summary>
        public Row? Find(ulong id)
        {
            Refresh();
            int i = m_Count == 0 ? -1 : Array.BinarySearch(m_Ids, 0, m_Count, id);
            if (i < 0)
                return null;
            return new Row
            {
                Riders = m_Riders[i], Rides = m_Rides[i], Again = m_Again[i], Falls = m_Falls[i], TopSpeed = m_Top[i], Fun = m_Fun[i],
                OnIt = m_OnIt[i], Wear = m_Wear[i], WallCm = m_Wall[i], Snow = m_Snow[i] != 0, Warning = m_Warning[i], WalkMinutes = m_Walk[i],
                Lift = m_Lift[i] != 0, HirePrice = m_Hire[i]
            };
        }

        /// <summary>How many ride again: the number that says whether people enjoy it.</summary>
        internal static string Again(Row row) =>
            row.Riders == 0 ? "Nobody has ridden yet today" : $"{(int)Math.Round(10.0 * row.Again / row.Riders)} of 10 ride again";

        internal static string Condition(Row row) =>
            !row.Snow ? "Not enough snow" : row.Wear >= 500 ? "Walls badly worn" : row.Wear >= 200 ? "Walls worn" : "In good shape";

        internal static string Reach(Row row) =>
            row.WalkMinutes == 0 ? "Too far to walk from the coach stop" : $"{row.WalkMinutes} min on foot from the coach";

        /// <summary>The panel of a toboggan run. <paramref name="warning"/> is what is wrong with it today, or "".</summary>
        public static InfoPanelContent Describe(IBuildingView building, InfoPanelContent original, Row? found, ulong remaining, long testCost, string warning)
        {
            string cost = $"Build cost {KestrelMoney.FormatMoney(building.BuildCost)}";
            if (!(found is Row row))
                return new InfoPanelContent(building.Name, "Toboggan run", original.Badge, cost, "");
            string state = building.Lifecycle switch
            {
                BuildingLifecycle.Closed => $"Test for {KestrelMoney.FormatMoney(testCost)}, then open",
                BuildingLifecycle.TestRun => InfoPanel.TestStatus(remaining),
                _ => $"{Again(row)}\n{HudFormat.Number(row.Rides)} rides, {HudFormat.Number(row.OnIt)} there now"
            };
            string summary = $"{state}\n{Condition(row)}   {Reach(row)}";
            if (!string.IsNullOrEmpty(warning))
                summary += "\n" + warning;
            string detail = $"Fun {row.Fun} of 100   fastest today {RunTool.Speed(row.TopSpeed)} km/h\n{HudFormat.Number(row.Falls)} tipped over today\n" +
                            $"Riding is free with the lift pass\nA sled for the day {KestrelMoney.FormatMoney(row.HirePrice)}\n" +
                            $"{(row.Lift ? "A lift takes sleds up" : "People walk up")}\n{cost}";
            return new InfoPanelContent(building.Name, "Toboggan run", original.Badge, summary, detail);
        }
    }
}
