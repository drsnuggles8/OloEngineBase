using System;
using OloEngine;

namespace Kestrel
{
    /// <summary>A build command priced under one version of the game's content.</summary>
    internal interface IContentPriced
    {
        /// <summary>The content revision (GameContent.Revision) the command was charged under.</summary>
        ulong ContentRevision { get; }
    }

    /// <summary>
    /// The build mode's buildings and the rules that keep what it charges on the content the
    /// fingerprint names (issue #1843): the catalog is read again whenever the content revision
    /// moves, a paid click or redo checks the revision first, and a redo replays only a command
    /// priced under the current content. Keys 1 to 9 select buildings; pressing a key again steps
    /// nine further down the list. It touches no scene, so BuildModeChecks drives it in the real
    /// Mono runtime with the revision and the loader replaced.
    /// </summary>
    internal sealed class BuildToolCatalog
    {
        public const int ToolKeys = 9;

        private readonly Func<ulong> m_Revision;
        private readonly Func<(BuildingDefinition[] Buildings, string Problem)> m_Load;

        /// <summary>In key order: MenuOrder, then ID.</summary>
        public BuildingDefinition[] Buildings { get; private set; } = Array.Empty<BuildingDefinition>();

        /// <summary>The tool line the status shows, or the reason there are no tools.</summary>
        public string ToolList { get; private set; } = "";

        /// <summary>Why there are no buildings, or null.</summary>
        public string Problem { get; private set; }

        /// <summary>The content revision the buildings were read at.</summary>
        public ulong Revision { get; private set; }

        /// <summary>The selected building's index, or -1.</summary>
        public int Selected { get; private set; } = -1;

        public BuildingDefinition SelectedBuilding => Selected >= 0 ? Buildings[Selected] : null;

        public BuildToolCatalog(Func<ulong> revision, Func<(BuildingDefinition[] Buildings, string Problem)> load)
        {
            m_Revision = revision ?? throw new ArgumentNullException(nameof(revision));
            m_Load = load ?? throw new ArgumentNullException(nameof(load));
        }

        /// <summary>
        /// Reads the buildings again. A selected tool follows its building's ID, or is dropped when
        /// the building is gone. Redo steps are dropped: they would replay a quote from older
        /// content. Undo steps stay, so an undo still refunds what was charged.
        /// </summary>
        public void Load(BuildHistory history)
        {
            string selectedId = SelectedBuilding?.Id;
            Selected = -1;
            Revision = m_Revision();
            history?.ClearRedo();
            (BuildingDefinition[] buildings, string problem) = m_Load();
            Buildings = buildings ?? Array.Empty<BuildingDefinition>();
            Problem = problem ?? (Buildings.Length == 0 ? "the content defines no buildings" : null);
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

        /// <summary>Reads the buildings again if the content was rebuilt since. True when it did.</summary>
        public bool RefreshIfStale(BuildHistory history)
        {
            if (m_Revision() == Revision)
                return false;
            Load(history);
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

        /// <summary>
        /// The click that pays for a building: check the content first (refused content clears the
        /// tools, a building that is gone drops its tool), then confirm a placement of the selected
        /// building priced under the content now held. <paramref name="makePlacement"/> builds the
        /// command from the definition and that content revision. Null when there is no building to
        /// place; otherwise the command and whether the history accepted it.
        /// </summary>
        public (IBuildCommand Command, bool Placed)? TryPlace(BuildHistory history, Func<BuildingDefinition, ulong, IBuildCommand> makePlacement)
        {
            if (history == null)
                throw new ArgumentNullException(nameof(history));
            if (makePlacement == null)
                throw new ArgumentNullException(nameof(makePlacement));
            RefreshIfStale(history);
            if (Selected < 0)
                return null;
            IBuildCommand command = makePlacement(SelectedBuilding, Revision);
            return (command, history.TryConfirm(command));
        }

        /// <summary>Only a command priced under the content the catalog holds may be replayed.</summary>
        public bool RedoStillApplies(IBuildCommand command) =>
            command is IContentPriced priced && priced.ContentRevision == Revision;

        /// <summary>A redo pays at its original quote: check the content first, then replay only a
        /// command priced under it. An undo made after a content change puts an older command back
        /// on the redo stack, which is why the check is per command.</summary>
        public bool TryRedo(BuildHistory history)
        {
            if (history == null)
                throw new ArgumentNullException(nameof(history));
            RefreshIfStale(history);
            return history.TryRedo(RedoStillApplies);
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
