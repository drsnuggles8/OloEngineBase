using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The queue section of the lift panel (#1861): who is waiting by skill, who is on the way,
    // why the queue is what it is and what shortens it. In Glacier Instrument the cards above it
    // hold the queue's length, the wait and the riders. A theme with a form (#2095) counts the
    // queue out instead: a row of small figures with the limit guests accept as a sign between
    // them, and what helps on a plate of its own. Reads one ILiftQueueView; the cause and the
    // remedy are the module's words, the same ones the Guests overlay shows (AUD-14).
    internal sealed class LiftQueueCard
    {
        private const int Skills = 3;
        /// <summary>The most figures one row counts out; a longer queue lets each stand for more guests.</summary>
        internal const int MostFigures = 30;
        private static readonly string[] s_Skills = { "BEGINNERS", "INTERMEDIATES", "EXPERTS" };
        // Where each skill's column starts, as a share of the card: the middle word is the longest.
        private static readonly float[] s_Starts = { 0, 0.32f, 0.73f, 1 };
        // Told apart by order and name first; none of them is a status colour.
        private static readonly Vector4[] s_Colors =
        {
            new Vector4(0.30f, 0.72f, 0.58f, 1), new Vector4(0.35f, 0.56f, 0.95f, 1), new Vector4(0.86f, 0.52f, 0.28f, 1)
        };

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Card, m_Figures, m_LateFigures, m_Limit, m_Tip;
        private readonly UITextComponent m_Title, m_Coming, m_Why, m_Key, m_LimitText, m_TipText;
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
            m_Figures = find("Lift Queue Figures");
            m_LateFigures = find("Lift Queue Late Figures");
            m_Limit = find("Lift Queue Limit");
            m_LimitText = Text("Lift Queue Limit Text");
            m_Key = Text("Lift Queue Key");
            m_Tip = find("Lift Queue Tip");
            m_TipText = Text("Lift Queue Tip Text");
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

        /// <summary>How a queue is counted out: guests per figure (1, 2, 4, 5, 10, 20, 25, 50, ...), and how
        /// many figures wait within the limit guests accept and past it.</summary>
        internal static (int PerFigure, int Within, int Past) Count(int waiting, int waitMinutes, int limitMinutes)
        {
            if (waiting <= 0)
                return (1, 0, 0);
            int per = 1;
            for (int scale = 1; per * MostFigures < waiting; scale *= 10)
                foreach (int step in new[] { 1, 2, 4, 5 })
                {
                    per = step * scale;
                    if (per * MostFigures >= waiting)
                        break;
                }
            int figures = (waiting + per - 1) / per;
            // The queue moves at one pace, so the part that boards within the limit is limit / wait of it.
            int within = waitMinutes <= limitMinutes || waitMinutes <= 0 ? figures : (int)Math.Round((double)figures * limitMinutes / waitMinutes);
            within = Math.Max(0, Math.Min(figures, within));
            return (per, within, figures - within);
        }

        /// <summary>The text under the skill mix: the cause, then what helps.</summary>
        internal static string Explanation(ILiftQueueView queue)
        {
            string cause = queue.QueueCause ?? "";
            if (string.IsNullOrEmpty(queue.QueueRemedy))
                return cause;
            return (cause.Length > 0 ? cause + "\n" : "") + "Helps: " + queue.QueueRemedy;
        }

        /// <summary>Lays the card out at (x, y) for <paramref name="line"/>, or hides it when the
        /// line's queue is unknown. Returns the height it takes with its gap, or 0.</summary>
        public float Present(ILiftView line, float x, float y, float width)
        {
            var queue = line as ILiftQueueView;
            m_Visibility.SetShown(m_Card, queue != null);
            if (m_Card == null || queue == null)
                return 0;
            bool form = KestrelChrome.HasForm;
            var counts = new[] { queue.Beginners, queue.Intermediates, queue.Experts };
            int waiting = counts[0] + counts[1] + counts[2];
            SetText(m_Title, form ? "Who is waiting" : "WHO IS WAITING");
            SetText(m_Coming, $"{HudFormat.Number(queue.OnTheirWay)} on their way");
            for (int i = 0; i < Skills; ++i)
                SetText(m_Names[i], form ? s_Skills[i].Substring(0, 1) + s_Skills[i].Substring(1).ToLowerInvariant() : s_Skills[i]);

            float g = UiText.Growth, inset = form ? 0 : 8, inner = width - 2 * inset;
            float height = form ? Figures(line, inner, g) : 5;
            foreach (Entity part in new[] { m_Figures, m_LateFigures, m_Limit, m_Key?.Entity })
                if (!form)
                    m_Visibility.SetShown(part, false);

            // The heading and who is on the way share a line while both fit.
            float title = UiText.Width(m_Title), coming = UiText.Width(m_Coming), headLine = Math.Max(UiText.Line(m_Title, 9), UiText.Line(m_Coming, 11));
            bool beside = title + coming + 8 <= inner;
            m_Visibility.Place(m_Title?.Entity, new Vector2(inset, height), new Vector2(Math.Min(title, inner), headLine));
            if (!beside)
                height += headLine;
            m_Visibility.Place(m_Coming?.Entity, new Vector2(beside ? width - inset - coming : inset, height), new Vector2(Math.Min(coming, inner), headLine));
            if (m_Coming != null)
                m_Coming.Alignment = beside ? 5 : 3;
            height += headLine + 2;

            bool any = waiting > 0;
            for (int i = 0; i < Skills; ++i)
            {
                foreach (Entity part in new[] { m_Swatches[i], m_Names[i]?.Entity, m_Shares[i]?.Entity })
                    m_Visibility.SetShown(part, any);
                m_Visibility.SetShown(m_Bars[i], any && counts[i] > 0);
            }
            if (any)
                height = Mix(counts, waiting, inset, inner, height, g);

            SetText(m_Why, form ? queue.QueueCause ?? "" : Explanation(queue));
            float why = UiText.Wrap(m_Why, inner);
            m_Visibility.Place(m_Why?.Entity, new Vector2(inset, height), new Vector2(inner, why));
            height += why + (form ? KestrelChrome.Px(8) : 6);
            bool helps = form && !string.IsNullOrEmpty(queue.QueueRemedy);
            m_Visibility.SetShown(m_Tip, helps);
            if (helps)
            {
                SetText(m_TipText, "Helps: " + queue.QueueRemedy);
                float padX = KestrelChrome.Px(16), padY = KestrelChrome.Px(9), tip = KestrelChrome.Px(26), textWidth = inner - padX - tip - KestrelChrome.Px(4);
                float text = UiText.Wrap(m_TipText, textWidth);
                m_Visibility.Place(m_Tip, new Vector2(inset, height), new Vector2(inner, text + 2 * padY));
                m_Visibility.Place(m_TipText?.Entity, new Vector2(padX, padY), new Vector2(textWidth, text));
                height += text + 2 * padY + KestrelChrome.Px(10);
            }
            m_Visibility.Place(m_Card, new Vector2(x, y), new Vector2(width, height));
            return height + 6;
        }

        // One figure for every few guests: those who board within the wait guests accept, the limit as
        // a sign, and those who wait longer in the alert colour. Ends with what one figure stands for.
        private float Figures(ILiftView line, float width, float g)
        {
            int limit = (int)ToleratedWait;
            var (per, within, past) = Count(line.QueueLength, line.WaitMinutes, limit);
            bool any = within + past > 0, late = past > 0;
            m_Visibility.SetShown(m_Figures, within > 0);
            m_Visibility.SetShown(m_LateFigures, late);
            m_Visibility.SetShown(m_Limit, late);
            m_Visibility.SetShown(m_Key?.Entity, any);
            if (!any)
                return 0;
            SetText(m_LimitText, $"{limit} min");
            float sign = late ? UiText.Width(m_LimitText) + KestrelChrome.Px(16) : 0, gap = late ? KestrelChrome.Px(5) : 0;
            // As tall as the row's width allows: a figure is about half as wide as it is tall.
            float slot = Math.Min((width - sign - 2 * gap) / (within + past), KestrelChrome.Px(17) * g);
            float tall = slot * 1.8f, signHeight = UiText.Line(m_LimitText) + KestrelChrome.Px(4), row = Math.Max(tall, late ? signHeight : 0);
            FigureRow(m_Figures, KestrelStyle.Text, 0, row - tall, slot * within, tall, within);
            float at = slot * within + gap;
            m_Visibility.Place(m_Limit, new Vector2(at, row - tall * 0.5f - signHeight * 0.5f), new Vector2(sign, signHeight));
            m_Visibility.Place(m_LimitText?.Entity, Vector2.Zero, new Vector2(sign, signHeight));
            FigureRow(m_LateFigures, KestrelStyle.StateClosed, at + sign + gap, row - tall, slot * past, tall, past);
            SetText(m_Key, per == 1 ? "One figure is one guest." : $"One figure is {HudFormat.Number(per)} guests.");
            float key = UiText.Wrap(m_Key, width);
            m_Visibility.Place(m_Key?.Entity, new Vector2(0, row + KestrelChrome.Px(4)), new Vector2(width, key));
            return row + KestrelChrome.Px(4) + key + KestrelChrome.Px(8);
        }

        private void FigureRow(Entity row, Vector4 color, float x, float y, float width, float height, int count)
        {
            KestrelChrome.Figures(row?.GetComponent<UIProgressBarComponent>(), "figure", color, color, Math.Max(1, count), 1, 0);
            m_Visibility.Place(row, new Vector2(x, y), new Vector2(width, height));
        }

        private static uint s_ToleratedWait;

        // The module's own limit, read once: it is a constant of the game's rules. Ten minutes without
        // the module (a check that runs no KESTREL world).
        private static uint ToleratedWait
        {
            get
            {
                if (s_ToleratedWait == 0)
                {
                    try
                    {
                        s_ToleratedWait = Math.Max(1u, InternalCalls.Guests_GetToleratedWaitMinutes());
                    }
                    catch (MissingMethodException)
                    {
                        s_ToleratedWait = 10;
                    }
                }
                return s_ToleratedWait;
            }
        }

        // The skill mix: a bar split by share, then each skill's name and number, side by side while
        // they fit and below each other otherwise.
        private float Mix(int[] counts, int waiting, float inset, float inner, float top, float g)
        {
            int[] percent = Percentages(counts);
            float bar = 7 * Math.Min(g, 1.6f), left = inset;
            float swatch = 5 * g, name = 0, share = 0;
            for (int i = 0; i < Skills; ++i)
            {
                SetText(m_Shares[i], $"{HudFormat.Number(counts[i])}  ({percent[i]} %)");
                float part = inner * counts[i] / waiting;
                m_Visibility.Place(m_Bars[i], new Vector2(left, top), new Vector2(part, bar));
                left += part;
                name = Math.Max(name, UiText.Line(m_Names[i], 9));
                share = Math.Max(share, UiText.Line(m_Shares[i], 12));
            }
            float y = top + bar + 5;
            bool fits = true;
            for (int i = 0; i < Skills; ++i)
                fits &= swatch + 3 + Math.Max(UiText.Width(m_Names[i]), UiText.Width(m_Shares[i])) <= (s_Starts[i + 1] - s_Starts[i]) * inner;
            for (int i = 0; i < Skills; ++i)
            {
                float x = inset + (fits ? s_Starts[i] * inner : 0), width = (fits ? (s_Starts[i + 1] - s_Starts[i]) * inner : inner) - swatch - 3;
                float names = UiText.Width(m_Names[i]);
                m_Visibility.Place(m_Swatches[i], new Vector2(x, y + (name - swatch) * 0.5f), new Vector2(swatch, swatch));
                m_Visibility.Place(m_Names[i]?.Entity, new Vector2(x + swatch + 3, y), new Vector2(Math.Min(names, width), name));
                m_Visibility.Place(m_Shares[i]?.Entity, fits ? new Vector2(x + swatch + 3, y + name) : new Vector2(x + swatch + 9 + names, y),
                                   new Vector2(Math.Max(20, fits ? width : width - names - 6), fits ? share : name));
                if (!fits)
                    y += Math.Max(name, share) + 2;
            }
            return fits ? y + name + share + 4 : y + 2;
        }

        public void ApplyStyle()
        {
            bool form = KestrelChrome.HasForm;
            var card = m_Card?.GetComponent<UIPanelComponent>();
            if (form)
                KestrelChrome.Clear(card);
            else
                KestrelChrome.Inset(card);
            KestrelChrome.Caps(m_Title, accent: true);
            KestrelChrome.Small(m_Coming, muted: false);
            KestrelChrome.Small(m_Why, muted: false);
            KestrelChrome.Small(m_Key);
            if (form)
            {
                PartPaint limit = KestrelChrome.Paint(UiPart.Chip, UiPaint.Main), helps = KestrelChrome.Paint(UiPart.Tip, UiPaint.Map);
                KestrelChrome.Dress(m_Limit?.GetComponent<UIPanelComponent>(), UiPart.Chip, limit);
                KestrelChrome.Dress(m_Tip?.GetComponent<UIPanelComponent>(), UiPart.Tip, helps);
                KestrelChrome.Strong(m_LimitText);
                KestrelChrome.Small(m_TipText, muted: false);
                if (m_LimitText != null)
                {
                    m_LimitText.FontSize = KestrelChrome.SmallType;
                    m_LimitText.Color = limit.Ink;
                }
                if (m_TipText != null)
                    m_TipText.Color = helps.Ink;
            }
            m_Visibility.SetShown(m_Tip, false);
            // A form's own paints for the three skills; order and names tell them apart there too.
            Vector4[] colors = !form ? s_Colors
                : new[] { KestrelStyle.Form == KestrelForm.Boards ? KestrelStyle.StateOpen : KestrelStyle.AccentHover, KestrelStyle.StateTest, KestrelStyle.Text };
            for (int i = 0; i < Skills; ++i)
            {
                foreach (Entity part in new[] { m_Bars[i], m_Swatches[i] })
                {
                    var panel = part?.GetComponent<UIPanelComponent>();
                    if (panel == null)
                        continue;
                    KestrelChrome.Clear(panel);
                    panel.BackgroundColor = colors[i];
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
