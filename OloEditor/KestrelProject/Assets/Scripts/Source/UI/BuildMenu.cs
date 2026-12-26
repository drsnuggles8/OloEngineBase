using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    public enum BuildMenuTab
    {
        Lifts,
        Pistes,
        Buildings,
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
        public long CostPerTower { get; }

        public LiftOffer(string id, string name, long baseCost, long costPerMetre, long costPerTower = 0)
        {
            Id = id;
            Name = name;
            BaseCost = baseCost;
            CostPerMetre = costPerMetre;
            CostPerTower = costPerTower;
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
                                        GameContent.GetInteger(id, "CostPerMetre"), GameContent.GetInteger(id, "CostPerTower")));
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
        public static string TabName(BuildMenuTab tab) => tab switch
        {
            BuildMenuTab.Buildings => "Buildings",
            BuildMenuTab.Pistes => "Pistes",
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

        /// <summary>The lift types with their prices: the base, per metre of line and per tower (#1741).
        /// Choosing one selects the lift tool for it. A locked one is hidden like a locked building; one
        /// whose base price the funds cannot pay is greyed out with the reason (the line's own price,
        /// towers and length included, is the tool's preview).</summary>
        internal static BuildMenuRow[] Lifts(LiftOffer[] lifts, IBuildAvailability availability, long? cash = null, string selected = null)
        {
            var rows = new List<BuildMenuRow>(lifts.Length);
            foreach (LiftOffer lift in lifts)
            {
                if (availability.LockedReason(lift.Id) != null)
                    continue;
                string price = $"{KestrelMoney.FormatMoney(lift.BaseCost)} + {KestrelMoney.FormatMoney(lift.CostPerMetre)}/m + " +
                               $"{KestrelMoney.FormatMoney(lift.CostPerTower)}/tower";
                string reason = Unaffordable(lift.BaseCost, cash);
                rows.Add(new BuildMenuRow(lift.Id, lift.Name, price, reason == null, lift.Id == selected, reason, reason == null ? "" : "$"));
            }
            return rows.ToArray();
        }

        /// <summary>Each built object with its lifecycle as a glyph and words (red, yellow and green
        /// never by colour alone), and the build mode's last refusal when it concerned that object, else why
        /// it does not work when the list of problems names it (#2177).
        /// The row ID is the construction record, including for lift lines and named pistes.</summary>
        internal static BuildMenuRow[] Built(IEnumerable<BuildingRecord> records, IResortStateView view,
                                             IReadOnlyDictionary<ulong, string> refusals = null)
        {
            var rows = new List<BuildMenuRow>();
            foreach (BuildingRecord record in records)
            {
                IBuildingView building = view?.FindBuilding(record.Id);
                StatusBadge badge = InfoPanel.BuildingBadge(building?.Lifecycle, building?.Closures ?? BuildingClosures.None);
                string refusal = null;
                refusals?.TryGetValue(record.Id, out refusal);
                var source = view as IResortProblems;
                string note = !string.IsNullOrEmpty(refusal) ? $"Refused: {refusal}" : ProblemList.WhyOf(source?.Problems, record.Id);
                // Closed for the day as the player set it is no problem of the list, and still worth a word here.
                if (note == null && building != null && building.Lifecycle == BuildingLifecycle.Open && building.Closures != BuildingClosures.None && source?.About(record.Id) is IReadOnlyList<ResortProblem> about && about.Count > 0)
                    note = about[0].Why;
                note = note ?? $"Paid {KestrelMoney.FormatMoney(record.Cost)}";
                rows.Add(new BuildMenuRow(record.Id.ToString(), record.Name, badge.Label, true, false, note, badge.Glyph, badge.Tone));
            }
            return rows.ToArray();
        }
    }
}
