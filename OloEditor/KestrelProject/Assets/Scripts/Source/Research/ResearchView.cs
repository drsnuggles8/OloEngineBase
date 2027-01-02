using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    /// <summary>A technology's status. Mirrors Kestrel::Research::NodeStatus in
    /// Source/Kestrel/Research/KestrelResearch.h value for value.</summary>
    internal enum ResearchStatus : uint
    {
        Unlocked,
        Available,
        NeedsYear,
        NeedsPrerequisite,
    }

    /// <summary>One TechNode as the research panel shows it.</summary>
    internal sealed class ResearchNode
    {
        public string Id { get; }
        public ulong Reference { get; }
        public string Name { get; }
        /// <summary>The first day it can be had in this world, as the simulation publishes it: the one source of the
        /// date for every word and every place on the page.</summary>
        public ResortDate From { get; }
        /// <summary>Ledger minor units (hundredths).</summary>
        public long Cost { get; }
        public ResearchStatus Status { get; }
        /// <summary>Simulated second it was researched (zero also for a node never researched: read
        /// <see cref="Status"/> to tell).</summary>
        public ulong ResearchedAt { get; }
        /// <summary>Display names of the prerequisites, in content order.</summary>
        public string[] Prerequisites { get; }
        /// <summary>Display name of the first prerequisite that is not unlocked, or null.</summary>
        public string MissingPrerequisite { get; }
        /// <summary>Display names of the buildings and lift types this node is required for.</summary>
        public string[] Unlocks { get; }
        public string[] PrerequisiteIds { get; }
        /// <summary>The row of the Research page it stands in.</summary>
        public string Branch { get; }
        /// <summary>What it brings, in a sentence or two; may be empty.</summary>
        public string About { get; }
        /// <summary>Known to every resort, without research.</summary>
        public bool IsFree => Cost == 0;

        public ResearchNode(string id, ulong reference, string name, ResortDate from, long cost, ResearchStatus status, ulong researchedAt,
                            string[] prerequisites, string missingPrerequisite, string[] unlocks, string[] prerequisiteIds = null, string branch = "Other", string about = "")
        {
            Id = id;
            Reference = reference;
            Name = name;
            From = from;
            Cost = cost;
            Status = status;
            ResearchedAt = researchedAt;
            Prerequisites = prerequisites ?? Array.Empty<string>();
            MissingPrerequisite = missingPrerequisite;
            Unlocks = unlocks ?? Array.Empty<string>();
            PrerequisiteIds = prerequisiteIds ?? Array.Empty<string>();
            Branch = branch;
            About = about ?? "";
        }
    }

    /// <summary>What a winter brings: a message for each day on which new technology came since the last look, so an
    /// advance over years tells of each winter once. The first look at a world, and one after the clock went back,
    /// only learns the day.</summary>
    internal sealed class ResearchNews
    {
        private int m_Last;

        /// <summary>The day as the native view writes it: 19511101.</summary>
        public static int NumberOf(ResortDate date) => date.Year * 10_000 + date.Month * 100 + date.Day;
        public static ResortDate DateOf(int number) => new ResortDate(number / 10_000, number / 100 % 100, number % 100, 0);

        public List<(ResortDate When, string Text)> Update(IReadOnlyList<ResearchNode> nodes, ResortDate today)
        {
            var news = new List<(ResortDate, string)>();
            int now = NumberOf(today), last = m_Last;
            if (now == last || (nodes.Count == 0 && last != 0))
                return news;
            m_Last = now;
            if (last == 0 || now < last)
                return news;
            var days = new SortedSet<int>();
            foreach (ResearchNode node in nodes)
            {
                int day = NumberOf(node.From);
                if (day > last && day <= now)
                    days.Add(day);
            }
            foreach (int day in days)
                news.Add((DateOf(day), ResearchText.News(nodes, DateOf(day))));
            return news;
        }
    }

    /// <summary>The research command (#1752). C# never changes research state: it submits this
    /// and reads the Kestrel.Research view back.</summary>
    internal static class ResearchCommands
    {
        public const string Research = "Kestrel.ResearchTechnology";

        [StructLayout(LayoutKind.Sequential)]
        internal struct ResearchPayload
        {
            public ulong Node;
            public long QuotedCost;
        }

        /// <summary>Researches <paramref name="node"/> at the cost the player was shown.</summary>
        public static CommandReceipt Submit(ResearchNode node) =>
            GameCommands.Submit(Research, new ResearchPayload { Node = node.Reference, QuotedCost = node.Cost });
    }

    /// <summary>
    /// The Kestrel.Research state view, joined with the content's names (issue #1752). Rows come
    /// from the native module only; a node the view does not hold is not shown. Refresh reads the
    /// view again only when its version changed, one column per call.
    /// </summary>
    internal sealed class ResearchView
    {
        public const string NodesView = "Kestrel.Research";
        public const string TechNodeType = "TechNode";

        private ulong[] m_Keys, m_ResearchedAt, m_Missing;
        private uint[] m_Status;
        private int[] m_FirstDays;
        private long[] m_Costs;
        private ulong m_ViewVersion;
        private ulong m_ContentRevision = ulong.MaxValue;
        private string m_ContentProblem;
        private readonly Dictionary<ulong, string> m_IdByKey = new Dictionary<ulong, string>();
        private readonly Dictionary<string, List<string>> m_UnlocksById = new Dictionary<string, List<string>>();

        /// <summary>In the view's order (TechNode ID ascending).</summary>
        public IReadOnlyList<ResearchNode> Nodes { get; private set; } = Array.Empty<ResearchNode>();

        /// <summary>Why there are no nodes, or null.</summary>
        public string Problem { get; private set; }

        /// <summary>Rises whenever Nodes changed.</summary>
        public long Revision { get; private set; }

        /// <summary>True when the view or the content changed since the last call; then Nodes is new.</summary>
        public bool Refresh()
        {
            ulong version = GameState.GetVersion(NodesView);
            ulong content = GameContent.Revision;
            if (version == m_ViewVersion && content == m_ContentRevision)
                return false;
            m_ViewVersion = version;
            if (content != m_ContentRevision)
            {
                m_ContentRevision = content;
                ReadContentNames();
            }
            Build();
            ++Revision;
            return true;
        }

        public ResearchNode Find(string id)
        {
            foreach (ResearchNode node in Nodes)
            {
                if (node.Id == id)
                    return node;
            }
            return null;
        }

        /// <summary>The node ID behind a view key, or null.</summary>
        public string IdOf(ulong key) => m_IdByKey.TryGetValue(key, out string id) ? id : null;

        private void ReadContentNames()
        {
            m_IdByKey.Clear();
            m_UnlocksById.Clear();
            m_ContentProblem = null;
            try
            {
                foreach (string id in GameContent.GetIds(TechNodeType))
                    m_IdByKey[GameContent.GetReference(id)] = id;
                foreach (string type in ResearchAvailability.GatedTypes)
                {
                    foreach (string id in GameContent.GetIds(type))
                    {
                        string name = GameContent.GetString(id, "Name");
                        foreach (string tech in GameContent.GetReferences(id, ResearchAvailability.RequiresTechField))
                        {
                            if (!m_UnlocksById.TryGetValue(tech, out List<string> names))
                                m_UnlocksById[tech] = names = new List<string>();
                            names.Add(name);
                        }
                    }
                }
            }
            catch (InvalidOperationException e)
            {
                m_ContentProblem = GameContent.UnavailableReason ?? e.Message;
                m_IdByKey.Clear();
                m_UnlocksById.Clear();
            }
        }

        private void Build()
        {
            int count = GameState.ReadColumn(NodesView, "NodeKey", ref m_Keys);
            count = Math.Min(count, GameState.ReadColumn(NodesView, "Status", ref m_Status));
            count = Math.Min(count, GameState.ReadColumn(NodesView, "FirstDay", ref m_FirstDays));
            count = Math.Min(count, GameState.ReadColumn(NodesView, "Cost", ref m_Costs));
            count = Math.Min(count, GameState.ReadColumn(NodesView, "ResearchedAt", ref m_ResearchedAt));
            count = Math.Min(count, GameState.ReadColumn(NodesView, "MissingPrerequisite", ref m_Missing));
            Problem = m_ContentProblem ?? (count == 0 ? "the world has not published its research yet" : null);
            if (Problem != null)
            {
                Nodes = Array.Empty<ResearchNode>();
                return;
            }
            var nodes = new List<ResearchNode>(count);
            for (int i = 0; i < count; ++i)
            {
                string id = IdOf(m_Keys[i]);
                if (id == null)
                    continue; // a node of content newer than the world's pinned content
                if (!GameContent.GetBool(id, "Offered"))
                    continue; // what it unlocks has no effect yet
                string[] prerequisites = GameContent.GetReferences(id, "Prerequisites");
                var names = new string[prerequisites.Length];
                for (int p = 0; p < prerequisites.Length; ++p)
                    names[p] = GameContent.GetString(prerequisites[p], "Name");
                string[] unlocks = m_UnlocksById.TryGetValue(id, out List<string> list) ? list.ToArray() : Array.Empty<string>();
                string missingId = m_Missing[i] != 0 ? IdOf(m_Missing[i]) : null;
                string missing = missingId != null ? GameContent.GetString(missingId, "Name") : null;
                nodes.Add(new ResearchNode(id, m_Keys[i], GameContent.GetString(id, "Name"), ResearchNews.DateOf(m_FirstDays[i]), m_Costs[i],
                                           (ResearchStatus)m_Status[i], m_ResearchedAt[i], names, missing, unlocks, prerequisites,
                                           GameContent.GetString(id, "Branch"), GameContent.GetString(id, "About")));
            }
            Nodes = nodes;
        }
    }
}
