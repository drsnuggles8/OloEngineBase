namespace Kestrel
{
    /// <summary>
    /// What the research panel and the build tools say about a technology, in words (#1752).
    /// Status is always a glyph plus a word, never a colour alone. Pure: no view or content reads.
    /// </summary>
    internal static class ResearchText
    {
        // "x" for locked, not "-": the runtime font draws a hyphen too thin to read at row size.
        public static string Glyph(ResearchStatus status) => status switch
        {
            ResearchStatus.Unlocked => "+",
            ResearchStatus.Available => "o",
            _ => "x",
        };

        /// <summary>The status column of a row: "Researched", "Known", "Available", "From 1958", "Needs T-bar lifts".</summary>
        public static string Status(ResearchNode node) => node.Status switch
        {
            // A free node is never researched by command: it is known once its year has come.
            ResearchStatus.Unlocked => node.Cost > 0 ? "Researched" : "Known",
            ResearchStatus.Available => "Available",
            ResearchStatus.NeedsYear => $"From {node.Year}",
            _ => "Needs " + FirstPrerequisite(node),
        };

        /// <summary>One row of the panel: glyph, name, year, cost and status.</summary>
        public static string Row(ResearchNode node)
        {
            string cost = node.Cost == 0 ? "free" : KestrelMoney.FormatMoney(node.Cost);
            return $"{Glyph(node.Status)}  {node.Name}   {node.Year}   {cost}   {Status(node)}";
        }

        /// <summary>What a locked definition needs, for the build tools' reason:
        /// "Ski school (research costs 1,500)", "Double chairlifts (available from 1958)".</summary>
        public static string Requirement(ResearchNode node) => node.Status switch
        {
            ResearchStatus.Available => $"{node.Name} (research costs {KestrelMoney.FormatMoney(node.Cost)})",
            ResearchStatus.NeedsYear => $"{node.Name} (available from {node.Year})",
            ResearchStatus.NeedsPrerequisite => $"{node.Name} (needs {FirstPrerequisite(node)} first)",
            _ => node.Name,
        };

        /// <summary>The detail line under the list for the selected node: why it is or is not
        /// available, what it costs and what it unlocks.</summary>
        public static string Detail(ResearchNode node, int? year)
        {
            string unlocks = node.Unlocks.Length == 0 ? "" : $" Unlocks: {string.Join(", ", node.Unlocks)}.";
            switch (node.Status)
            {
                case ResearchStatus.Unlocked:
                    return (node.Cost == 0 ? $"{node.Name} is known to every resort; it needs no research."
                                                                     : $"{node.Name} is researched.") + unlocks;
                case ResearchStatus.Available:
                    return $"{node.Name}: research costs {KestrelMoney.FormatMoney(node.Cost)}, paid once from the resort's cash and booked as a research expense." + unlocks;
                case ResearchStatus.NeedsYear:
                    return (year.HasValue ? $"{node.Name} becomes available in {node.Year}; it is {year}."
                                          : $"{node.Name} becomes available in {node.Year}.") + unlocks;
                default:
                    return $"{node.Name} needs {FirstPrerequisite(node)} researched first." + unlocks;
            }
        }

        /// <summary>The research button's label for the selected node.</summary>
        public static string Action(ResearchNode node) => node?.Status == ResearchStatus.Available
            ? $"Research for {KestrelMoney.FormatMoney(node.Cost)}"
            : "Research";

        /// <summary>Breaks <paramref name="text"/> into lines of at most <paramref name="width"/>
        /// characters at spaces: the runtime UI text does not wrap by itself.</summary>
        public static string Wrap(string text, int width)
        {
            if (string.IsNullOrEmpty(text) || width <= 0)
                return text ?? "";
            var result = new System.Text.StringBuilder(text.Length + 8);
            int lineLength = 0;
            foreach (string word in text.Split(' '))
            {
                if (lineLength > 0 && lineLength + 1 + word.Length > width)
                {
                    result.Append('\n');
                    lineLength = 0;
                }
                else if (lineLength > 0)
                {
                    result.Append(' ');
                    ++lineLength;
                }
                result.Append(word);
                lineLength += word.Length;
            }
            return result.ToString();
        }

        private static string FirstPrerequisite(ResearchNode node) => node.MissingPrerequisite ?? "an earlier technology";
    }
}
