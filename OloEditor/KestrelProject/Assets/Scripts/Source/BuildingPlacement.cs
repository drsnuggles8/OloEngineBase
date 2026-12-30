using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using OloEngine;

namespace Kestrel
{
    internal static partial class InternalCalls
    {
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern bool BuildPreview_GetBuilding(ulong definition, ref Vector3 absoluteBase, float heading, bool valid);
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void BuildPreview_GetHideBuilding();
        [MethodImpl(MethodImplOptions.InternalCall)]
        internal static extern void BuildPreview_GetHide();
    }
    /// <summary>One building the build mode can place: a Building content definition
    /// (Assets/Content/Buildings.olocontent), read through <see cref="BuildingCatalog"/>.</summary>
    internal sealed class BuildingDefinition
    {
        /// <summary>The stable content ID, e.g. kestrel.building.hut.</summary>
        public string Id { get; }
        public string Name { get; }
        public Vector3 Size { get; }
        public long Cost { get; }
        public ulong Reference { get; }
        /// <summary>False for one that has no effect in the game yet: the tools and the menu leave it out.</summary>
        public bool Offered { get; }

        public BuildingDefinition(string id, string name, Vector3 size, long cost, ulong reference, bool offered = true)
        {
            Id = id;
            Name = name;
            Size = size;
            Cost = cost;
            Reference = reference;
            Offered = offered;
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
            var ordered = new List<(long Order, string Id)>(ids.Length);
            foreach (string id in ids)
                ordered.Add((GameContent.GetInteger(id, "MenuOrder"), id));
            ordered.Sort((a, b) => a.Order != b.Order ? a.Order.CompareTo(b.Order) : string.CompareOrdinal(a.Id, b.Id));

            var buildings = new BuildingDefinition[ordered.Count];
            for (int i = 0; i < ordered.Count; ++i)
            {
                string id = ordered[i].Id;
                buildings[i] = new BuildingDefinition(id, GameContent.GetString(id, "Name"), GameContent.GetVector3(id, "Size"),
                                                      GameContent.GetInteger(id, "Cost"), GameContent.GetReference(id), GameContent.GetBool(id, "Offered"));
            }
            if (buildings.Length == 0)
                problem = "the content defines no buildings";
            return buildings;
        }
    }

}
