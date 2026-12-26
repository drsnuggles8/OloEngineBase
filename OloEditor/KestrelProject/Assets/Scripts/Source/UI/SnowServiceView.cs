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
        private enum Service : uint { None, Piste, Depot, Reservoir, Gun }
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

        /// <summary>Whether the player has opened a piste, and whether one of those has the snow it
        /// needs and is not closed for now, as Snow::AnyOpenRun has it. The patrol can still hold it.</summary>
        public (bool Opened, bool Snow) Runs(System.Collections.Generic.IReadOnlyList<IBuildingView> rows)
        {
            bool opened = false, snow = false;
            for (int i = 0; rows != null && i < rows.Count; ++i)
            {
                int row = rows[i].Lifecycle == BuildingLifecycle.Open ? Row(rows[i].Id) : -1;
                if (row < 0 || (Service)m_Kind[row] != Service.Piste)
                    continue;
                opened = true;
                snow |= HasOpenRun(rows[i]);
            }
            return (opened, snow);
        }

        /// <summary>Whether this is a piste the player has opened, with the snow it needs and not closed for now.</summary>
        public bool HasOpenRun(IBuildingView row) =>
            row.Lifecycle == BuildingLifecycle.Open && row.Closures == BuildingClosures.None &&
            Row(row.Id) is var i && i >= 0 && (Service)m_Kind[i] == Service.Piste && (Cover)m_Cover[i] == Cover.Open;

        /// <summary>Whether the player has opened this piste and the snow keeps it shut.</summary>
        public bool IsClosedForSnow(IBuildingView row) =>
            Row(row.Id) is var i && i >= 0 && (Service)m_Kind[i] == Service.Piste && IsClosedForSnow(row.Lifecycle, row.Closures, m_Cover[i]);

        private static bool IsClosedForSnow(BuildingLifecycle? lifecycle, BuildingClosures closures, uint cover) =>
            lifecycle == BuildingLifecycle.Open && closures == BuildingClosures.None && (Cover)cover == Cover.Thin;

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
        public bool HasOrder(ulong id) => Kind(id) == Service.Piste;

        /// <summary>The piste's row, or null for anything else.</summary>
        public PisteService? PisteOf(ulong id)
        {
            int i = Row(id);
            if (i < 0 || (Service)m_Kind[i] != Service.Piste)
                return null;
            return new PisteService
            {
                Grooming = (PisteService.Order)m_Order[i], Result = m_Result[i], Cost = m_Cost[i], IsMeasured = (Cover)m_Cover[i] != Cover.Unmeasured,
                Millimetres = m_Snow[i], OpensAt = m_OpensAt[i], OpensInDays = m_OpensIn[i]
            };
        }

        public CommandReceipt SetGrooming(ulong id, PisteService.Order order) => GameCommands.Submit("Kestrel.SetGrooming",
            new GroomingCommand { Id = id, Priority = (uint)order, Reserved = 0 });

        public InfoPanelContent Describe(IBuildingView row, InfoPanelContent original)
        {
            int i = Row(row.Id);
            if (i < 0)
                return original;
            var kind = (Service)m_Kind[i];
            var outcome = (Outcome)m_Result[i];
            string result = ProblemList.Describe(ProblemText.Snow, (uint)outcome);
            string cost = KestrelMoney.FormatMoney(m_Cost[i]);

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
