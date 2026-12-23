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
            return true;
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
                return new InfoPanelContent(row.Name, original.Subtitle, original.Badge, original.Summary,
                    $"{last}\n{original.Detail}");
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
