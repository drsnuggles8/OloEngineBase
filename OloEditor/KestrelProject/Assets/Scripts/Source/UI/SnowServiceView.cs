using System;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel.UI
{
    // One column read per revision, shared by the dock and selected object.
    // Order and report codes follow KestrelSnowpackComponent.h.
    internal sealed class SnowServiceView
    {
        private const string View = "Kestrel.SnowOperations";
        private enum Service : uint { None, Piste, Depot, Reservoir, Gun, TobogganRun }
        private enum Cover : uint { Unmeasured, Open, Thin }
        private enum Outcome : uint
        {
            Waiting, Packed, Natural, Steep, NoShift, NoSnow, NoFunds, Warm,
            NoRun, NoCoverage, Dry, Producing, Stocked, Working, Closed, Locked, Deep
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct GroomingCommand
        {
            public ulong Id;
            public uint Priority;
            public uint Reserved;
        }

        private ulong[] m_Ids, m_Litres;
        private uint[] m_Kind, m_Order, m_Result;
        private int[] m_Units, m_Wet;
        private long[] m_Cost;
        private uint[] m_Cover;
        private int[] m_Snow, m_OpensAt, m_OpensIn;
        private int m_Count;
        public ulong Version { get; private set; }

        public bool Refresh()
        {
            ulong version = GameState.GetVersion(View);
            if (version == Version)
                return false;
            Version = version;
            m_Count = GameState.ReadColumn(View, "Id", ref m_Ids);
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Kind", ref m_Kind));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Priority", ref m_Order));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Result", ref m_Result));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Units", ref m_Units));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "WetTenths", ref m_Wet));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Cost", ref m_Cost));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Litres", ref m_Litres));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "Cover", ref m_Cover));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "SnowMm", ref m_Snow));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "OpensAtMm", ref m_OpensAt));
            m_Count = Math.Min(m_Count, GameState.ReadColumn(View, "OpensInDays", ref m_OpensIn));
            return true;
        }

        /// <summary>Whether the player has opened a piste, and whether one of those has the snow it needs.</summary>
        public (bool Opened, bool Snow) Runs(System.Collections.Generic.IReadOnlyList<IBuildingView> rows)
        {
            bool opened = false, snow = false;
            for (int i = 0; rows != null && i < rows.Count; ++i)
            {
                int row = rows[i].Lifecycle == BuildingLifecycle.Open ? Row(rows[i].Id) : -1;
                if (row < 0 || (Service)m_Kind[row] != Service.Piste)
                    continue;
                opened = true;
                snow |= (Cover)m_Cover[row] == Cover.Open;
            }
            return (opened, snow);
        }

        private int Row(ulong id) => m_Count == 0 ? -1 : Array.BinarySearch(m_Ids, 0, m_Count, id);
        private Service Kind(ulong id)
        {
            int i = Row(id);
            return i < 0 ? Service.None : (Service)m_Kind[i];
        }

        public bool IsPlant(ulong id)
        {
            Service kind = Kind(id);
            return kind == Service.Depot || kind == Service.Reservoir || kind == Service.Gun;
        }
        public bool HasOrder(ulong id) => Kind(id) == Service.Piste || Kind(id) == Service.TobogganRun;

        public string OrderLabel(ulong id) => m_Order[Row(id)] switch
        {
            0 => "Leave natural   /   Set normal",
            1 => "Normal   /   Groom first",
            _ => "First   /   Leave natural"
        };

        public CommandReceipt Cycle(ulong id) => GameCommands.Submit("Kestrel.SetGrooming",
            new GroomingCommand { Id = id, Priority = (m_Order[Row(id)] + 1) % 3, Reserved = 0 });

        private static string Result(Outcome outcome) => outcome switch
        {
            Outcome.Packed => "Packed",
            Outcome.Natural => "Left natural",
            Outcome.Steep => "Steep cells skipped",
            Outcome.NoShift => "Shift exhausted",
            Outcome.NoSnow => "No dry snow to pack",
            Outcome.NoFunds => "Payment refused",
            Outcome.Warm => "Too warm or humid",
            Outcome.NoRun => "No open piste in reach",
            Outcome.NoCoverage => "No open reservoir in reach",
            Outcome.Dry => "Not enough stored water",
            Outcome.Producing => "Making snow",
            Outcome.Stocked => "Collecting runoff",
            Outcome.Working => "Crew dispatched",
            Outcome.Closed => "Out of service",
            Outcome.Locked => "Research needed",
            Outcome.Deep => "Base deep enough",
            _ => "Awaiting shift"
        };

        // A run's panel says how deep the snow is at the thinnest place. A run the
        // player opened but the snow closed says so first, then what it needs and when
        // the usual weather brings that. Four lines fit.
        internal static InfoPanelContent WithSnow(InfoPanelContent panel, BuildingLifecycle? lifecycle, BuildingClosures closures,
                                                  uint cover, int millimetres, int opensAt, int opensIn)
        {
            bool thin = (Cover)cover == Cover.Thin;
            string depth = (Cover)cover == Cover.Unmeasured ? "Snow not measured yet" :
                thin ? $"{millimetres / 10} of {opensAt / 10} cm of packed snow at the thinnest place" :
                $"{millimetres / 10} cm of packed snow at the thinnest place";
            if (!thin || lifecycle != BuildingLifecycle.Open || closures != BuildingClosures.None)
                return new InfoPanelContent(panel.Title, panel.Subtitle, panel.Badge, $"{panel.Summary}\n{depth}", panel.Detail);
            var badge = new StatusBadge("=", "Closed for now: not enough snow", BadgeTone.Caution);
            string action = panel.Summary.Substring(panel.Summary.LastIndexOf('\n') + 1);
            return new InfoPanelContent(panel.Title, panel.Subtitle, badge, $"{badge.Label}\n{depth}\n{Usually(opensIn)}\n{action}", panel.Detail);
        }

        private static string Usually(int days)
        {
            if (days <= 0)
                return "Rarely opens this season";
            if (days <= 10)
                return days <= 3 ? "Usually opens in a few days" : "Usually opens in about a week";
            return $"Usually opens in about {(days + 3) / 7} weeks";
        }

        public InfoPanelContent Describe(IBuildingView row, InfoPanelContent original)
        {
            int i = Row(row.Id);
            if (i < 0)
                return original;
            var kind = (Service)m_Kind[i];
            var outcome = (Outcome)m_Result[i];
            string result = Result(outcome);
            string cost = KestrelMoney.FormatMoney(m_Cost[i]);
            if (kind == Service.TobogganRun)
            {
                string mended = m_Units[i] == 0 ? result : (m_Units[i] == 1 ? "1 wall or wave mended" : $"{m_Units[i]} walls and waves mended") + (outcome == Outcome.Packed ? "" : "   " + result);
                return new InfoPanelContent(row.Name, original.Subtitle, original.Badge, original.Summary,
                    $"Last evening   {mended}   {cost}\n{original.Detail}");
            }
            if (kind == Service.Piste)
            {
                string last = $"Last night   {result}\n{m_Units[i]} cells   {cost}";
                var panel = new InfoPanelContent(row.Name, original.Subtitle, original.Badge, original.Summary, $"{last}\n{original.Detail}");
                return WithSnow(panel, row.Lifecycle, row.Closures, m_Cover[i], m_Snow[i], m_OpensAt[i], m_OpensIn[i]);
            }

            InternalCalls.Construction_GetOperation(row.Id, out ulong remaining, out _, out _, out long testCost);
            string state = row.Lifecycle == BuildingLifecycle.TestRun ? InfoPanel.TestStatus(remaining) :
                row.Lifecycle == BuildingLifecycle.Closed ? $"Test for {KestrelMoney.FormatMoney(testCost)} before opening" : result;
            string detail = kind switch
            {
                Service.Reservoir => $"{m_Litres[i]:N0} / 2,000,000 L\nFeeds guns within 500 m",
                Service.Depot => $"Last night   {m_Units[i]} crew hours\nRollers or machines required",
                _ when outcome == Outcome.Waiting || outcome == Outcome.Closed => "Within 45 m of a piste\nNeeds a reservoir within 500 m",
                _ => $"Wet bulb {m_Wet[i] / 10.0:F1} °C   Start below -2 °C\nLast hour   {m_Units[i]:N0} L   {cost}"
            };
            string hint = kind switch
            {
                Service.Depot => "Each depot adds one night crew.\nPiste priorities decide who goes first.",
                Service.Reservoir => "Stores local rain and meltwater.\nNearby tanks share one catchment.",
                _ => "Aim at the nearest open piste.\nFull output at -8 °C wet bulb.\nStops at a 50 cm base."
            };
            return new InfoPanelContent(row.Name, $"Snow service   {KestrelMoney.FormatMoney(row.BuildCost)}",
                original.Badge, $"{state}\n{detail}", hint);
        }
    }
}
