namespace Kestrel
{
    /// <summary>
    /// Which build definitions the player may build now: the seam between the build menu
    /// (#1754) and research (#1752). The menu and the tool keys hide a definition whose
    /// <see cref="LockedReason"/> is not null. Affordability is separate: the menu greys an
    /// unaffordable item out and says why, and the module refuses what slips through.
    /// </summary>
    internal interface IBuildAvailability
    {
        /// <summary>Changes whenever any answer may have changed, so the menu re-filters only then.</summary>
        ulong Revision { get; }

        /// <summary>Null when the definition with this stable content ID can be built now;
        /// otherwise why not, in words for the player ("Needs research: Chairlifts (from 1955)").</summary>
        string LockedReason(string definitionId);
    }

    /// <summary>Everything is buildable: the availability for tools and checks that run without
    /// research. The game's build mode uses ResearchAvailability (#1752).</summary>
    internal sealed class AllBuildable : IBuildAvailability
    {
        public static readonly AllBuildable Instance = new AllBuildable();
        public ulong Revision => 0;
        public string LockedReason(string definitionId) => null;
    }
}
