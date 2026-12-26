using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>The list of problems (#2095, #2177): the problems sign opens it on the right. Each row says
    /// what does not work, why, and what helps where the game knows it; Show selects the thing. It lists
    /// what the module finds (Kestrel::Problems) and never writes any state.</summary>
    internal sealed class ProblemsPanel
    {
        public const int Rows = 8;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly PanelFrame m_Frame;
        private readonly ButtonClick m_Open, m_Close;
        private readonly Entity m_OpenButton, m_CloseEntity;
        private readonly UITextComponent m_Title, m_Subtitle, m_Empty;
        private readonly Entity[] m_Rules = new Entity[Rows], m_Signs = new Entity[Rows], m_Shows = new Entity[Rows];
        private readonly UITextComponent[] m_Numbers = new UITextComponent[Rows], m_Levels = new UITextComponent[Rows], m_Whats = new UITextComponent[Rows],
                                           m_Whys = new UITextComponent[Rows], m_ShowLabels = new UITextComponent[Rows];
        private readonly ButtonClick[] m_ShowClicks = new ButtonClick[Rows];
        private readonly RowClicks<ResortProblem> m_ShowRows = new RowClicks<ResortProblem>(Rows);
        private readonly Action<ResortProblem> m_Show;
        private List<ResortProblem> m_Problems = new List<ResortProblem>();
        private long m_CollectedAt = -1;
        private bool m_Stale = true;
        private int m_Layout;
        private float m_Growth;

        public bool IsOpen { get; private set; }
        public bool IsBound => m_Frame.Panel != null && m_Open.IsBound;
        public IReadOnlyList<ResortProblem> Problems => m_Problems;
        public PanelFrame Frame => m_Frame;

        public ProblemsPanel(Func<string, Entity> find, Action<ResortProblem> show)
        {
            m_Show = show ?? throw new ArgumentNullException(nameof(show));
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_OpenButton = find("Problems Button");
            m_Open = new ButtonClick(m_OpenButton);
            m_Frame = new PanelFrame(find, m_Visibility, "Problems Panel");
            m_CloseEntity = find("Problems Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseIcon = find("Problems Close Icon")?.GetComponent<UIImageComponent>();
            m_Title = Text("Problems Title");
            m_Subtitle = Text("Problems Subtitle");
            m_Empty = Text("Problems Empty");
            for (int i = 0; i < Rows; ++i)
            {
                m_Rules[i] = find($"Problem Rule {i}");
                m_Signs[i] = find($"Problem Sign {i}");
                m_Numbers[i] = Text($"Problem Number {i}");
                m_Levels[i] = Text($"Problem Level {i}");
                m_Whats[i] = Text($"Problem What {i}");
                m_Whys[i] = Text($"Problem Why {i}");
                m_Shows[i] = find($"Problem Show {i}");
                m_ShowLabels[i] = Text($"Problem Show Label {i}");
                m_ShowClicks[i] = new ButtonClick(m_Shows[i]);
                SetText(m_ShowLabels[i], "Show");
            }
            SetText(Text("Problems Button Label"), "Problems");
            SetText(m_Title, "Problems");
            SetText(m_Empty, "Nothing is wrong.");
            ApplyStyle();
            m_Visibility.SetShown(m_Frame.Panel, false);
        }

        private readonly UIImageComponent m_CloseIcon;

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.IconButton(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Subtitle);
            KestrelChrome.Body(m_Empty);
            for (int i = 0; i < Rows; ++i)
            {
                KestrelChrome.Rule(m_Rules[i]?.GetComponent<UIPanelComponent>(), subtle: true);
                KestrelChrome.Strong(m_Numbers[i]);
                KestrelChrome.Small(m_Levels[i], muted: false);
                KestrelChrome.Strong(m_Whats[i]);
                KestrelChrome.Small(m_Whys[i], muted: false);
                KestrelChrome.Control(m_Shows[i]?.GetComponent<UIButtonComponent>());
                KestrelChrome.Small(m_ShowLabels[i], muted: false);
            }
            m_Stale = true;
        }

        public void SetOpen(bool open)
        {
            if (IsOpen == open)
                return;
            IsOpen = open;
            if (open)
                m_Frame.Rewind();
            m_Stale = true;
            m_Visibility.SetShown(m_Frame.Panel, open);
        }

        public void Close() => SetOpen(false);

        /// <summary>True when the pointer is over the open panel or the sign that opens it.</summary>
        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, KestrelStyle.CanvasSize) ||
            (IsOpen && CanvasRect.Contains(m_Frame.Panel, cursor, viewport, KestrelStyle.CanvasSize));

        /// <summary>Once per frame. True on the frame the panel opened, so the HUD can close its others.</summary>
        public bool Update(IResortStateView view)
        {
            bool opened = false;
            if (m_Open.Poll())
            {
                SetOpen(!IsOpen);
                opened = IsOpen;
            }
            if (m_Close.Poll())
                Close();
            m_Frame.Update();
            // Before the list is read again: a press is on the row the player saw.
            ResortProblem? clicked = null;
            for (int i = 0; i < Rows; ++i)
            {
                ResortProblem? row = m_ShowRows.Poll(i, m_ShowClicks[i], i < m_Problems.Count ? m_Problems[i] : (ResortProblem?)null);
                if (IsOpen && row?.HasPlace == true)
                    clicked = row;
            }
            if (view != null && view.Revision != m_CollectedAt)
            {
                m_CollectedAt = view.Revision;
                List<ResortProblem> now = ProblemList.Collect(view);
                if (!Same(now, m_Problems))
                {
                    m_Problems = now;
                    m_Stale = true;
                }
            }
            if (clicked is ResortProblem problem)
            {
                Close();
                m_Show(problem);
            }
            if (IsOpen && (m_Stale || m_Layout != HudLayout.Revision || Math.Abs(m_Growth - UiText.Growth) > 0.001f))
                Present();
            return opened;
        }

        private static bool Same(List<ResortProblem> a, List<ResortProblem> b)
        {
            if (a.Count != b.Count)
                return false;
            for (int i = 0; i < a.Count; ++i)
                if (a[i].Level != b[i].Level || a[i].What != b[i].What || a[i].Why != b[i].Why || a[i].Helps != b[i].Helps || a[i].Outlook != b[i].Outlook ||
                    a[i].Lift != b[i].Lift || a[i].Building != b[i].Building || !SameThings(a[i].Things, b[i].Things))
                    return false;
            return true;
        }

        // The feed goes by the things of a row, and a row names only two of them.
        private static bool SameThings(ulong[] a, ulong[] b)
        {
            if (a.Length != b.Length)
                return false;
            for (int i = 0; i < a.Length; ++i)
                if (a[i] != b[i])
                    return false;
            return true;
        }

        private void Present()
        {
            m_Stale = false;
            m_Layout = HudLayout.Revision;
            m_Growth = UiText.Growth;
            int count = m_Problems.Count, shown = Math.Min(Rows, count);
            SetText(m_Subtitle, count == 0 ? "None now" : count > Rows ? $"The worst {Rows} of {count}" : "The worst first");
            float g = UiText.Growth, pad = PanelFrame.Pad;
            float width = HudLayout.Grow(KestrelChrome.HasForm ? 384 : 330, 0.5f);
            float head = m_Frame.Head(width, null, m_Title, m_Subtitle, m_CloseEntity, KestrelChrome.CloseSize, "problems");
            KestrelChrome.FitIcon(m_CloseIcon, KestrelChrome.CloseSize, g);

            float gap = KestrelChrome.Px(10), sign = KestrelChrome.Px(42) * g;
            float level = sign;
            for (int i = 0; i < shown; ++i)
            {
                SetText(m_Levels[i], ProblemList.LevelName(m_Problems[i].Level));
                level = Math.Max(level, UiText.Width(m_Levels[i]));
            }
            float show = UiText.Width(m_ShowLabels[0]) + KestrelChrome.Px(36), showHeight = UiText.Line(m_ShowLabels[0]) + KestrelChrome.Px(16);
            float textX = pad + level + KestrelChrome.Px(13);
            float room = width - textX - pad - 8;
            // The Show button stands beside the text while that leaves it a readable width, else under it.
            bool under = room - show - gap < 150 * Math.Min(g, 1.6f);
            float textWidth = under ? room : room - show - gap;
            float y = 0;
            m_Visibility.SetShown(m_Empty?.Entity, count == 0);
            if (count == 0)
            {
                float height = UiText.Wrap(m_Empty, width - 2 * pad);
                m_Visibility.Place(m_Empty?.Entity, new Vector2(pad, 0), new Vector2(width - 2 * pad, height));
                y = height;
            }
            for (int i = 0; i < Rows; ++i)
            {
                bool on = i < shown;
                foreach (Entity part in new[] { m_Signs[i], m_Levels[i]?.Entity, m_Whats[i]?.Entity, m_Whys[i]?.Entity })
                    m_Visibility.SetShown(part, on);
                m_Visibility.SetShown(m_Rules[i], on && i > 0);
                m_Visibility.SetShown(m_Shows[i], on && m_Problems[i].HasPlace);
                if (!on)
                    continue;
                ResortProblem problem = m_Problems[i];
                if (i > 0)
                {
                    m_Visibility.Place(m_Rules[i], new Vector2(pad, y + gap), new Vector2(width - 2 * pad, 1));
                    y += 2 * gap;
                }
                SetText(m_Numbers[i], (i + 1).ToString());
                SetText(m_Whats[i], problem.What);
                SetText(m_Whys[i], problem.Advice.Length > 0 ? $"{problem.Why}\n{problem.Advice}" : problem.Why);
                PaintSign(i, problem.Level);
                float what = UiText.Wrap(m_Whats[i], textWidth), why = UiText.Wrap(m_Whys[i], textWidth);
                float levelLine = UiText.Line(m_Levels[i]);
                float height = Math.Max(what + why + (under && problem.HasPlace ? showHeight + gap : 0), sign + levelLine);
                m_Visibility.Place(m_Signs[i], new Vector2(pad + (level - sign) * 0.5f, y), new Vector2(sign, sign));
                bool triangle = HasTriangle(KestrelStyle.Form, problem.Level);
                m_Visibility.Place(m_Numbers[i]?.Entity, Vector2.Zero, new Vector2(sign, triangle ? sign * 0.94f : sign));
                if (m_Numbers[i] != null)
                    m_Numbers[i].Alignment = triangle ? 7 : 4;
                m_Visibility.Place(m_Levels[i]?.Entity, new Vector2(pad, y + sign), new Vector2(level, levelLine));
                m_Visibility.Place(m_Whats[i]?.Entity, new Vector2(textX, y), new Vector2(textWidth, what));
                m_Visibility.Place(m_Whys[i]?.Entity, new Vector2(textX, y + what), new Vector2(textWidth, why));
                m_Visibility.Place(m_Shows[i], new Vector2(under ? textX : width - pad - 8 - show, under ? y + what + why + gap * 0.6f : y + Math.Max(0, (what + why - showHeight) * 0.5f)),
                                   new Vector2(show, showHeight));
                m_Visibility.Place(m_ShowLabels[i]?.Entity, Vector2.Zero, new Vector2(show, showHeight));
                y += height;
            }
            float upper = HudLayout.TopAtRight(width);
            m_Frame.FitAtRight(head, y, KestrelChrome.Px(24), upper);
            m_Frame.MoveTo(-HudLayout.Margin - (KestrelChrome.HasForm ? KestrelChrome.Px(14) : 0), upper);
        }

        // Whether the row's number stands on a triangle: only a theme with a form cuts its parts.
        internal static bool HasTriangle(KestrelForm form, ProblemLevel level) =>
            form != KestrelForm.Instrument && level == ProblemLevel.Serious && KestrelForms.Shape(form, UiPart.Alarm).Outline == UIOutline.Triangle;

        // Three levels, three shapes: a triangle, a diamond and a disc, each with its word below.
        private void PaintSign(int row, ProblemLevel level)
        {
            var panel = m_Signs[row]?.GetComponent<UIPanelComponent>();
            BadgeTone tone = ProblemList.ToneOf(level);
            if (KestrelChrome.HasForm)
            {
                UiPart part = level == ProblemLevel.Serious ? UiPart.Alarm : level == ProblemLevel.Warning ? UiPart.Trial : UiPart.Disc;
                if (KestrelChrome.IsNotebook)
                    part = UiPart.Alarm; // a pencil ring for each, thickest and red for the serious ones
                PartPaint paint = KestrelChrome.Paint(part, ProblemList.PaintOf(level));
                KestrelChrome.Dress(panel, part, paint);
                if (panel != null && level == ProblemLevel.Serious)
                    panel.BorderWidth = KestrelChrome.Px(KestrelChrome.IsNotebook ? 4.5f : 3);
                if (m_Numbers[row] != null)
                    m_Numbers[row].Color = paint.Ink;
                return;
            }
            KestrelChrome.Pill(panel, KestrelStyle.Tone(tone), Vector4.Zero);
            KestrelStyle.BadgeGlyphColor(m_Numbers[row], tone);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
