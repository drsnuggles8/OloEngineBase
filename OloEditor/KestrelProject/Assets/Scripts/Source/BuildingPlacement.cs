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
        public uint DefinitionIndex { get; }

        public BuildingDefinition(string id, string name, Vector3 size, long cost, uint definitionIndex)
        {
            Id = id;
            Name = name;
            Size = size;
            Cost = cost;
            DefinitionIndex = definitionIndex;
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
            var ordered = new List<(long Order, string Id, uint Index)>(ids.Length);
            for (uint index = 0; index < ids.Length; ++index)
                ordered.Add((GameContent.GetInteger(ids[index], "MenuOrder"), ids[index], index));
            ordered.Sort((a, b) => a.Order != b.Order ? a.Order.CompareTo(b.Order) : string.CompareOrdinal(a.Id, b.Id));

            var buildings = new BuildingDefinition[ordered.Count];
            for (int i = 0; i < ordered.Count; ++i)
            {
                string id = ordered[i].Id;
                buildings[i] = new BuildingDefinition(id, GameContent.GetString(id, "Name"), GameContent.GetVector3(id, "Size"),
                                                      GameContent.GetInteger(id, "Cost"), ordered[i].Index);
            }
            if (buildings.Length == 0)
                problem = "the content defines no buildings";
            return buildings;
        }
    }

}
