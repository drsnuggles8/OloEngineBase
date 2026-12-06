using System;
using System.Text;
using OloEngine;

namespace Kestrel
{
    // The build mode's content rules (#1843), driven in the real Mono runtime by
    // OloEngine-Tests' KestrelBuildMode.ContentChangesReachEveryChargeAndRedo, which
    // loads Kestrel-Scripting.dll and calls Run(). The content revision and the
    // catalog loader are replaced, and a placement is a fake command that charges a
    // ledger, so every path runs without a scene: a click before the next poll, a
    // refusal, redo after an undo that follows a cost change or a refusal, keys past
    // nine, and the selection across a reload. Run() throws listing each failure.
    public static class BuildModeChecks
    {
        private static readonly StringBuilder s_Failures = new StringBuilder();

        // The content as the loader sees it, changed by the checks.
        private sealed class FakeContent
        {
            public ulong Revision = 1;
            public BuildingDefinition[] Buildings;
            public string Problem;

            public BuildToolCatalog NewCatalog() => new BuildToolCatalog(() => Revision, () => (Buildings, Problem));

            public void Change(BuildingDefinition[] buildings)
            {
                Buildings = buildings;
                Problem = null;
                ++Revision;
            }

            public void Refuse(string problem)
            {
                Buildings = null;
                Problem = problem;
                ++Revision;
            }
        }

        // A placement that charges a ledger at its quote, as BuildingPlacement charges the site.
        private sealed class FakePlacement : IBuildCommand, IContentPriced
        {
            private readonly Ledger m_Ledger;
            private readonly long m_Cost;
            public ulong ContentRevision { get; }

            public FakePlacement(Ledger ledger, BuildingDefinition definition, ulong revision)
            {
                m_Ledger = ledger;
                m_Cost = definition.Cost;
                ContentRevision = revision;
            }

            public BuildPreview Preview() => new BuildPreview(BuildValidity.Valid, m_Cost);
            public void ShowGhost(BuildPreview preview) { }

            public bool TryCommit(long cost)
            {
                m_Ledger.Balance -= cost;
                return true;
            }

            public bool TryRevert(long cost)
            {
                m_Ledger.Balance += cost;
                return true;
            }
        }

        private sealed class Ledger
        {
            public long Balance = 10000;
        }

        public static void Run()
        {
            s_Failures.Clear();
            AClickBeforeTheNextPollChargesTheCurrentCost();
            RefusedContentClearsTheToolsBeforeAnythingIsCharged();
            RedoAfterAnUndoThatFollowsACostChangeIsRefused();
            RedoAfterAnUndoThatFollowsARefusalIsRefused();
            RedoOfUnchangedContentStillReplaysTheOriginalQuote();
            KeysReachEveryBuilding();
            TheSelectionFollowsItsBuildingAcrossAReload();
            if (s_Failures.Length > 0)
                throw new InvalidOperationException("Kestrel build mode checks failed:\n" + s_Failures);
        }

        private static BuildingDefinition Building(string name, long cost) =>
            new BuildingDefinition("kestrel.building." + name.ToLowerInvariant().Replace(' ', '_'), name,
                                   new Vector3(7, 4, 7), cost, new Vector4(0.5f, 0.5f, 0.5f, 1));

        private static BuildingDefinition[] Slice(long hutCost) => new[]
        {
            Building("Ticket office", 450), Building("Ski school", 800), Building("Restaurant", 1600),
            Building("Parking", 600), Building("Hut", hutCost)
        };

        // A paid click through the production path, BuildToolCatalog.TryPlace, as
        // StrategyBuildMode makes it; only the placement is the fake one.
        private static bool Click(BuildToolCatalog catalog, BuildHistory history, Ledger ledger)
        {
            var placed = catalog.TryPlace(history, (building, revision) => new FakePlacement(ledger, building, revision));
            return placed != null && placed.Value.Placed;
        }

        private static void AClickBeforeTheNextPollChargesTheCurrentCost()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            var history = new BuildHistory();
            var ledger = new Ledger();
            catalog.Load(history);
            catalog.PressKey(4); // the hut
            content.Change(Slice(300)); // edited and rebuilt; no poll has run yet
            Expect(Click(catalog, history, ledger), "the click places the hut");
            ExpectEqual(10000L - 300, ledger.Balance, "the click charges the cost the content has now");
            ExpectEqual("kestrel.building.hut", catalog.SelectedBuilding?.Id, "the hut stays selected across the re-read");
        }

