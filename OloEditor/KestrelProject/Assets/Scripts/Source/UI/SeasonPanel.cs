using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The page at the season's end (#2179): earned, spent and the result in large figures, a few smaller lines,
    /// what is left until the next winter, and the ways on. A line with an arrow opens the panel that says more. The Resort panel opens it again.</summary>
    internal sealed class SeasonPanel
    {
        private const int Figures = 3, Rows = 5, NextRows = 4, Ways = 3;
        private static readonly string[] s_Figures = { "Earned", "Spent", "Result" };
        private static readonly AdvanceTarget[] s_Targets = { AdvanceTarget.Autumn, AdvanceTarget.FirstSnow };

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Entity m_Close, m_Rule, m_FootRule;
        private readonly UIImageComponent m_CloseIcon;
        private readonly UITextComponent m_Title, m_Subtitle, m_NextTitle, m_Help;
        private readonly OpeningLine[] m_FigureOpens = new OpeningLine[Figures], m_RowOpens = new OpeningLine[Rows], m_NextOpens = new OpeningLine[NextRows];
        private readonly UITextComponent[] m_NextName = new UITextComponent[NextRows], m_NextText = new UITextComponent[NextRows];
        private SeasonDetail m_Asked;
        private readonly UITextComponent[] m_FigureName = new UITextComponent[Figures], m_Figure = new UITextComponent[Figures];
        private readonly UITextComponent[] m_Name = new UITextComponent[Rows], m_Text = new UITextComponent[Rows], m_WayLabel = new UITextComponent[Ways];
        private readonly Entity[] m_Way = new Entity[Ways];
        private readonly ButtonClick[] m_WayClick = new ButtonClick[Ways];
        private readonly ButtonClick m_CloseClick;
        private SeasonReport m_Report;
        // There are months to skip: the season is over and the next one has not begun.
        private bool m_CanSkip;
        private bool m_Sample;
        private (long Revision, int Style, int Layout, float Growth) m_Shown;

        /// <summary>The surface of a line that opens something: a tint under the pointer and an arrow at its end.</summary>
        private sealed class OpeningLine
        {
            private readonly WidgetVisibility m_Visibility;
            private readonly Entity m_Surface;
            private readonly UIImageComponent m_Arrow;
            private readonly ButtonClick m_Click;
            private SeasonDetail m_Opens;

            public OpeningLine(Func<string, Entity> find, WidgetVisibility visibility, string name)
            {
                m_Visibility = visibility;
                m_Surface = find($"Season {name}");
                m_Arrow = find($"Season {name} Arrow")?.GetComponent<UIImageComponent>();
                m_Click = new ButtonClick(m_Surface);
            }

            public SeasonDetail Poll() => m_Click.Poll() ? m_Opens : SeasonDetail.None;

            public void ApplyStyle()
            {
                KestrelChrome.Bare(m_Surface?.GetComponent<UIButtonComponent>());
                KestrelChrome.Icon(m_Arrow, "right", KestrelStyle.TextMuted);
            }

            public static float ArrowSize => KestrelChrome.RenderedFontSize(KestrelChrome.BodyType) * 0.9f;

            /// <summary>Lays it behind a line; <paramref name="arrowX"/> is measured from the line's start.</summary>
            public void Place(SeasonDetail opens, float x, float y, float width, float height, float arrowX, float arrowY)
            {
                m_Opens = opens;
                bool shown = opens != SeasonDetail.None;
                m_Visibility.SetShown(m_Surface, shown);
                m_Visibility.SetShown(m_Arrow?.Entity, shown);
                if (!shown)
                    return;
                const float around = 3;
                m_Visibility.Place(m_Surface, new Vector2(x - around, y - 1), new Vector2(width + 2 * around, height + 2));
                m_Visibility.Place(m_Arrow?.Entity, new Vector2(x + arrowX, y + arrowY), new Vector2(ArrowSize, ArrowSize));
            }
        }

        public bool IsOpen { get; private set; }
        public PanelFrame Frame { get; }

        public SeasonPanel(Func<string, Entity> find)
        {
            UITextComponent Text(string name) => find("Season " + name)?.GetComponent<UITextComponent>();
            Frame = new PanelFrame(find, m_Visibility, "Season Panel");
            m_Title = Text("Title");
            m_Subtitle = Text("Subtitle");
            m_NextTitle = Text("Next Title");
            m_Help = Text("Help");
            SetText(m_NextTitle, "Until next winter");
            m_Close = find("Season Close");
            m_CloseClick = new ButtonClick(m_Close);
            m_CloseIcon = find("Season Close Icon")?.GetComponent<UIImageComponent>();
            m_Rule = find("Season Rule");
            m_FootRule = find("Season Foot Rule");
            for (int i = 0; i < Figures; ++i)
            {
                m_FigureName[i] = Text($"Figure Name {i}");
                m_Figure[i] = Text($"Figure {i}");
                m_FigureOpens[i] = new OpeningLine(find, m_Visibility, $"Figure Line {i}");
                SetText(m_FigureName[i], s_Figures[i]);
            }
            for (int i = 0; i < Rows; ++i)
            {
                m_Name[i] = Text($"Name {i}");
                m_Text[i] = Text($"Text {i}");
                m_RowOpens[i] = new OpeningLine(find, m_Visibility, $"Line {i}");
            }
            for (int i = 0; i < NextRows; ++i)
            {
                m_NextName[i] = Text($"Next Name {i}");
                m_NextText[i] = Text($"Next Text {i}");
                m_NextOpens[i] = new OpeningLine(find, m_Visibility, $"Next Line {i}");
            }
            for (int i = 0; i < Ways; ++i)
            {
                m_Way[i] = find($"Season Way {i}");
                m_WayClick[i] = new ButtonClick(m_Way[i]);
                m_WayLabel[i] = Text($"Way Label {i}");
            }
            SetText(m_WayLabel[0], $"Advance to 1 {HudFormat.MonthName(ResortCalendar.AutumnMonth)}");
            SetText(m_WayLabel[1], "Advance to the first snow");
            ApplyStyle();
            m_Visibility.SetShown(Frame.Panel, false);
        }

        /// <param name="sample">A season for a picture instead of the game's own.</param>
        /// <returns>False when no season is over yet.</returns>
        public bool Open(IResortStateView view, SeasonReport sample = null)
        {
            m_Sample = sample != null;
            m_Report = sample;
            m_Shown = default;
            IsOpen = true;
            Frame.Rewind();
            Refresh(view);
            IsOpen = m_Report != null;
            m_Visibility.SetShown(Frame.Panel, IsOpen);
            return IsOpen;
        }

        // Loans are paid while the page is open, and the next season may begin.
        private void Refresh(IResortStateView view)
        {
            var now = (view.Revision, KestrelStyle.Version, HudLayout.Revision, UiText.Growth);
            if (!IsOpen || !(view.Calendar is ResortCalendar calendar) || now.Equals(m_Shown))
                return;
            m_Shown = now;
            if (!m_Sample)
                m_Report = SeasonReport.Read();
            // An earlier save was loaded: that season is not over there.
            if (m_Report == null)
            {
                Close();
                return;
            }
            m_CanSkip = m_Sample || !view.InSkiSeason;
            Present(view, calendar);
        }

        public void Close()
        {
            if (!IsOpen)
                return;
            IsOpen = false;
            m_Visibility.SetShown(Frame.Panel, false);
        }

        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            IsOpen && CanvasRect.Contains(Frame.Panel, cursor, viewport, KestrelStyle.CanvasSize);

        /// <summary>Once per frame, open or not. Returns where the player wants to go, on the frame of the click.</summary>
        public AdvanceTarget? Update(IResortStateView view)
        {
            AdvanceTarget? target = null;
            for (int i = 0; i < Ways; ++i)
            {
                if (!m_WayClick[i].Poll() || !IsOpen)
                    continue;
                if (i < s_Targets.Length)
                    target = s_Targets[i];
                else
                    Close();
            }
            m_Asked = SeasonDetail.None;
            foreach (OpeningLine[] lines in new[] { m_FigureOpens, m_RowOpens, m_NextOpens })
                foreach (OpeningLine line in lines)
                    if (line.Poll() is SeasonDetail detail && detail != SeasonDetail.None && IsOpen)
                        m_Asked = detail;
            if (m_CloseClick.Poll())
                Close();
            Frame.Update();
            if (target.HasValue)
                Close();
            Refresh(view);
            return target;
        }

        /// <summary>What the player wants to see more of, once.</summary>
        public SeasonDetail TakeDetail()
        {
            SeasonDetail asked = m_Asked;
            m_Asked = SeasonDetail.None;
            return asked;
        }

        public void ApplyStyle()
        {
            Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Subtitle);
            KestrelChrome.IconButton(m_Close?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.Rule(m_Rule?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(m_FootRule?.GetComponent<UIPanelComponent>());
            for (int i = 0; i < Figures; ++i)
            {
                KestrelChrome.Caps(m_FigureName[i]);
                KestrelChrome.Value(m_Figure[i]);
            }
            for (int i = 0; i < Rows; ++i)
            {
                KestrelChrome.Body(m_Name[i], muted: true);
                KestrelChrome.Body(m_Text[i]);
            }
            KestrelChrome.Strong(m_NextTitle);
            KestrelChrome.Body(m_Help);
            for (int i = 0; i < NextRows; ++i)
            {
                KestrelChrome.Body(m_NextName[i], muted: true);
                KestrelChrome.Body(m_NextText[i]);
            }
            foreach (OpeningLine[] lines in new[] { m_FigureOpens, m_RowOpens, m_NextOpens })
                foreach (OpeningLine line in lines)
                    line.ApplyStyle();
            StyleWays(true);
            m_Shown = default;
        }

        // The first way is the strong one, unless the money is not enough: then none is recommended.
        private void StyleWays(bool recommended)
        {
            for (int i = 0; i < Ways; ++i)
            {
                bool strong = i == 0 && recommended;
                KestrelChrome.Part(m_Way[i]?.GetComponent<UIButtonComponent>(), m_WayLabel[i], UiPart.Button, strong && !KestrelChrome.HasForm, strong ? UiPaint.Go : UiPaint.Plain);
                if (m_WayLabel[i] != null)
                    m_WayLabel[i].FontSize = KestrelChrome.BodyType;
            }
        }

        private static Vector4 Warning => KestrelChrome.InkOver(KestrelStyle.StateClosedText, KestrelStyle.Surface);

        private void Present(IResortStateView view, ResortCalendar calendar)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, pad = form ? PanelFrame.Pad : 14, width = HudLayout.Grow(form ? 400 : 380, 0.5f), inner = width - 2 * pad, gap = KestrelChrome.Px(10);
            SetText(m_Title, m_Report.Title(calendar));
            SetText(m_Subtitle, m_Report.Subtitle(calendar));
            float head = Frame.Head(width, null, m_Title, m_Subtitle, m_Close, KestrelChrome.CloseSize, "star");
            KestrelChrome.FitIcon(m_CloseIcon, KestrelChrome.CloseSize, g);

            // Three large figures side by side, as large as their widest leaves room for.
            string[] figures = { KestrelMoney.FormatMoney(m_Report.Earned), KestrelMoney.FormatMoney(m_Report.Spent), SeasonReport.Signed(m_Report.Result) };
            float cell = (inner - 2 * gap) / Figures, large = KestrelChrome.BodyType * 1.8f, widest = 0, names = 0, tall = 0, y = form ? KestrelChrome.Px(6) : 4;
            for (int i = 0; i < Figures; ++i)
            {
                SetText(m_Figure[i], figures[i]);
                if (m_Figure[i] != null)
                    m_Figure[i].FontSize = large;
                widest = Math.Max(widest, UiText.Width(m_Figure[i]));
                names = Math.Max(names, UiText.Line(m_FigureName[i]));
            }
            for (int i = 0; i < Figures; ++i)
            {
                if (m_Figure[i] != null && widest > cell)
                    m_Figure[i].FontSize = large * cell / widest * 0.98f;
                tall = Math.Max(tall, UiText.Line(m_Figure[i]));
            }
            if (m_Figure[2] != null)
                m_Figure[2].Color = m_Report.Result < 0 ? Warning : KestrelStyle.Text;
            for (int i = 0; i < Figures; ++i)
            {
                float x = pad + i * (cell + gap);
                m_Visibility.Place(m_FigureName[i]?.Entity, new Vector2(x, y), new Vector2(cell, names));
                m_Visibility.Place(m_Figure[i]?.Entity, new Vector2(x, y + names), new Vector2(cell, tall));
                m_FigureOpens[i].Place(SeasonDetail.Results, x, y, cell, names + tall, UiText.Width(m_FigureName[i]) + 3, (names - OpeningLine.ArrowSize) * 0.5f);
            }
            y += names + tall + gap;
            m_Visibility.Place(m_Rule, new Vector2(pad, y), new Vector2(inner, KestrelChrome.RuleHeight));
            y += KestrelChrome.RuleHeight + gap;

            List<SeasonLine> lines = m_Report.Lines(calendar);
            float left = 0;
            for (int i = 0; i < Rows; ++i)
            {
                bool shown = i < lines.Count;
                m_Visibility.SetShown(m_Name[i]?.Entity, shown);
                m_Visibility.SetShown(m_Text[i]?.Entity, shown);
                if (!shown)
                {
                    m_RowOpens[i].Place(SeasonDetail.None, 0, 0, 0, 0, 0, 0);
                    continue;
                }
                SetText(m_Name[i], lines[i].Name);
                SetText(m_Text[i], lines[i].Text);
                left = Math.Max(left, UiText.Width(m_Name[i]));
            }
            left += KestrelChrome.Px(18);
            for (int i = 0; i < Math.Min(Rows, lines.Count); ++i)
            {
                float arrow = OpeningLine.ArrowSize, text = UiText.Wrap(m_Text[i], inner - left - arrow), line = UiText.Line(m_Name[i]);
                m_Visibility.Place(m_Name[i]?.Entity, new Vector2(pad, y), new Vector2(left, line));
                m_Visibility.Place(m_Text[i]?.Entity, new Vector2(pad + left, y), new Vector2(inner - left - arrow, text));
                m_RowOpens[i].Place(lines[i].Opens, pad, y, inner, Math.Max(text, line), inner - arrow, (line - arrow) * 0.5f);
                y += Math.Max(text, line) + KestrelChrome.Px(4);
            }

            // What is left until then, over the buttons that skip it. With large text it scrolls with the rest; the
            // buttons, and what helps when the money is not enough, stay in view.
            string helps = null;
            List<SeasonLine> next = m_CanSkip ? m_Report.UntilNextWinter(calendar, view.Money, out helps) : new List<SeasonLine>();
            m_Visibility.SetShown(m_FootRule, m_CanSkip);
            m_Visibility.SetShown(m_NextTitle?.Entity, m_CanSkip);
            m_Visibility.SetShown(m_Help?.Entity, helps != null);
            float titled = UiText.Line(m_NextTitle), words = 0, nextLeft = 0, nextRight = 0;
            for (int i = 0; i < NextRows; ++i)
            {
                bool shown = i < next.Count;
                m_Visibility.SetShown(m_NextName[i]?.Entity, shown);
                m_Visibility.SetShown(m_NextText[i]?.Entity, shown);
                if (!shown)
                    continue;
                SetText(m_NextName[i], next[i].Name);
                SetText(m_NextText[i], next[i].Text);
                if (m_NextText[i] != null)
                    m_NextText[i].Color = helps != null && i == next.Count - 1 ? Warning : KestrelStyle.Text;
                nextLeft = Math.Max(nextLeft, UiText.Width(m_NextName[i]));
                nextRight = Math.Max(nextRight, UiText.Width(m_NextText[i]));
            }
            if (m_CanSkip)
            {
                y += KestrelChrome.Px(6);
                m_Visibility.Place(m_FootRule, new Vector2(pad, y), new Vector2(inner, KestrelChrome.RuleHeight));
                y += KestrelChrome.RuleHeight + gap;
                m_Visibility.Place(m_NextTitle?.Entity, new Vector2(pad, y), new Vector2(inner, titled));
                y += titled;
            }
            float column = nextLeft + KestrelChrome.Px(18);
            for (int i = 0; i < NextRows; ++i)
            {
                if (i >= next.Count)
                {
                    m_NextOpens[i].Place(SeasonDetail.None, 0, 0, 0, 0, 0, 0);
                    continue;
                }
                float line = UiText.Line(m_NextName[i]), arrow = OpeningLine.ArrowSize, room = Math.Min(nextRight, inner - column - arrow), tallest = Math.Max(line, UiText.Wrap(m_NextText[i], room));
                m_Visibility.Place(m_NextName[i]?.Entity, new Vector2(pad, y), new Vector2(nextLeft, line));
                m_Visibility.Place(m_NextText[i]?.Entity, new Vector2(pad + column, y), new Vector2(room, tallest));
                m_NextOpens[i].Place(next[i].Opens, pad, y, inner, tallest, inner - arrow, (line - arrow) * 0.5f);
                y += tallest + KestrelChrome.Px(3);
            }
            float foot = gap;
            if (helps != null)
            {
                SetText(m_Help, helps);
                if (m_Help != null)
                    m_Help.Color = Warning;
                words = UiText.Wrap(m_Help, inner);
                foot += words + gap;
            }
            StyleWays(helps == null);
            SetText(m_WayLabel[2], m_CanSkip ? "Go on without advancing" : "Close");
            float act = Math.Max(24, UiText.Line(m_WayLabel[0]) + (form ? KestrelChrome.Px(17) : 9)), between = KestrelChrome.Px(8);
            bool autumn = m_CanSkip && calendar.NextMorningOf(ResortCalendar.AutumnMonth, 1, view.Now) < calendar.NextMorningOf(calendar.SeasonOpenMonth, calendar.SeasonOpenDay, view.Now);
            bool[] can = { autumn, m_CanSkip, true };
            float buttons = 0;
            for (int i = 0; i < Ways; ++i)
            {
                m_Visibility.SetShown(m_Way[i], can[i]);
                buttons += can[i] ? act + between : 0;
            }
            foot += buttons + (form ? KestrelChrome.Px(24) : 4);

            // In the middle: the clock stands still and this is what there is to see.
            float from = Math.Max(HudLayout.RailRight + KestrelChrome.Px(24), (HudLayout.Canvas.X - width) * 0.5f);
            // Under the speeds, and under the readouts where large text brings it below them.
            float top = from < HudLayout.BarRight + KestrelStyle.PanelGap ? Math.Max(HudLayout.RightTop, HudLayout.BarBottom + KestrelStyle.PanelGap) : HudLayout.RightTop;
            float at = Frame.Fit(head, y, foot, HudLayout.RoomAt(top, from)) + gap;
            if (helps != null)
            {
                m_Visibility.Place(m_Help?.Entity, new Vector2(pad, at), new Vector2(inner, words));
                at += words + gap;
            }
            for (int i = 0; i < Ways; ++i)
            {
                if (!can[i])
                    continue;
                m_Visibility.Place(m_Way[i], new Vector2(pad, at), new Vector2(inner, act));
                m_Visibility.Place(m_WayLabel[i]?.Entity, Vector2.Zero, new Vector2(inner, act));
                at += act + between;
            }
            Frame.MoveTo(from, top);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
