using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    public enum BuildMenuTab
    {
        Buildings,
        Lifts,
        Built,
        Count
    }

    /// <summary>One row of the build menu: what it is, what it costs, and whether it can be
    /// chosen now, with the reason in words when it cannot.</summary>
    public readonly struct BuildMenuRow
    {
        /// <summary>The stable content ID, or for a built object its construction ID as text.</summary>
        public readonly string Id;
        public readonly string Name;
        /// <summary>The cost or price, formatted (whole currency units), or the lifecycle badge's label.</summary>
        public readonly string Detail;
        /// <summary>A glyph that backs up the state without colour: "" for a plain row.</summary>
        public readonly string Glyph;
        public readonly bool Enabled;
        public readonly bool Selected;
        /// <summary>Why the row cannot be chosen, or a status for a built object; null otherwise.</summary>
        public readonly string Reason;
        public readonly BadgeTone Tone;

        public BuildMenuRow(string id, string name, string detail, bool enabled, bool selected, string reason,
                            string glyph = "", BadgeTone tone = BadgeTone.Neutral)
        {
            Id = id;
            Name = name;
            Detail = detail;
            Enabled = enabled;
            Selected = selected;
            Reason = reason;
            Glyph = glyph;
            Tone = tone;
        }
    }

    /// <summary>A lift type the content offers (#1843), with its price.</summary>
    internal sealed class LiftOffer
    {
        public string Id { get; }
        public string Name { get; }
        public long BaseCost { get; }
        public long CostPerMetre { get; }

        public LiftOffer(string id, string name, long baseCost, long costPerMetre)
        {
            Id = id;
            Name = name;
            BaseCost = baseCost;
            CostPerMetre = costPerMetre;
        }
    }

    internal static class LiftCatalog
    {
        public const string Type = "LiftType";

        /// <summary>The lift types, cheapest first, or none with <paramref name="problem"/> saying why.</summary>
        public static LiftOffer[] Load(out string problem)
        {
            problem = null;
            string[] ids;
            try
            {
                ids = GameContent.GetIds(Type);
            }
            catch (InvalidOperationException e)
            {
                problem = GameContent.UnavailableReason ?? e.Message;
                return Array.Empty<LiftOffer>();
            }
            var lifts = new List<LiftOffer>(ids.Length);
            foreach (string id in ids)
                lifts.Add(new LiftOffer(id, GameContent.GetString(id, "Name"), GameContent.GetInteger(id, "BaseCost"),
                                        GameContent.GetInteger(id, "CostPerMetre")));
            lifts.Sort((a, b) => a.BaseCost != b.BaseCost ? a.BaseCost.CompareTo(b.BaseCost) : string.CompareOrdinal(a.Id, b.Id));
            return lifts.ToArray();
        }
    }

    /// <summary>
    /// The rows each build menu tab shows (#1754). Reads definitions, the ledger's cash and
    /// the construction register; writes nothing. Choosing a row selects a tool: the build mode
    /// submits the placement command, and the module decides.
    /// </summary>
    public static class BuildMenuModel
    {
        /// <summary>Lift construction needs the lift tool, which is not in the game yet (#1741).</summary>
        public const string LiftToolMissing = "Lifts are built with the lift tool, which is not in the game yet";

        public static string TabName(BuildMenuTab tab) => tab switch
        {
            BuildMenuTab.Buildings => "Buildings",
            BuildMenuTab.Lifts => "Lifts",
            BuildMenuTab.Built => "Built",
            _ => ""
        };

        /// <summary>Why <paramref name="cash"/> cannot pay <paramref name="cost"/>, or null when it can.</summary>
        public static string Unaffordable(long cost, long? cash)
        {
            if (cash == null)
                return "Funds unavailable";
            return cost > cash.Value ? $"Needs {KestrelMoney.FormatMoney(cost)}, funds {KestrelMoney.FormatMoney(cash.Value)}" : null;
        }

        /// <summary>The buildable buildings (locked ones are already left out of the catalog),
        /// each greyed out with its reason when the funds cannot pay for it.</summary>
        internal static BuildMenuRow[] Buildings(BuildToolCatalog catalog, long? cash)
        {
            var rows = new BuildMenuRow[catalog.Buildings.Length];
            for (int i = 0; i < rows.Length; ++i)
            {
                BuildingDefinition building = catalog.Buildings[i];
                string reason = Unaffordable(building.Cost, cash);
                rows[i] = new BuildMenuRow(building.Id, building.Name, KestrelMoney.FormatMoney(building.Cost), reason == null,
                                           catalog.Selected == i, reason, reason == null ? "" : "$");
            }
            return rows;
        }

        /// <summary>The lift types with their prices. None can be chosen until the lift tool
        /// exists; a locked one is hidden like a locked building.</summary>
        internal static BuildMenuRow[] Lifts(LiftOffer[] lifts, IBuildAvailability availability)
        {
            var rows = new List<BuildMenuRow>(lifts.Length);
            foreach (LiftOffer lift in lifts)
            {
                if (availability.LockedReason(lift.Id) != null)
                    continue;
                string price = $"{KestrelMoney.FormatMoney(lift.BaseCost)} + {KestrelMoney.FormatMoney(lift.CostPerMetre)}/m";
                rows.Add(new BuildMenuRow(lift.Id, lift.Name, price, false, false, LiftToolMissing, "-"));
            }
            return rows.ToArray();
        }

        /// <summary>Each built object with its lifecycle as a glyph and words (red, yellow and green
        /// never by colour alone), and the build mode's last refusal when it concerned that object.
        /// Buildings are the only construction kind today; lifts and runs join when their tools do.</summary>
        internal static BuildMenuRow[] Built(IEnumerable<BuildingRecord> records, IResortStateView view,
                                             (ulong Building, string Reason) lastRefusal = default)
        {
            var rows = new List<BuildMenuRow>();
            foreach (BuildingRecord record in records)
            {
                IBuildingView building = view?.FindBuilding(record.Id);
                StatusBadge badge = InfoPanel.BuildingBadge(building?.Lifecycle, building?.Closures ?? BuildingClosures.None);
                string note = lastRefusal.Building == record.Id && !string.IsNullOrEmpty(lastRefusal.Reason)
                                  ? $"Refused: {lastRefusal.Reason}"
                                  : $"Paid {KestrelMoney.FormatMoney(record.Cost)}";
                rows.Add(new BuildMenuRow(record.Id.ToString(), record.Name, badge.Label, true, false, note, badge.Glyph, badge.Tone));
            }
            return rows.ToArray();
        }
    }
}
