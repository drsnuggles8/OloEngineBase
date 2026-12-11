using System;
using System.Linq;
using System.Runtime.InteropServices;
using OloEngine;

namespace Kestrel
{
    /// <summary>
    /// The research checks Kestrel-Tests runs through Mono (#1752): the build tools and the lift
    /// availability as the player's C# sees them, before and after research. Each method throws on
    /// the first broken expectation; the module test calls them in order around native frames.
    /// </summary>
    public static class ResearchChecks
    {
        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException("Research check failed: " + description);
        }

        private static bool OffersInBuildTools(string id)
        {
            BuildToolCatalog tools = ResearchAvailability.CreateBuildTools(new ResearchAvailability());
            tools.Load();
            Require(tools.Problem == null, "build tools: " + tools.Problem);
            return tools.Buildings.Any(building => building.Id == id);
        }

        /// <summary>No game module needed: the panel's words.</summary>
        public static void Text()
        {
            Require(Marshal.SizeOf<ResearchCommands.ResearchPayload>() == 16, "native research payload size");
            var waiting = new ResearchNode("kestrel.tech.x", 1, "Double chairlifts", 1958, 2_500_000, ResearchStatus.NeedsYear, 0,
                                           new[] { "Single chairlifts" }, null, new[] { "Double chairlift" });
            Require(ResearchText.Status(waiting) == "From 1958", ResearchText.Status(waiting));
            Require(ResearchText.Glyph(waiting.Status) == "x" && ResearchText.Glyph(ResearchStatus.NeedsPrerequisite) == "x", "a locked node is marked x");
            Require(ResearchText.Detail(waiting, 1957) == "Double chairlifts becomes available in 1958; it is 1957. Unlocks: Double chairlift.",
                    ResearchText.Detail(waiting, 1957));
            Require(ResearchText.Requirement(waiting) == "Double chairlifts (available from 1958)", ResearchText.Requirement(waiting));
            var blocked = new ResearchNode("kestrel.tech.y", 2, "Single chairlifts", 1955, 1_500_000, ResearchStatus.NeedsPrerequisite, 0,
                                           new[] { "T-bar lifts" }, "T-bar lifts", null);
            Require(ResearchText.Status(blocked) == "Needs T-bar lifts", ResearchText.Status(blocked));
            var known = new ResearchNode("kestrel.tech.z", 3, "Rope tows", 1950, 0, ResearchStatus.Unlocked, 0, null, null, null);
            Require(ResearchText.Status(known) == "Known" && ResearchText.Glyph(known.Status) == "+", "a free node is known, marked +");
            var open = new ResearchNode("kestrel.tech.w", 4, "T-bar lifts", 1950, 500_000, ResearchStatus.Available, 0, null, null, null);
            Require(ResearchText.Row(open) == "o  T-bar lifts   1950   5,000   Available", ResearchText.Row(open));
            Require(ResearchText.Action(open) == "Research for 5,000", ResearchText.Action(open));
            Require(ResearchText.Wrap("aaa bbb ccc", 7) == "aaa bbb\nccc", "wrap breaks at a space");
            // A tree longer than the panel's rows pages, so a data-only edit never hides a node.
            Require(ResearchPanel.PagesFor(0) == 1 && ResearchPanel.PagesFor(12) == 1 && ResearchPanel.PagesFor(13) == 2,
                    "twelve rows a page, at least one page");
            Require(ResearchPanel.IndexAt(1, 0) == 12, "the thirteenth node is the first row of page two");
        }

        /// <summary>Before the world has published its research (build mode loads its tools in
        /// OnCreate, before the first step): ungated buildings are offered, gated ones are not,
        /// and the tools report no problem.</summary>
        public static void BeforePublish()
        {
            var availability = new ResearchAvailability();
            Require(availability.Revision == 0, "the Kestrel.Unlocks view is not published yet");
            Require(availability.LockedReason("kestrel.building.hut") == null, "an ungated building is buildable before the first publish");
            Require(availability.LockedReason("kestrel.building.ski_school") != null, "a gated building waits for the first publish");
            Require(OffersInBuildTools("kestrel.building.hut") && !OffersInBuildTools("kestrel.building.ski_school"),
                    "the build tools offer the ungated buildings without reporting a problem");
        }

        /// <summary>With the 1950 world started and nothing researched.</summary>
        public static void BeforeResearch()
        {
            var availability = new ResearchAvailability();
            Require(availability.Revision != 0, "the Kestrel.Unlocks view is published");
            Require(availability.LockedReason("kestrel.building.hut") == null, "an ungated building is buildable");
            string school = availability.LockedReason("kestrel.building.ski_school");
            Require(school == "Needs research: Ski school (research costs 1,500)", school ?? "null");
            Require(availability.LockedReason("kestrel.lift.rope_tow") == null, "rope tows are known in 1950");
            string tBar = availability.LockedReason("kestrel.lift.t_bar");
            Require(tBar == "Needs research: T-bar lifts (research costs 5,000)", tBar ?? "null");
            string chair = availability.LockedReason("kestrel.lift.single_chair");
            Require(chair == "Needs research: Single chairlifts (available from 1955)", chair ?? "null");
            Require(!OffersInBuildTools("kestrel.building.ski_school"), "a locked building is not in the build tools");
            Require(OffersInBuildTools("kestrel.building.hut"), "an ungated building is in the build tools");

            var view = new ResearchView();
            view.Refresh();
            Require(view.Problem == null, "research view: " + view.Problem);
            ResearchNode rope = view.Find("kestrel.tech.rope_tow");
            Require(rope != null && rope.Status == ResearchStatus.Unlocked && ResearchText.Status(rope) == "Known", "rope tows are known");
            ResearchNode t = view.Find("kestrel.tech.t_bar");
            Require(t != null && t.Status == ResearchStatus.Available && t.Cost == 500_000 && t.Unlocks.Contains("T-bar"),
                    "the T-bar node is available, costs 5,000 and unlocks the T-bar");
        }

        /// <summary>Submits research for the node, as the panel's Research button does.</summary>
        public static void Submit(string nodeId)
        {
            var view = new ResearchView();
            view.Refresh();
            ResearchNode node = view.Find(nodeId);
            Require(node != null, "no node " + nodeId);
            CommandReceipt receipt = ResearchCommands.Submit(node);
            Require(receipt.Accepted && GameCommands.GetStatus(receipt.Id) == CommandStatus.Queued, receipt.Reason ?? "research was not queued");
        }

        /// <summary>After the T-bar and the ski school were researched and a frame ran.</summary>
        public static void AfterResearch()
        {
            var availability = new ResearchAvailability();
            Require(availability.LockedReason("kestrel.lift.t_bar") == null, "the researched T-bar is available to the lift tools");
            Require(availability.LockedReason("kestrel.building.ski_school") == null, "the researched ski school is buildable");
            Require(OffersInBuildTools("kestrel.building.ski_school"), "the researched ski school is in the build tools");
            var view = new ResearchView();
            view.Refresh();
            ResearchNode t = view.Find("kestrel.tech.t_bar");
            Require(t != null && t.Status == ResearchStatus.Unlocked && ResearchText.Status(t) == "Researched",
                    "the T-bar shows as researched");
            ResearchNode chair = view.Find("kestrel.tech.chairlift");
            Require(chair != null && chair.Status == ResearchStatus.NeedsYear, "chairlifts still wait for 1955");
        }
    }
}
