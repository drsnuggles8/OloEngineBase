using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern string Construction_GetPlacementQuote(ulong definition, long quotedCost, float x, float z, out float centerY);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Construction_GetWorldOrigin(out Vector3 origin);
    }

    internal static class ConstructionCommands
    {
        public static Vector3 WorldOrigin
        {
            get
            {
                InternalCalls.Construction_GetWorldOrigin(out Vector3 origin);
                return origin;
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct Placement
        {
            public ulong Definition, Object, Support, TerrainSource, ForestSource;
            public float X, Z;
            public long QuotedCost;
        }

        public static string PlacementRefusal(BuildingDefinition building, Vector3 hit, out float centerY) =>
            InternalCalls.Construction_GetPlacementQuote(building.Reference, building.Cost, hit.X, hit.Z, out centerY);

        public static CommandReceipt Place(BuildingDefinition building, Vector3 hit, ulong replacement = 0) =>
            GameCommands.Submit(replacement == 0 ? "Kestrel.PlaceBuilding" : "Kestrel.ModifyBuilding", new Placement
            {
                Definition = building.Reference, Object = replacement, X = hit.X, Z = hit.Z, QuotedCost = building.Cost
            });

        public static CommandReceipt Undo(ulong id) => GameCommands.Submit("Kestrel.UndoConstruction", id);
        public static CommandReceipt Redo() => GameCommands.Submit("Kestrel.RedoConstruction", 0UL);
        public static CommandReceipt Test(ulong id) => GameCommands.Submit("Kestrel.TestConstruction", id);
        public static CommandReceipt Open(ulong id) => GameCommands.Submit("Kestrel.OpenConstruction", id);
        public static CommandReceipt Close(ulong id) => GameCommands.Submit("Kestrel.CloseConstruction", id);
        public static CommandReceipt Demolish(ulong id) => GameCommands.Submit("Kestrel.DemolishConstruction", id);
    }

    internal sealed class ConstructionView
    {
        private const string Buildings = "Kestrel.Buildings";
        private const string History = "Kestrel.ConstructionHistory";
        private ulong[] m_Ids, m_Definitions, m_BuiltAt;
        private Vector3[] m_Centers, m_Sizes;
        private long[] m_Paid;
        private uint[] m_Lifecycle, m_Closures;
        private uint[] m_Undo, m_Redo;
        private ulong m_HistoryVersion;
        private readonly Dictionary<ulong, string> m_Names = new Dictionary<ulong, string>();
        private ulong m_CatalogGeneration;
        private int m_Count;

        public long Version { get; private set; }
        private ulong m_BuildingVersion;
        public uint Undo => m_Undo?[0] ?? 0;
        public uint Redo => m_Redo?[0] ?? 0;

        public void Refresh(BuildToolCatalog catalog)
        {
            ulong version = GameState.GetVersion(Buildings);
            if (version != m_BuildingVersion)
            {
                m_BuildingVersion = version;
                m_Count = GameState.ReadColumn(Buildings, "Id", ref m_Ids);
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "DefinitionKey", ref m_Definitions));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Center", ref m_Centers));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Size", ref m_Sizes));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Paid", ref m_Paid));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Lifecycle", ref m_Lifecycle));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Closures", ref m_Closures));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "BuiltAt", ref m_BuiltAt));
                ++Version;
            }
            ulong history = GameState.GetVersion(History);
            if (history != m_HistoryVersion)
            {
                m_HistoryVersion = history;
                if (GameState.ReadColumn(History, "Undo", ref m_Undo) == 0)
                    m_Undo = null;
                if (GameState.ReadColumn(History, "Redo", ref m_Redo) == 0)
                    m_Redo = null;
            }
            // Every load, an unlock's included: names come from every defined building.
            if (m_CatalogGeneration != catalog.Generation)
            {
                m_CatalogGeneration = catalog.Generation;
                m_Names.Clear();
                foreach (BuildingDefinition building in catalog.Defined)
                    m_Names[building.Reference] = building.Name;
                ++Version;
            }
        }

        public IEnumerable<BuildingRecord> Records()
        {
            for (int i = 0; i < m_Count; ++i)
            {
                string name = m_Names.TryGetValue(m_Definitions[i], out string label) ? label : "Building";
                yield return new BuildingRecord(m_Ids[i], name, m_Paid[i], m_Centers[i], m_Sizes[i], m_Lifecycle[i], m_Closures[i], m_BuiltAt[i]);
            }
        }

    }
}
