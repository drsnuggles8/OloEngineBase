using System;
using System.Linq;
using System.Runtime.InteropServices;
using Kestrel.UI;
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

        // What a winter brings is told on its day, once, and after an advance once for each winter that has something.
        private static void News(ResearchNode[] all)
        {
            var news = new ResearchNews();
            Require(news.Update(all, new ResortDate(1950, 11, 1, 480)).Count == 0, "a new or a loaded game tells nothing about the day it begins on");
            Require(news.Update(all, new ResortDate(1953, 11, 1, 0)).Count == 0, "no message where nothing is new");
            Require(news.Update(all, new ResortDate(1954, 10, 31, 1439)).Count == 0, "the day before");
            var day = news.Update(all, new ResortDate(1954, 11, 1, 0));
            Require(day.Count == 1 && day[0].Text == "New for winter 1954/55: Single chairlifts" && day[0].When.Day == 1 && day[0].When.Month == 11, "the day itself");
            Require(news.Update(all, new ResortDate(1954, 11, 1, 600)).Count == 0 && news.Update(all, new ResortDate(1954, 11, 2, 0)).Count == 0, "told once");

            var loaded = new ResearchNews();
            loaded.Update(all, new ResortDate(1954, 10, 31, 1080));
            var advance = loaded.Update(all, new ResortDate(1960, 3, 1, 480));
            Require(advance.Count == 2 && advance[0].Text.EndsWith(": Single chairlifts") && advance[1].Text == "New for winter 1957/58: Double chairlifts", "an advance over six winters: one message for each of the two with something new");
            Require(loaded.Update(all, new ResortDate(1954, 10, 31, 0)).Count == 0 && loaded.Update(all, new ResortDate(1954, 11, 1, 0)).Count == 1, "an earlier game: its own day comes again");
            Require(loaded.Update(new ResearchNode[0], new ResortDate(1957, 11, 1, 0)).Count == 0 && loaded.Update(all, new ResortDate(1957, 11, 1, 1)).Count == 1, "a look before the technologies are published loses nothing");
            var message = new ResortNotification(1, NotificationKind.Good, advance[1].Text, advance[1].When, -1, topic: MessageTopic.Research);
            Require(message.Opens && !message.HasPlace && message.Head == advance[1].Text, "the message is one line and a click opens the research page: " + message.Head);
        }

        /// <summary>No game module needed: the panel's words.</summary>
        public static void Text()
        {
            Require(Marshal.SizeOf<ResearchCommands.ResearchPayload>() == 16, "native research payload size");
            var waiting = new ResearchNode("kestrel.tech.x", 1, "Double chairlifts", new ResortDate(1957, 11, 1, 0), 2_500_000, ResearchStatus.NeedsYear, 0,
                                           new[] { "Single chairlifts" }, null, new[] { "Double chairlift" });
            Require(ResearchText.Status(waiting) == "from 1 Nov 1957", ResearchText.Status(waiting));
            Require(ResearchText.Detail(waiting) == "You can then build: Double chairlift. It can be researched from 1 November 1957.", ResearchText.Detail(waiting));
            Require(ResearchText.Requirement(waiting) == "Double chairlifts (available from 1 Nov 1957)", ResearchText.Requirement(waiting));
            var blocked = new ResearchNode("kestrel.tech.y", 2, "Single chairlifts", new ResortDate(1954, 11, 1, 0), 1_500_000, ResearchStatus.NeedsPrerequisite, 0,
                                           new[] { "T-bar lifts" }, "T-bar lifts", null);
            Require(ResearchText.Status(blocked) == "needs T-bar lifts" && ResearchText.Detail(blocked) == "First research T-bar lifts.", ResearchText.Detail(blocked));
            var known = new ResearchNode("kestrel.tech.z", 3, "Rope tows", new ResortDate(1950, 11, 1, 0), 0, ResearchStatus.Unlocked, 0, null, null, null, null, "Lifts", "A rope that pulls guests up.");
            Require(ResearchText.Status(known) == "known" && ResearchText.Detail(known) == "A rope that pulls guests up.\nEvery resort knows it.", ResearchText.Detail(known));
            var open = new ResearchNode("kestrel.tech.w", 4, "T-bar lifts", new ResortDate(1950, 11, 1, 0), 500_000, ResearchStatus.Available, 0, null, null, null);
            Require(ResearchText.Status(open) == "5,000" && ResearchText.Action(open) == "Research for 5,000", ResearchText.Action(open));
            Require(ResearchText.Left(open, 1_864_000) == "13,640 left after that" && ResearchText.Left(open, 200_000) == "3,000 too little", ResearchText.Left(open, 200_000));
            // When the next ones come.
            var all = new[] { known, open, blocked, waiting };
            Require(ResearchText.Next(all) == "Next, from 1 November 1957: Double chairlifts." && ResearchText.Next(new[] { known, blocked }) == null, ResearchText.Next(all));
            News(all);
            Require(ResearchText.Wrap("aaa bbb ccc", 7) == "aaa bbb\nccc", "wrap breaks at a space");
            // The page starts with something the player can do, and nothing on it covers its neighbour.
            Require(ResearchPanel.FirstChoice(new[] { known, waiting, open }) == open && ResearchPanel.FirstChoice(new[] { known, waiting }) == known && ResearchPanel.FirstChoice(new ResearchNode[0]) == null,
                    "the first thing to research is chosen");
            float[] places = ResearchPanel.Spread(new[] { 100f, 120f, 400f }, 90, 10, 600);
            Require(places[0] == 100 && places[1] == 200 && places[2] == 400, "two of neighbouring years stand beside each other");
            places = ResearchPanel.Spread(new[] { 540f, 560f }, 90, 10, 600);
            Require(places[1] <= 555 && places[1] - places[0] >= 100, "also at the right edge");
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
            Require(chair == "Needs research: Single chairlifts (available from 1 Nov 1954)", chair ?? "null");
            Require(!OffersInBuildTools("kestrel.building.ski_school"), "a locked building is not in the build tools");
            Require(OffersInBuildTools("kestrel.building.hut"), "an ungated building is in the build tools");

            var view = new ResearchView();
            view.Refresh();
            Require(view.Problem == null, "research view: " + view.Problem);
            Require(view.Nodes.Count <= ResearchPanel.MostNodes && view.Nodes.Select(node => node.Branch).Distinct().Count() <= ResearchPanel.MostRows, "the page has room for the whole tree");
            Require(view.Find("kestrel.tech.first_aid") == null && BuildingCatalog.Load(out _).Count(building => !building.Offered && building.Name == "First-aid hut") == 1,
                    "what has no effect yet is offered nowhere, and one that stands in an older game keeps its name");
            ResearchNode rope = view.Find("kestrel.tech.rope_tow");
            Require(rope != null && rope.Status == ResearchStatus.Unlocked && ResearchText.Status(rope) == "known" && rope.Branch == "Lifts" && rope.About.Length > 0, "rope tows are known");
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
            Require(t != null && t.Status == ResearchStatus.Unlocked && ResearchText.Status(t) == "known",
                    "the T-bar shows as known");
            ResearchNode chair = view.Find("kestrel.tech.chairlift");
            Require(chair != null && chair.Status == ResearchStatus.NeedsYear, "chairlifts still wait for November 1954");
        }
    }
}
