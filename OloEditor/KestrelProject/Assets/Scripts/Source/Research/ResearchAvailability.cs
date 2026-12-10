using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// Which build definitions research has unlocked (issue #1752), from the native
    /// Kestrel.Unlocks view. It has the shape of the build menu's IBuildAvailability (#1754):
    /// <see cref="Revision"/> changes whenever an answer may have changed, and
    /// <see cref="LockedReason"/> is null for a definition the player may build now.
    /// It answers from the published view alone, which the world computed from its pinned content,
    /// so it agrees with what native construction accepts even while a definition file is being
    /// edited: a definition the view has no row for is of a type research does not gate.
    /// </summary>
    internal sealed class ResearchAvailability
    {
        public const string UnlocksView = "Kestrel.Unlocks";
        public const string RequiresTechField = "RequiresTech";

        /// <summary>The definition types that name technologies in <see cref="RequiresTechField"/>.</summary>
        public static readonly string[] GatedTypes = { "Building", "LiftType" };

        private readonly ResearchView m_Research = new ResearchView();
        private readonly Dictionary<ulong, (bool Available, ulong Missing)> m_Rows = new Dictionary<ulong, (bool, ulong)>();
        private ulong[] m_Keys, m_Missing;
        private uint[] m_Available;
        private ulong m_ReadVersion = ulong.MaxValue;

        /// <summary>The Kestrel.Unlocks view version: zero until the world publishes it.</summary>
        public ulong Revision => GameState.GetVersion(UnlocksView);

        /// <summary>Null when <paramref name="definitionId"/> can be built now; otherwise why not,
        /// in words for the player, e.g. "Needs research: Ski school (1,500)".</summary>
        public string LockedReason(string definitionId)
        {
            if (string.IsNullOrEmpty(definitionId))
                return null;
            if (Revision == 0)
                return UnpublishedReason(definitionId);
            Read();
            if (!m_Rows.TryGetValue(GameContent.GetReference(definitionId), out (bool Available, ulong Missing) row) || row.Available)
                return null;
            m_Research.Refresh();
            string missingId = m_Research.IdOf(row.Missing);
            ResearchNode node = missingId != null ? m_Research.Find(missingId) : null;
            return node != null ? "Needs research: " + ResearchText.Requirement(node) : "Needs research.";
        }

        // Before the world's first step publishes Kestrel.Unlocks (a build mode loads its tools in
        // OnCreate, earlier): a definition that names no technology needs no research; one that
        // does is locked until the view can say whether research has unlocked it.
        private static string UnpublishedReason(string definitionId)
        {
            try
            {
                return GameContent.GetReferences(definitionId, RequiresTechField).Length == 0
                    ? null
                    : "Research state is not published yet, so this cannot be checked.";
            }
            catch (ArgumentException e) when (e.Message.Contains("has no field"))
            {
                return null; // a type research does not gate
            }
            catch (Exception e) when (e is ArgumentException || e is InvalidOperationException)
            {
                return e.Message; // unknown definition or no content: say so rather than offer it
            }
        }

        /// <summary>The build mode's tools: every building whose technologies are unlocked, in key
        /// order. The catalog reloads when the content or the unlocks change.</summary>
        public static BuildToolCatalog CreateBuildTools(ResearchAvailability availability) => new BuildToolCatalog(
            () => unchecked(GameContent.Revision * 1_000_003UL + availability.Revision),
            () =>
            {
                BuildingDefinition[] buildings = BuildingCatalog.Load(out string problem);
                if (problem != null)
                    return (buildings, problem);
                var offered = new List<BuildingDefinition>(buildings.Length);
                foreach (BuildingDefinition building in buildings)
                {
                    if (availability.LockedReason(building.Id) == null)
                        offered.Add(building);
                }
                return (offered.ToArray(), offered.Count == 0 ? "research has not unlocked any building yet" : null);
            });

        private void Read()
        {
            ulong version = Revision;
            if (version == m_ReadVersion)
                return;
            m_ReadVersion = version;
            m_Rows.Clear();
            int count = GameState.ReadColumn(UnlocksView, "DefinitionKey", ref m_Keys);
            count = Math.Min(count, GameState.ReadColumn(UnlocksView, "Available", ref m_Available));
            count = Math.Min(count, GameState.ReadColumn(UnlocksView, "MissingTech", ref m_Missing));
            for (int i = 0; i < count; ++i)
                m_Rows[m_Keys[i]] = (m_Available[i] != 0, m_Missing[i]);
        }
    }
}
