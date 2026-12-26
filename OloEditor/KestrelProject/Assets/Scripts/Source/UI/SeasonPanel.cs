using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The page at the season's end (#2179): earned, spent and the result in large figures, a few smaller lines,
    /// what the months until the next season cost, and the ways on. The Resort panel opens it again.</summary>
    internal sealed class SeasonPanel
    {
        private const int Figures = 3, Rows = 5, Ways = 3;
        private static readonly string[] s_Figures = { "Earned", "Spent", "Result" };
        private static readonly AdvanceTarget[] s_Targets = { AdvanceTarget.Autumn, AdvanceTarget.FirstSnow };

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Entity m_Close, m_Rule, m_FootRule;
        private readonly UIImageComponent m_CloseIcon;
        private readonly UITextComponent m_Title, m_Subtitle, m_Costs;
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

        public bool IsOpen { get; private set; }
        public PanelFrame Frame { get; }

        public SeasonPanel(Func<string, Entity> find)
        {
            UITextComponent Text(string name) => find("Season " + name)?.GetComponent<UITextComponent>();
            Frame = new PanelFrame(find, m_Visibility, "Season Panel");
            m_Title = Text("Title");
            m_Subtitle = Text("Subtitle");
            m_Costs = Text("Costs");
            m_Close = find("Season Close");
            m_CloseClick = new ButtonClick(m_Close);
            m_CloseIcon = find("Season Close Icon")?.GetComponent<UIImageComponent>();
            m_Rule = find("Season Rule");
            m_FootRule = find("Season Foot Rule");
            for (int i = 0; i < Figures; ++i)
            {
                m_FigureName[i] = Text($"Figure Name {i}");
                m_Figure[i] = Text($"Figure {i}");
                SetText(m_FigureName[i], s_Figures[i]);
            }
            for (int i = 0; i < Rows; ++i)
            {
                m_Name[i] = Text($"Name {i}");
                m_Text[i] = Text($"Text {i}");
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
            if (m_CloseClick.Poll())
                Close();
            Frame.Update();
            if (target.HasValue)
                Close();
            Refresh(view);
            return target;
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
            KestrelChrome.Body(m_Costs);
            for (int i = 0; i < Ways; ++i)
            {
                KestrelChrome.Part(m_Way[i]?.GetComponent<UIButtonComponent>(), m_WayLabel[i], UiPart.Button, i == 0 && !KestrelChrome.HasForm, i == 0 ? UiPaint.Go : UiPaint.Plain);
                if (m_WayLabel[i] != null)
                    m_WayLabel[i].FontSize = KestrelChrome.BodyType;
            }
            m_Shown = default;
        }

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
                m_Figure[2].Color = m_Report.Result < 0 ? KestrelChrome.InkOver(KestrelStyle.StateClosedText, KestrelStyle.Surface) : KestrelStyle.Text;
            for (int i = 0; i < Figures; ++i)
            {
                float x = pad + i * (cell + gap);
                m_Visibility.Place(m_FigureName[i]?.Entity, new Vector2(x, y), new Vector2(cell, names));
                m_Visibility.Place(m_Figure[i]?.Entity, new Vector2(x, y + names), new Vector2(cell, tall));
            }
            y += names + tall + gap;
            m_Visibility.Place(m_Rule, new Vector2(pad, y), new Vector2(inner, KestrelChrome.RuleHeight));
            y += KestrelChrome.RuleHeight + gap;

            List<(string Name, string Text)> lines = m_Report.Lines(calendar);
            float left = 0;
            for (int i = 0; i < Rows; ++i)
            {
                bool shown = i < lines.Count;
                m_Visibility.SetShown(m_Name[i]?.Entity, shown);
                m_Visibility.SetShown(m_Text[i]?.Entity, shown);
                if (!shown)
                    continue;
                SetText(m_Name[i], lines[i].Name);
                SetText(m_Text[i], lines[i].Text);
                left = Math.Max(left, UiText.Width(m_Name[i]));
            }
            left += KestrelChrome.Px(18);
            for (int i = 0; i < Math.Min(Rows, lines.Count); ++i)
            {
                float text = UiText.Wrap(m_Text[i], inner - left), line = UiText.Line(m_Name[i]);
                m_Visibility.Place(m_Name[i]?.Entity, new Vector2(pad, y), new Vector2(left, line));
                m_Visibility.Place(m_Text[i]?.Entity, new Vector2(pad + left, y), new Vector2(inner - left, text));
                y += Math.Max(text, line) + KestrelChrome.Px(4);
            }

            // What the months until then cost stands over the buttons that skip them, and both stay in view.
            m_Visibility.SetShown(m_FootRule, m_CanSkip);
            m_Visibility.SetShown(m_Costs?.Entity, m_CanSkip);
            float foot = gap, words = 0;
            if (m_CanSkip)
            {
                SetText(m_Costs, m_Report.CostsUntilThen(calendar, view.Money, out bool worry));
                if (m_Costs != null)
                    m_Costs.Color = worry ? KestrelChrome.InkOver(KestrelStyle.StateClosedText, KestrelStyle.Surface) : KestrelStyle.Text;
                words = UiText.Wrap(m_Costs, inner);
                foot += KestrelChrome.RuleHeight + gap + words + gap;
            }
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
            foot += buttons + (form ? KestrelChrome.Px(14) : 4);

            // In the middle: the clock stands still and this is what there is to see.
            float from = Math.Max(HudLayout.RailRight + KestrelChrome.Px(24), (HudLayout.Canvas.X - width) * 0.5f);
            // Under the speeds, and under the readouts where large text brings it below them.
            float top = from < HudLayout.BarRight + KestrelStyle.PanelGap ? Math.Max(HudLayout.RightTop, HudLayout.BarBottom + KestrelStyle.PanelGap) : HudLayout.RightTop;
            float at = Frame.Fit(head, y, foot, HudLayout.RoomAt(top, from)) + gap;
            if (m_CanSkip)
            {
                m_Visibility.Place(m_FootRule, new Vector2(pad, at), new Vector2(inner, KestrelChrome.RuleHeight));
                at += KestrelChrome.RuleHeight + gap;
                m_Visibility.Place(m_Costs?.Entity, new Vector2(pad, at), new Vector2(inner, words));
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
