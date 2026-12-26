namespace Kestrel
{
    /// <summary>
    /// What the research panel and the build tools say about a technology, in words (#1752).
    /// Status is always a glyph plus a word, never a colour alone. Pure: no view or content reads.
    /// </summary>
    internal static class ResearchText
    {
        /// <summary>The line under a technology's name: "known", "3,000", "from 1958", "needs Snow rollers".</summary>
        public static string Status(ResearchNode node) => node.Status switch
        {
            ResearchStatus.Unlocked => "known",
            ResearchStatus.Available => KestrelMoney.FormatMoney(node.Cost),
            ResearchStatus.NeedsYear => $"from {node.Year}",
            _ => "needs " + FirstPrerequisite(node),
        };

        /// <summary>What a locked definition needs, for the build tools' reason:
        /// "Ski school (research costs 1,500)", "Double chairlifts (available from 1958)".</summary>
        public static string Requirement(ResearchNode node) => node.Status switch
        {
            ResearchStatus.Available => $"{node.Name} (research costs {KestrelMoney.FormatMoney(node.Cost)})",
            ResearchStatus.NeedsYear => $"{node.Name} (available from {node.Year})",
            ResearchStatus.NeedsPrerequisite => $"{node.Name} (needs {FirstPrerequisite(node)} first)",
            _ => node.Name,
        };

        /// <summary>What the chosen technology brings, and what stands in its way.</summary>
        public static string Detail(ResearchNode node, int? year)
        {
            string unlocks = node.Unlocks.Length == 0 ? "" : $"You can then build: {string.Join(", ", node.Unlocks)}. ";
            string about = node.About.Length > 0 ? node.About + "\n" : "";
            switch (node.Status)
            {
                case ResearchStatus.Unlocked:
                    return about + (node.Unlocks.Length > 0 ? $"You can build: {string.Join(", ", node.Unlocks)}." : node.IsFree ? "Every resort knows it." : "You know it.");
                case ResearchStatus.Available:
                    return about + unlocks + "Paid once and known at once.";
                case ResearchStatus.NeedsYear:
                    return about + unlocks + $"It can be researched from {node.Year}{(year.HasValue ? $", now it is {year}" : "")}.";
                default:
                    return about + unlocks + $"First research {FirstPrerequisite(node)}.";
            }
        }

        /// <summary>The research button's label for the chosen technology.</summary>
        public static string Action(ResearchNode node) => $"Research for {KestrelMoney.FormatMoney(node.Cost)}";

        /// <summary>Under the button: what is left of the funds, or how much is missing.</summary>
        public static string Left(ResearchNode node, long? money) =>
            !(money is long funds) ? "The funds are unavailable"
            : funds >= node.Cost ? $"{KestrelMoney.FormatMoney(funds - node.Cost)} left after that" : $"{KestrelMoney.FormatMoney(node.Cost - funds)} too little";

        public static string IconOf(string branch) => branch switch
        {
            "Lifts" => "chair",
            "Grooming" => "groom",
            "Snow guns" => "snow",
            "Ski school" => "figure",
            "Rescue" => "cross",
            "Forecasts" => "eye",
            _ => "research"
        };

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
