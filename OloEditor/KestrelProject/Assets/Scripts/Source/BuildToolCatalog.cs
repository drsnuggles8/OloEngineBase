using System;

namespace Kestrel
{
    // Presentation selection follows the stable definition ID across catalog loads.
    internal sealed class BuildToolCatalog
    {
        public const int ToolKeys = 9;

        private readonly Func<ulong> m_Revision;
        private readonly Func<(BuildingDefinition[] Buildings, string Problem)> m_Load;
        private readonly IBuildAvailability m_Availability;
        private ulong m_AvailabilityRevision;

        /// <summary>The buildable ones, in key order: MenuOrder, then ID. A definition the
        /// availability locks is left out, so neither a key nor the menu reaches it.</summary>
        public BuildingDefinition[] Buildings { get; private set; } = Array.Empty<BuildingDefinition>();

        /// <summary>The tool line the status shows, or the reason there are no tools.</summary>
        public string ToolList { get; private set; } = "";

        /// <summary>Why there are no buildings, or null.</summary>
        public string Problem { get; private set; }

        /// <summary>True when the content has buildings but the availability locks every one: a
        /// normal state early in a game (research), not a fault.</summary>
        public bool AllLocked { get; private set; }

        /// <summary>The content revision the buildings were read at.</summary>
        public ulong Revision { get; private set; }

        /// <summary>Counts the loads. Changes whenever the buildings were read again, for an
        /// unlock as well as a content change, so a cache of them knows to rebuild.</summary>
        public ulong Generation { get; private set; }

        /// <summary>Every building the content defines, locked ones too: names for what is
        /// already built.</summary>
        public BuildingDefinition[] Defined { get; private set; } = Array.Empty<BuildingDefinition>();

        /// <summary>The selected building's index, or -1.</summary>
        public int Selected { get; private set; } = -1;

        public BuildingDefinition SelectedBuilding => Selected >= 0 ? Buildings[Selected] : null;

        public BuildToolCatalog(Func<ulong> revision, Func<(BuildingDefinition[] Buildings, string Problem)> load,
                                IBuildAvailability availability = null)
        {
            m_Revision = revision ?? throw new ArgumentNullException(nameof(revision));
            m_Load = load ?? throw new ArgumentNullException(nameof(load));
            m_Availability = availability ?? AllBuildable.Instance;
        }

        /// <summary>Why a definition is not offered, or null when it can be built.</summary>
        public string LockedReason(string definitionId) => m_Availability.LockedReason(definitionId);

        public void Load()
        {
            string selectedId = SelectedBuilding?.Id;
            Selected = -1;
            Revision = m_Revision();
            m_AvailabilityRevision = m_Availability.Revision;

            (BuildingDefinition[] buildings, string problem) = m_Load();
            ++Generation;
            Defined = buildings ?? Array.Empty<BuildingDefinition>();
            Buildings = Array.FindAll(buildings ?? Array.Empty<BuildingDefinition>(),
                                      building => m_Availability.LockedReason(building.Id) == null);
            AllLocked = problem == null && buildings != null && buildings.Length > 0 && Buildings.Length == 0;
            Problem = problem ?? (buildings == null || buildings.Length == 0 ? "the content defines no buildings"
                                  : AllLocked ? $"no building is unlocked yet ({m_Availability.LockedReason(buildings[0].Id)})" : null);
            if (Problem != null)
            {
                Buildings = Array.Empty<BuildingDefinition>();
                ToolList = $"No buildings: {Problem}";
                return;
            }

            var tools = new System.Text.StringBuilder();
            for (int i = 0; i < Buildings.Length; ++i)
            {
                tools.Append(i == 0 ? "" : "   ").Append(ToolLabel(i)).Append(' ').Append(Buildings[i].Name);
                if (Buildings[i].Id == selectedId)
                    Selected = i;
            }
            ToolList = tools.ToString();
        }

        /// <summary>Reads the buildings again if the content was rebuilt or the availability
        /// changed since. True when it did.</summary>
        public bool RefreshIfStale()
        {
            if (m_Revision() == Revision && m_Availability.Revision == m_AvailabilityRevision)
                return false;
            Load();
            return true;
        }

        /// <summary>Key 0 to 8 (for keys 1 to 9). Pressing the selected building's key again steps
        /// nine buildings down, wrapping back to the key's first building.</summary>
        public void PressKey(int key)
        {
            if (key < 0 || key >= ToolKeys || key >= Buildings.Length)
                return;
            bool again = Selected >= 0 && Selected % ToolKeys == key;
            int next = again ? Selected + ToolKeys : key;
            Selected = next < Buildings.Length ? next : key;
        }

        public void Cancel() => Selected = -1;

        /// <summary>Select the building with this content ID, as the menu does. False when it is
        /// not offered (unknown, or locked).</summary>
        public bool Select(string definitionId)
        {
            int index = Array.FindIndex(Buildings, building => building.Id == definitionId);
            if (index < 0)
                return false;
            Selected = index;
            return true;
        }

        /// <summary>"1" for the first building on key 1, "1x2" for the one a second press of key 1
        /// reaches (the tenth), and so on.</summary>
        public static string ToolLabel(int index)
        {
            int key = index % ToolKeys + 1;
            int presses = index / ToolKeys + 1;
            return presses == 1 ? key.ToString() : $"{key}x{presses}";
        }
    }
}
