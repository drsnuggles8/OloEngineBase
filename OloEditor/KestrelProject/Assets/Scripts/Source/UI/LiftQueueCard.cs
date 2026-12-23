using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The queue section of the lift panel (#1861): who is waiting by skill, who is on the way,
    // why the queue is what it is and what shortens it. The cards above it hold the queue's
    // length, the wait and the riders carried against the lift's rating. Reads one
    // ILiftQueueView; the cause and the remedy are the module's words, the same ones the
    // Guests overlay shows (AUD-14).
    internal sealed class LiftQueueCard
    {
        private const int Skills = 3;
        private const float Inset = 8;
        private const float BarHeight = 7;
        private static float LineHeight => KestrelChrome.SmallType;
        // The text widget does not wrap: characters that fit the card's width in the small type.
        private const int Columns = 60;
        private static readonly string[] s_Skills = { "BEGINNERS", "INTERMEDIATES", "EXPERTS" };
        // Where each skill's column starts, as a share of the card: the middle word is the longest.
        private static readonly float[] s_Starts = { 0, 0.32f, 0.73f, 1 };
        // Told apart by order and name first; none of them is a status colour.
        private static readonly Vector4[] s_Colors =
        {
            new Vector4(0.30f, 0.72f, 0.58f, 1), new Vector4(0.35f, 0.56f, 0.95f, 1), new Vector4(0.86f, 0.52f, 0.28f, 1)
        };

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Card;
        private readonly UITextComponent m_Title, m_Coming, m_Why;
        private readonly Entity[] m_Bars = new Entity[Skills], m_Swatches = new Entity[Skills];
        private readonly UITextComponent[] m_Names = new UITextComponent[Skills], m_Shares = new UITextComponent[Skills];
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();

        public LiftQueueCard(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Card = find("Lift Queue");
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_Title = Text("Lift Queue Title");
            m_Coming = Text("Lift Queue Coming");
            m_Why = Text("Lift Queue Why");
            for (int i = 0; i < Skills; ++i)
            {
                m_Bars[i] = find($"Lift Queue Bar {i}");
                m_Swatches[i] = find($"Lift Queue Swatch {i}");
                m_Names[i] = Text($"Lift Queue Skill {i}");
                m_Shares[i] = Text($"Lift Queue Share {i}");
            }
            m_Visibility.SetShown(m_Card, false);
        }

        /// <summary>Each skill's share of a queue in whole percent, adding up to 100.</summary>
        internal static int[] Percentages(params int[] counts)
        {
            var result = new int[counts.Length];
            int total = 0;
            foreach (int count in counts)
                total += Math.Max(0, count);
            if (total == 0)
                return result;
            // Largest remainder first, so three rounded shares never add up to 99 or 101.
            var remainders = new List<(int Remainder, int Index)>();
            int given = 0;
            for (int i = 0; i < counts.Length; ++i)
            {
                long hundredths = 100L * Math.Max(0, counts[i]);
                result[i] = (int)(hundredths / total);
                given += result[i];
                remainders.Add(((int)(hundredths % total), i));
            }
            remainders.Sort((a, b) => a.Remainder != b.Remainder ? b.Remainder.CompareTo(a.Remainder) : a.Index.CompareTo(b.Index));
            for (int i = 0; i < 100 - given; ++i)
                ++result[remainders[i].Index];
            return result;
        }

        /// <summary>The text under the skill mix: the cause, then what helps, wrapped.</summary>
        internal static List<string> Explanation(ILiftQueueView queue)
        {
            var lines = new List<string>();
            if (!string.IsNullOrEmpty(queue.QueueCause))
                lines.AddRange(OverlayDescription.Wrap(queue.QueueCause, Columns));
            if (!string.IsNullOrEmpty(queue.QueueRemedy))
                lines.AddRange(OverlayDescription.Wrap("Helps: " + queue.QueueRemedy, Columns));
            return lines;
        }

        /// <summary>Lays the card out at (x, y) for <paramref name="line"/>, or hides it when the
        /// line's queue is unknown. Returns the height it takes with its gap, or 0.</summary>
        public float Present(ILiftView line, float x, float y, float width)
        {
            var queue = line as ILiftQueueView;
            m_Visibility.SetShown(m_Card, queue != null);
            if (m_Card == null || queue == null)
                return 0;
            var counts = new[] { queue.Beginners, queue.Intermediates, queue.Experts };
            int waiting = counts[0] + counts[1] + counts[2];
            SetText(m_Title, "WHO IS WAITING");
            SetText(m_Coming, $"{HudFormat.Number(queue.OnTheirWay)} on their way");
            m_Visibility.Place(m_Title?.Entity, new Vector2(Inset, 5), new Vector2(110, 9));
            m_Visibility.Place(m_Coming?.Entity, new Vector2(width - Inset - 110, 4), new Vector2(110, 11));

            float inner = width - 2 * Inset;
            float height = 18;
            int[] percent = Percentages(counts);
            float left = Inset;
            for (int i = 0; i < Skills; ++i)
            {
                bool any = waiting > 0;
                foreach (Entity part in new[] { m_Swatches[i], m_Names[i]?.Entity, m_Shares[i]?.Entity })
                    m_Visibility.SetShown(part, any);
                m_Visibility.SetShown(m_Bars[i], any && counts[i] > 0);
                if (!any)
                    continue;
                float bar = inner * counts[i] / waiting;
                m_Visibility.Place(m_Bars[i], new Vector2(left, height), new Vector2(bar, BarHeight));
                left += bar;
                float top = height + BarHeight + 5;
                float start = Inset + s_Starts[i] * inner, column = (s_Starts[i + 1] - s_Starts[i]) * inner - 8;
                m_Visibility.Place(m_Swatches[i], new Vector2(start, top + 2), new Vector2(5, 5));
                m_Visibility.Place(m_Names[i]?.Entity, new Vector2(start + 8, top), new Vector2(column, 9));
                m_Visibility.Place(m_Shares[i]?.Entity, new Vector2(start + 8, top + 9), new Vector2(column, 12));
                SetText(m_Names[i], s_Skills[i]);
                SetText(m_Shares[i], $"{HudFormat.Number(counts[i])}  ({percent[i]} %)");
            }
            if (waiting > 0)
                height += BarHeight + 5 + 21 + 4;

            List<string> lines = Explanation(queue);
            SetText(m_Why, string.Join("\n", lines));
            m_Visibility.Place(m_Why?.Entity, new Vector2(Inset, height), new Vector2(inner, lines.Count * LineHeight));
            height += lines.Count * LineHeight + 6;
            m_Visibility.Place(m_Card, new Vector2(x, y), new Vector2(width, height));
            return height + 6;
        }

        public void ApplyStyle()
        {
            KestrelChrome.Inset(m_Card?.GetComponent<UIPanelComponent>());
            KestrelChrome.Caps(m_Title, accent: true);
            KestrelChrome.Small(m_Coming, muted: false);
            KestrelChrome.Small(m_Why, muted: false);
            for (int i = 0; i < Skills; ++i)
            {
                foreach (Entity part in new[] { m_Bars[i], m_Swatches[i] })
                {
                    var panel = part?.GetComponent<UIPanelComponent>();
                    KestrelChrome.Inset(panel, s_Colors[i], s_Colors[i]);
                    if (panel != null)
                        panel.CornerRadii = Vector4.Zero;
                }
                KestrelChrome.Caps(m_Names[i]);
                KestrelChrome.Small(m_Shares[i], muted: false);
            }
        }

        private void SetText(UITextComponent text, string value)
        {
            if (text == null)
                return;
            ulong id = text.Entity.ID;
            if (m_LastText.TryGetValue(id, out string last) && last == value)
                return;
            m_LastText[id] = value;
            text.Text = value;
        }
    }
}
