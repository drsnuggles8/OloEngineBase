using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    internal static class ConstructionCommands
    {
        [StructLayout(LayoutKind.Sequential)]
        internal struct Placement
        {
            public ulong Revision, Object, Support, TerrainSource, ForestSource;
            public float X, Z;
            public uint Definition, Reserved;
        }

        public static CommandReceipt Place(BuildingDefinition building, ulong revision, Vector3 hit, ulong replacement = 0) =>
            GameCommands.Submit(replacement == 0 ? "Kestrel.PlaceBuilding" : "Kestrel.ModifyBuilding", new Placement
            {
                Revision = revision, Object = replacement, X = hit.X, Z = hit.Z, Definition = building.DefinitionIndex
            });

        public static CommandReceipt Undo() => GameCommands.Submit("Kestrel.UndoConstruction", 0UL);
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
        private const string Obstacles = "Kestrel.ConstructionObstacles";
        private ulong[] m_Ids, m_Definitions;
        private Vector3[] m_Centers, m_Sizes;
        private long[] m_Paid;
        private uint[] m_Undo, m_Redo;
        private ulong m_HistoryVersion;
        private Vector3[] m_ObstacleCenters, m_ObstacleSizes;
        private ulong m_ObstacleVersion;
        private int m_ObstacleCount;
        private readonly KestrelLedgerBalances m_Ledger = new KestrelLedgerBalances();
        private readonly Dictionary<ulong, string> m_Names = new Dictionary<ulong, string>();
        private ulong m_ContentRevision;
        private int m_Count;

        public long Version { get; private set; }
        private ulong m_BuildingVersion;
        public uint Undo => m_Undo?[0] ?? 0;
        public uint Redo => m_Redo?[0] ?? 0;
        public long Cash => m_Ledger.ReadSliceCash();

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
            ulong obstacles = GameState.GetVersion(Obstacles);
            if (obstacles != m_ObstacleVersion)
            {
                m_ObstacleVersion = obstacles;
                m_ObstacleCount = Math.Min(GameState.ReadColumn(Obstacles, "Center", ref m_ObstacleCenters),
                                           GameState.ReadColumn(Obstacles, "Size", ref m_ObstacleSizes));
            }
            if (m_ContentRevision != catalog.Revision)
            {
                m_ContentRevision = catalog.Revision;
                foreach (BuildingDefinition building in catalog.Buildings)
                    m_Names[DefinitionKey(building.Id)] = building.Name;
                ++Version;
            }
        }

        public IEnumerable<BuildingRecord> Records()
        {
            for (int i = 0; i < m_Count; ++i)
            {
                string name = m_Names.TryGetValue(m_Definitions[i], out string label) ? label : "Building";
                yield return new BuildingRecord(m_Ids[i], name, m_Paid[i], m_Centers[i], m_Sizes[i]);
            }
        }

        public bool Overlaps(BuildFootprint footprint) => Overlaps(footprint, m_Centers, m_Sizes, m_Count) ||
                                                          Overlaps(footprint, m_ObstacleCenters, m_ObstacleSizes, m_ObstacleCount);

        private static bool Overlaps(BuildFootprint footprint, Vector3[] centers, Vector3[] sizes, int count)
        {
            for (int i = 0; i < count; ++i)
            {
                var other = new BuildFootprint(new Vector2(centers[i].X, centers[i].Z), new Vector2(sizes[i].X * 0.5f, sizes[i].Z * 0.5f));
                if (footprint.Overlaps(other))
                    return true;
            }
            return false;
        }

        internal static ulong DefinitionKey(string id)
        {
            ulong hash = 14695981039346656037UL;
            foreach (byte value in Encoding.UTF8.GetBytes(id))
                hash = unchecked((hash ^ value) * 1099511628211UL);
            return hash;
        }
    }
}