        private static void RefusedContentClearsTheToolsBeforeAnythingIsCharged()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            var history = new BuildHistory();
            var ledger = new Ledger();
            catalog.Load(history);
            catalog.PressKey(4);
            content.Refuse("Buildings.olocontent:14: kestrel.building.hut.Cost: is -1");
            Expect(!Click(catalog, history, ledger), "nothing is placed once the content is refused");
            ExpectEqual(10000L, ledger.Balance, "nothing is charged");
            ExpectEqual(-1, catalog.Selected, "the tool is cleared");
            ExpectEqual(0, catalog.Buildings.Length, "no building is offered");
            Expect(catalog.ToolList.Contains("kestrel.building.hut.Cost"), $"the status says why: '{catalog.ToolList}'");
        }

        private static void RedoAfterAnUndoThatFollowsACostChangeIsRefused()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            var history = new BuildHistory();
            var ledger = new Ledger();
            catalog.Load(history);
            catalog.PressKey(4);
            Expect(Click(catalog, history, ledger), "the hut is placed for 250");
            content.Change(Slice(300));
            catalog.RefreshIfStale(history); // the poll sees the change
            Expect(history.TryUndo(), "the hut is undone after the change");
            ExpectEqual(10000L, ledger.Balance, "the undo refunds the 250 that was charged");
            Expect(!catalog.TryRedo(history), "the redo of a placement priced under older content is refused");
            ExpectEqual(10000L, ledger.Balance, "the refused redo charges nothing");
            ExpectEqual(0, history.RedoCount, "the redo steps are dropped");
        }

        private static void RedoAfterAnUndoThatFollowsARefusalIsRefused()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            var history = new BuildHistory();
            var ledger = new Ledger();
            catalog.Load(history);
            catalog.PressKey(4);
            Expect(Click(catalog, history, ledger), "the hut is placed");
            content.Refuse("TechTree.olocontent: could not be read");
            catalog.RefreshIfStale(history);
            Expect(history.TryUndo(), "the hut is undone after the refusal");
            Expect(!catalog.TryRedo(history), "no redo restores a building under refused content");
            ExpectEqual(10000L, ledger.Balance, "the undo refunded the charge and the redo charged nothing");
        }

        private static void RedoOfUnchangedContentStillReplaysTheOriginalQuote()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            var history = new BuildHistory();
            var ledger = new Ledger();
            catalog.Load(history);
            catalog.PressKey(4);
            Expect(Click(catalog, history, ledger), "the hut is placed");
            Expect(history.TryUndo(), "and undone");
            Expect(catalog.TryRedo(history), "the redo of unchanged content is replayed");
            ExpectEqual(10000L - 250, ledger.Balance, "at the quote it was placed with");
        }

        private static void KeysReachEveryBuilding()
        {
            var buildings = new BuildingDefinition[11];
            for (int i = 0; i < buildings.Length; ++i)
                buildings[i] = Building("Building " + i, 100 + i);
            var content = new FakeContent { Buildings = buildings };
            var catalog = content.NewCatalog();
            catalog.Load(new BuildHistory());
            catalog.PressKey(0);
            ExpectEqual(0, catalog.Selected, "key 1 selects the first building");
            catalog.PressKey(0);
            ExpectEqual(9, catalog.Selected, "key 1 again selects the tenth");
            catalog.PressKey(0);
            ExpectEqual(0, catalog.Selected, "and again wraps back, as there is no nineteenth");
            catalog.PressKey(1);
            catalog.PressKey(1);
            ExpectEqual(10, catalog.Selected, "key 2 twice selects the eleventh");
            Expect(catalog.ToolList.Contains("1x2 Building 9") && catalog.ToolList.Contains("2x2 Building 10"),
                   $"the status labels them: '{catalog.ToolList}'");
            catalog.PressKey(2);
            catalog.PressKey(2);
            ExpectEqual(2, catalog.Selected, "a key with no second building stays on its first");
        }

        private static void TheSelectionFollowsItsBuildingAcrossAReload()
        {
            var content = new FakeContent { Buildings = Slice(250) };
            var catalog = content.NewCatalog();
            catalog.Load(new BuildHistory());
            catalog.PressKey(1); // the ski school
            var reordered = new BuildingDefinition[6];
            reordered[0] = Building("Chapel", 900);
            Array.Copy(Slice(250), 0, reordered, 1, 5);
            content.Change(reordered);
            catalog.RefreshIfStale(new BuildHistory());
            ExpectEqual("kestrel.building.ski_school", catalog.SelectedBuilding?.Id, "the selection follows the ski school to its new key");
            content.Change(new[] { Building("Chapel", 900) });
            catalog.RefreshIfStale(new BuildHistory());
            ExpectEqual(-1, catalog.Selected, "a building that is gone drops its tool");
        }

        private static void Expect(bool condition, string what)
        {
            if (!condition)
                s_Failures.Append("  - ").AppendLine(what);
        }

        private static void ExpectEqual<T>(T expected, T actual, string what)
        {
            if (!Equals(expected, actual))
                s_Failures.Append("  - ").Append(what).Append(": expected ").Append(expected).Append(", got ").AppendLine(actual?.ToString() ?? "null");
        }
    }
}
