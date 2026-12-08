using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel
{
    /// <summary>One building the build mode can place: a Building content definition
    /// (Assets/Content/Buildings.olocontent), read through <see cref="BuildingCatalog"/>.</summary>
    internal sealed class BuildingDefinition
    {
        /// <summary>The stable content ID, e.g. kestrel.building.hut.</summary>
        public string Id { get; }
        public string Name { get; }
        public Vector3 Size { get; }
        public long Cost { get; }
        public Vector4 Color { get; }

        public BuildingDefinition(string id, string name, Vector3 size, long cost, Vector4 color)
        {
            Id = id;
            Name = name;
            Size = size;
            Cost = cost;
            Color = color;
        }
    }

    /// <summary>
    /// The buildings the build mode offers, read from the game's content definitions
    /// (issue #1843) instead of C# literals: adding or changing a building is a data
    /// edit. Ordered by their MenuOrder field (key 1 first), then by ID.
    /// </summary>
    internal static class BuildingCatalog
    {
        public const string Type = "Building";

        /// <summary>
        /// The buildings, or none with <paramref name="problem"/> saying why: content
        /// that was refused or is absent leaves the build mode with nothing to place,
        /// and says so, rather than falling back to a built-in list.
        /// </summary>
        public static BuildingDefinition[] Load(out string problem)
        {
            problem = null;
            // One content read: GetIds checks the definition files once, and the field
            // getters below read the content it saw. Content refused at that check
            // (an edit can break a file at any moment) is a problem to report, not an
            // exception out of the build mode.
            string[] ids;
            try
            {
                ids = GameContent.GetIds(Type);
            }
            catch (InvalidOperationException e)
            {
                problem = GameContent.UnavailableReason ?? e.Message;
                return Array.Empty<BuildingDefinition>();
            }
            var ordered = new List<KeyValuePair<long, string>>(ids.Length);
            foreach (string id in ids)
                ordered.Add(new KeyValuePair<long, string>(GameContent.GetInteger(id, "MenuOrder"), id));
            ordered.Sort((a, b) => a.Key != b.Key ? a.Key.CompareTo(b.Key) : string.CompareOrdinal(a.Value, b.Value));

            var buildings = new BuildingDefinition[ordered.Count];
            for (int i = 0; i < ordered.Count; ++i)
            {
                string id = ordered[i].Value;
                buildings[i] = new BuildingDefinition(id, GameContent.GetString(id, "Name"), GameContent.GetVector3(id, "Size"),
                                                      GameContent.GetInteger(id, "Cost"), GameContent.GetVector4(id, "Color"));
            }
            if (buildings.Length == 0)
                problem = "the content defines no buildings";
            return buildings;
        }
    }

    internal sealed class BuildingSite
    {
        private readonly List<BuildingPlacement> m_Placements = new List<BuildingPlacement>();
        private readonly Func<Vector2, Vector3?> m_SampleNormal;
        public long Balance { get; private set; }

        /// <summary>Placed buildings, oldest first; read only.</summary>
        public IReadOnlyList<BuildingPlacement> Placements => m_Placements;

        /// <summary>Changes whenever a building is placed or removed.</summary>
        public long Version { get; private set; }

        public BuildingSite(long balance, Func<Vector2, Vector3?> sampleNormal)
        {
            Balance = balance;
            m_SampleNormal = sampleNormal;
        }

        public BuildValidity Check(BuildFootprint footprint, long cost)
        {
            const float cos18Degrees = 0.9510565f;
            BuildValidity slope = footprint.CheckSlope(m_SampleNormal, cos18Degrees);
            if (slope != BuildValidity.Valid)
                return slope;

            foreach (BuildingPlacement placement in m_Placements)
            {
                if (footprint.Overlaps(placement.Footprint))
                    return BuildValidity.Occupied;
            }
            return cost <= Balance ? BuildValidity.Valid : BuildValidity.Unaffordable;
        }

        public void Record(BuildingPlacement placement, long cost)
        {
            m_Placements.Add(placement);
            Balance -= cost;
            ++Version;
        }

        public void Remove(BuildingPlacement placement, long cost)
        {
            m_Placements.Remove(placement);
            Balance += cost;
            ++Version;
        }
    }

    internal sealed class BuildingPlacement : IBuildCommand, IContentPriced
    {
        private readonly BuildingSite m_Site;
        private readonly BuildingDefinition m_Definition;
        private readonly Action<Vector3, Vector3, bool> m_ShowGhost;
        private Entity m_Entity;
        private bool m_Applied;

        public BuildFootprint Footprint { get; }
        public Vector3 Center { get; }
        public string Name => m_Definition.Name;
        public long Cost => m_Definition.Cost;
        public Vector3 Size => m_Definition.Size;
        /// <summary>The placed entity's ID; it stays the same across undo and redo.</summary>
        public ulong EntityId => m_Entity?.ID ?? 0;

        /// <summary>The content revision (GameContent.Revision) the placement was priced under.
        /// A redo is refused once the content has changed since.</summary>
        public ulong ContentRevision { get; }

        public BuildingPlacement(BuildingSite site, BuildingDefinition definition, Vector3 groundPoint,
                                 Action<Vector3, Vector3, bool> showGhost, ulong contentRevision = 0)
        {
            ContentRevision = contentRevision;
            m_Site = site;
            m_Definition = definition;
            m_ShowGhost = showGhost;
            Center = new Vector3(groundPoint.X, groundPoint.Y + definition.Size.Y * 0.5f, groundPoint.Z);
            Footprint = new BuildFootprint(new Vector2(groundPoint.X, groundPoint.Z),
                                          new Vector2(definition.Size.X * 0.5f, definition.Size.Z * 0.5f));
        }

        public BuildPreview Preview() => new BuildPreview(m_Site.Check(Footprint, m_Definition.Cost), m_Definition.Cost);

        public void ShowGhost(BuildPreview preview) => m_ShowGhost(Center, m_Definition.Size, preview.CanCommit);

        public bool TryCommit(long cost)
        {
            if (m_Applied || m_Site.Check(Footprint, cost) != BuildValidity.Valid)
                return false;

            Entity entity = Scene.CreateBuildBox(m_Definition.Name, Center, m_Definition.Size,
                                                 m_Definition.Color, m_Entity?.ID ?? 0);
            if (entity == null)
                return false;

            m_Entity = entity;
            m_Applied = true;
            m_Site.Record(this, cost);
            return true;
        }

        public bool TryRevert(long cost)
        {
            if (!m_Applied)
                return false;

            m_Entity.Destroy();
            m_Applied = false;
            m_Site.Remove(this, cost);
            return true;
        }
    }
}
