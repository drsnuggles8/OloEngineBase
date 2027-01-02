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
        internal static extern string Construction_GetPlacementQuote(ulong definition, ulong replacement, float x, float z, float heading, out long cost, out long earthworks,
                                                                     out float centerY, out ulong terrainSource, out ulong forestSource);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Construction_GetPreviewPad(int index, out Vector3 center, out Vector2 size, out float heading);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void Construction_GetWorldOrigin(out Vector3 origin);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool Construction_GetBase(out Vector2 center, out Vector2 stop);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern ulong Construction_GetDeparture(ulong id, uint undo, out uint closing, out uint waits);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Construction_GetOperation(ulong id, out ulong remaining, out uint cause, out uint committed, out long testCost);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Construction_GetTestDuration();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern float Construction_GetTestProgress(ulong id);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern float Ui_GetRenderedFontSize(float authoredFontSize);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern uint Guests_GetToleratedWaitMinutes();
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

        /// <summary>The native record kinds, value for value Construction::Kind.</summary>
        internal enum Kind : uint
        {
            Building = 0,
            Lift = 1,
            Trail = 2,
            Grade = 3,
            Clear = 4
        }

        /// <summary>The records a placement relies on: the module's SiteUse.</summary>
        internal struct Uses
        {
            public ulong Support, TerrainSource, ForestSource;
        }

        internal const int MaxShapePoints = 16;

        // Construction::PlacementCommand, field for field (192 bytes).
        [StructLayout(LayoutKind.Sequential)]
        internal struct Placement
        {
            public ulong Definition, Object, Support, TerrainSource, ForestSource;
            public long QuotedCost;
            public uint Kind, PointCount;
            public float HalfWidth, TargetHeight;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = MaxShapePoints * 2)]
            public float[] Points;
        }

        /// <summary>The native preview of a building at one point, new or in the place of another.</summary>
        internal struct BuildingQuote
        {
            /// <summary>Null when it can be placed, else the reason.</summary>
            public string Refusal;
            /// <summary>The whole price, earthworks included; 0 when refused before it was known.</summary>
            public long Cost;
            /// <summary>The part of the price that levels the ground under it (#2157).</summary>
            public long Earthworks;
            public float CenterY;
            /// <summary>The grading and forest clearing the footprint lies on, which the placement must send.</summary>
            public Uses Uses;
        }

        public static BuildingQuote QuoteBuilding(BuildingDefinition building, Vector3 hit, ulong replacement = 0, float heading = 0.0f)
        {
            var quote = new BuildingQuote();
            quote.Refusal = InternalCalls.Construction_GetPlacementQuote(building.Reference, replacement, hit.X, hit.Z, heading, out quote.Cost,
                                                                         out quote.Earthworks, out quote.CenterY, out quote.Uses.TerrainSource, out quote.Uses.ForestSource);
            return quote;
        }

        /// <summary>The price as the build tools show it: the earthworks and the forest clearing in it on their
        /// own when there are any.</summary>
        public static string PriceText(long cost, long earthworks, long clearing = 0)
        {
            string text = $"Cost {KestrelMoney.FormatMoney(cost)}";
            string parts = earthworks > 0 ? $"earthworks {KestrelMoney.FormatMoney(earthworks)}" : "";
            if (clearing > 0)
                parts += (parts.Length > 0 ? ", " : "") + $"clearing {KestrelMoney.FormatMoney(clearing)}";
            return parts.Length > 0 ? $"{text} ({parts})" : text;
        }

        /// <summary>Places a building at the hit point, or replaces `replacement` with it, at the quoted price
        /// and on the quoted sources, so the module checks both against the ground as it is then.</summary>
        public static CommandReceipt Place(BuildingDefinition building, Vector3 hit, BuildingQuote quote, ulong replacement = 0, float heading = 0.0f)
        {
            var placement = new Placement
            {
                Definition = building.Reference, Object = replacement, Support = quote.Uses.Support,
                TerrainSource = quote.Uses.TerrainSource, ForestSource = quote.Uses.ForestSource, QuotedCost = quote.Cost, Kind = (uint)Kind.Building, PointCount = 1,
                TargetHeight = heading,
                Points = new float[MaxShapePoints * 2]
            };
            placement.Points[0] = hit.X;
            placement.Points[1] = hit.Z;
            return GameCommands.Submit(replacement == 0 ? "Kestrel.PlaceConstruction" : "Kestrel.ModifyConstruction", placement);
        }

        public static CommandReceipt Undo(ulong id) => GameCommands.Submit("Kestrel.UndoConstruction", id);
        public static CommandReceipt Redo() => GameCommands.Submit("Kestrel.RedoConstruction", 0UL);
        public static CommandReceipt Test(ulong id) => GameCommands.Submit("Kestrel.TestConstruction", id);
        public static CommandReceipt Open(ulong id) => GameCommands.Submit("Kestrel.OpenConstruction", id);
        public static CommandReceipt Close(ulong id) => GameCommands.Submit("Kestrel.CloseConstruction", id);
        public static CommandReceipt Extend(ulong id) => GameCommands.Submit("Kestrel.ExtendConstruction", id);
        public static CommandReceipt Demolish(ulong id) => GameCommands.Submit("Kestrel.DemolishConstruction", id);
    }

    internal sealed class ConstructionView
    {
        private const string Buildings = "Kestrel.ConstructionRecords";
        private const string History = "Kestrel.ConstructionHistory";
        private ulong[] m_Ids, m_Definitions, m_BuiltAt;
        private Vector3[] m_Centers, m_Sizes;
        private float[] m_Headings;
        private long[] m_Paid;
        private uint[] m_Kinds, m_Lifecycle, m_Closures, m_Extended;
        private uint[] m_Undo, m_Undoable, m_Redo;
        private ulong m_HistoryVersion;
        private readonly Dictionary<ulong, string> m_Names = new Dictionary<ulong, string>();
        private readonly Dictionary<ulong, string> m_DefinitionIds = new Dictionary<ulong, string>();
        // A named piste can be edited without changing its construction ID.
        private Dictionary<ulong, string> m_TrailNames = new Dictionary<ulong, string>();
        private Dictionary<ulong, string> m_NextNames = new Dictionary<ulong, string>();
        private ulong m_CatalogGeneration;
        private int m_Count;

        public readonly SnowServiceView Snow = new SnowServiceView();
        public readonly SkiSchoolView SkiSchool = new SkiSchoolView();
        /// <summary>A lift, a named piste or any building: what the player tests, opens and closes.</summary>
        public bool HasActions(ulong id) => IsRouteAsset(id) || IsBuilding(id);
        public long Version { get; private set; }
        /// <summary>Changes only with what is built, opened or closed, not with the snow or the ski school's figures.</summary>
        public ulong BuiltVersion => m_BuildingVersion;
        private ulong m_BuildingVersion, m_GivenNames;
        /// <summary>Changes with whatever is built, moved or taken down.</summary>
        public ulong BuildingVersion => m_BuildingVersion;
        public uint Undo => m_Undo?[0] ?? 0;
        /// <summary>The undo steps that can still be undone: never opened, nothing relies on them.
        /// What the status line counts.</summary>
        public uint Undoable => m_Undoable?[0] ?? 0;
        public uint Redo => m_Redo?[0] ?? 0;

        public void Refresh(BuildToolCatalog catalog)
        {
            if (Snow.Refresh())
                ++Version;
            if (SkiSchool.Refresh())
                ++Version;
            ulong version = GameState.GetVersion(Buildings);
            if (version != m_BuildingVersion)
            {
                m_BuildingVersion = version;
                m_Count = GameState.ReadColumn(Buildings, "Id", ref m_Ids);
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Kind", ref m_Kinds));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "DefinitionKey", ref m_Definitions));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Center", ref m_Centers));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Size", ref m_Sizes));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Heading", ref m_Headings));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Paid", ref m_Paid));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Lifecycle", ref m_Lifecycle));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Closures", ref m_Closures));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "BuiltAt", ref m_BuiltAt));
                m_Count = Math.Min(m_Count, GameState.ReadColumn(Buildings, "Extended", ref m_Extended));
                RefreshTrailNames();
                ++Version;
            }
            ulong given = GivenNames.Revision;
            if (given != m_GivenNames)
            {
                m_GivenNames = given;
                ++Version;
            }
            ulong history = GameState.GetVersion(History);
            if (history != m_HistoryVersion)
            {
                m_HistoryVersion = history;
                if (GameState.ReadColumn(History, "Undo", ref m_Undo) == 0)
                    m_Undo = null;
                if (GameState.ReadColumn(History, "Undoable", ref m_Undoable) == 0)
                    m_Undoable = null;
                if (GameState.ReadColumn(History, "Redo", ref m_Redo) == 0)
                    m_Redo = null;
            }
            // Every load, an unlock's included: names come from every defined building.
            if (m_CatalogGeneration != catalog.Generation)
            {
                m_CatalogGeneration = catalog.Generation;
                m_Names.Clear();
                m_DefinitionIds.Clear();
                foreach (BuildingDefinition building in catalog.Defined)
                {
                    m_Names[building.Reference] = building.Name;
                    m_DefinitionIds[building.Reference] = building.Id;
                }
                ++Version;
            }
        }

        private static string KindName(uint kind)
        {
            switch ((ConstructionCommands.Kind)kind)
            {
                case ConstructionCommands.Kind.Lift: return "Lift";
                case ConstructionCommands.Kind.Trail: return "Trail";
                case ConstructionCommands.Kind.Grade: return "Grading";
                case ConstructionCommands.Kind.Clear: return "Forest clearing";
                default: return "Building";
            }
        }

        private void RefreshTrailNames()
        {
            string[] column = null;
            m_NextNames.Clear();
            for (int i = 0; i < m_Count; ++i)
            {
                if (m_Kinds[i] != (uint)ConstructionCommands.Kind.Trail)
                    continue;
                column ??= InternalCalls.Trail_GetNames();
                string name = column != null && i < column.Length ? column[i] : null;
                m_NextNames.Add(m_Ids[i], name);
            }
            (m_TrailNames, m_NextNames) = (m_NextNames, m_TrailNames);
        }

        public bool IsLift(ulong id) => KindOf(id) == ConstructionCommands.Kind.Lift;

        /// <summary>A placed building of any definition: it is tested, then opened.</summary>
        public bool IsBuilding(ulong id) => KindOf(id) == ConstructionCommands.Kind.Building;

        /// <summary>A levelled place or a clearing: it lies on the ground, whatever stands there.</summary>
        public bool IsGroundWork(ulong id) => KindOf(id) == ConstructionCommands.Kind.Grade || KindOf(id) == ConstructionCommands.Kind.Clear;

        private ConstructionCommands.Kind? KindOf(ulong id)
        {
            for (int i = 0; i < m_Count; ++i)
                if (m_Ids[i] == id)
                    return (ConstructionCommands.Kind)m_Kinds[i];
            return null;
        }

        /// <summary>How far a building is turned about the vertical axis, in radians.</summary>
        public float HeadingOf(ulong id)
        {
            for (int i = 0; i < m_Count; ++i)
                if (m_Ids[i] == id)
                    return m_Headings[i];
            return 0;
        }

        /// <summary>The content ID a record was built from, or null.</summary>
        public string DefinitionOf(ulong id)
        {
            for (int i = 0; i < m_Count; ++i)
                if (m_Ids[i] == id)
                    return m_DefinitionIds.TryGetValue(m_Definitions[i], out string definition) ? definition : null;
            return null;
        }

        /// <summary>Whether a building can still be extended, the seats inside it then has and the cost in whole units (#2318).</summary>
        public bool CanExtend(ulong id, out long extendedSeats, out long extensionCost)
        {
            extendedSeats = 0;
            extensionCost = 0;
            for (int i = 0; i < m_Count; ++i)
            {
                if (m_Ids[i] != id)
                    continue;
                if ((ConstructionCommands.Kind)m_Kinds[i] != ConstructionCommands.Kind.Building || (m_Extended != null && m_Extended[i] != 0))
                    return false;
                if (!m_DefinitionIds.TryGetValue(m_Definitions[i], out string defId))
                    return false;
                try
                {
                    extendedSeats = GameContent.GetInteger(defId, "ExtendedSeatsInside");
                    extensionCost = GameContent.GetInteger(defId, "ExtensionCost");
                    return extendedSeats > 0 && extensionCost > 0;
                }
                catch (InvalidOperationException)
                {
                    return false;
                }
            }
            return false;
        }

        public bool IsRouteAsset(ulong id) => IsNamedTrail(id) || IsLift(id);

        public bool IsNamedTrail(ulong id) => m_TrailNames.TryGetValue(id, out string name) && name != null;

        public IEnumerable<BuildingRecord> Records()
        {
            for (int i = 0; i < m_Count; ++i)
            {
                string name = m_Names.TryGetValue(m_Definitions[i], out string label) ? label : KindName(m_Kinds[i]);
                if (m_TrailNames.TryGetValue(m_Ids[i], out string trailName) && trailName != null)
                    name = trailName;
                if (m_Kinds[i] == (uint)ConstructionCommands.Kind.Lift)
                    name = $"Lift #{m_Ids[i]}";
                name = GivenNames.Of(m_Ids[i], name);
                yield return new BuildingRecord(m_Ids[i], name, m_Paid[i], m_Centers[i], m_Sizes[i], m_Lifecycle[i], m_Closures[i], m_BuiltAt[i]);
            }
        }

    }
}
