using System;
using System.Linq;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    public static class BuildModeChecks
    {
        private sealed class Edit : IBuildCommand
        {
            public long Price = 100;
            public long Paid;
            public bool AllowRevert = true;
            public BuildPreview Preview() => new BuildPreview(BuildValidity.Valid, Price);
            public void ShowGhost(BuildPreview preview) { }

            public bool TryCommit()
            {
                Paid = Price;
                return true;
            }

            public bool TryRevert()
            {
                if (!AllowRevert)
                    return false;
                // This caller models an edit with no reimbursement.
                return true;
            }
        }

        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException(description);
        }

        private static BuildingDefinition[] Definitions(long price) => Enumerable.Range(0, 12)
            .Select(i => new BuildingDefinition($"building.{i}", $"Building {i}", new Vector3(1), price, (uint)i)).ToArray();

        // The script-core test calls this without an active game module.
        public static void Run()
        {
            ulong revision = 1;
            BuildingDefinition[] buildings = Definitions(200);
            var catalog = new BuildToolCatalog(() => revision, () => (buildings, buildings == null ? "refused content" : null));
            catalog.Load();
            catalog.PressKey(1);
            catalog.PressKey(1);
            Require(catalog.SelectedBuilding.Id == "building.10", "second keypress reaches the second row");
            buildings = Definitions(300).Reverse().ToArray();
            ++revision;
            Require(catalog.RefreshIfStale(), "catalog refreshes on revision change");
            Require(catalog.SelectedBuilding.Id == "building.10" && catalog.SelectedBuilding.Cost == 300, "selection follows the ID and sees the new price");
            buildings = null;
            ++revision;
            catalog.RefreshIfStale();
            Require(catalog.SelectedBuilding == null && catalog.Problem == "refused content", "refused content clears the tools");

            var history = new BuildHistory();
            var edit = new Edit();
            Require(history.TryConfirm(edit) && history.UndoCount == 1, "confirmation applies the edit");
            edit.AllowRevert = false;
            Require(!history.TryUndo() && history.UndoCount == 1, "refusal leaves the history in place");
            edit.AllowRevert = true;
            Require(history.TryUndo() && edit.Paid == 100, "undo follows the caller's policy");
            edit.Price = 400;
            Require(history.TryRedo() && edit.Paid == 400 && history.RedoCount == 0, "redo uses the caller's current quote");
            Require(Marshal.SizeOf<ConstructionCommands.Placement>() == 56, "native placement payload size");
        }

        // The module test calls these with an active scene and the real content.
        public static void SubmitHut()
        {
            BuildingDefinition hut = BuildingCatalog.Load(out string problem).Single(building => building.Id == "kestrel.building.hut");
            Require(problem == null, problem);
            var site = new Vector3(30, 0, 30);
            Require(ConstructionCommands.PlacementRefusal(hut, site, out float centerY) == null && Math.Abs(centerY - 2) < 0.001f,
                    "the native preview quotes the valid hut site at its authoritative height");
            string refusal = ConstructionCommands.PlacementRefusal(hut, new Vector3(-30, 0, -30), out _);
            Require(refusal != null && refusal.Contains("leaves the construction parcel"), "the native preview refuses a footprint outside the parcel");
            CommandReceipt receipt = ConstructionCommands.Place(hut, site);
            Require(receipt.Accepted && GameCommands.GetStatus(receipt.Id) == CommandStatus.Queued, receipt.Reason ?? "placement was not queued");
        }

        public static void CheckHut()
        {
            BuildingDefinition[] definitions = BuildingCatalog.Load(out string problem);
            Require(problem == null, problem);
            BuildingDefinition office = definitions.Single(building => building.Id == "kestrel.building.ticket_office");
            Require(office.Cost == 45_000 && KestrelMoney.FormatMoney(office.Cost) == "450", "the authored ticket office price is displayed in whole units");
            ulong revision = GameContent.Revision;
            var catalog = new BuildToolCatalog(() => revision, () => (definitions, null));
            catalog.Load();
            var view = new ConstructionView();
            view.Refresh(catalog);
            BuildingRecord record = view.Records().Single();
            var resort = new NativeResort();
            resort.Refresh();
            Require(record.Name == "Hut" && record.Cost == 25_000 && resort.Money == 975_000 && view.Undo == 1,
                    "managed building view and HUD cash must reflect the applied ledger transaction");
            Require(HudFormat.Indicators(resort, HudIndicators.Money) == "Funds 9,750", "HUD funds agree with the ledger cash column");
            IBuildingView hut = resort.FindBuilding(record.Id);
            Require(hut != null && hut.Lifecycle == BuildingLifecycle.Closed && hut.Closures == BuildingClosures.None,
                    "the HUD reads the hut's native lifecycle: built, not yet tested");
            Require(hut != null && hut.Built is ResortDate built && HudFormat.Date(built) == HudFormat.Date(resort.Date),
                    $"the HUD's build date is the native BuiltAt on the clock's calendar: {(hut?.Built is ResortDate b ? HudFormat.Date(b) : "none")} vs {HudFormat.Date(resort.Date)}");
            definitions = Array.Empty<BuildingDefinition>();
            ++revision;
            Require(catalog.RefreshIfStale(), "catalog must refresh after removing a definition");
            view.Refresh(catalog);
            BuildingRecord renamed = view.Records().Single();
            Require(renamed.Id == record.Id && renamed.Name == "Building" && renamed.Cost == record.Cost,
                    "the same built object uses the fallback label when its definition is removed");
        }
    }
}
