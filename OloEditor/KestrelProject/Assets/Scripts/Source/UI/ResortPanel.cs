using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>
    /// The resort's own panel (#2207), opened by the Resort button beside Research: how satisfied today's
    /// guests are, what they complained about, the meals sold, how the lifts run, how many guests to expect
    /// (#2293), and the ski patrol (#1857) and ski school (#1859) of a resort that has them. States, so none
    /// of it is in the feed. Reads the views, commands nothing.
    /// </summary>
    internal sealed class ResortPanel
    {
        private const int Rows = 7;
        private const float PanelWidth = 292.0f;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly PanelFrame m_Frame;
        private readonly Entity m_OpenButton, m_CloseEntity;
        private readonly UIImageComponent m_CloseIcon;
        private readonly UITextComponent m_Title, m_Subtitle, m_CloseLabel;
        private readonly ButtonClick m_Open, m_Close, m_Season;
        private readonly Entity m_SeasonEntity;
        private readonly UITextComponent m_SeasonLabel;
        private bool m_SeasonClicked;
        private readonly Entity[] m_Rules = new Entity[Rows];
        private readonly UITextComponent[] m_Names = new UITextComponent[Rows], m_Texts = new UITextComponent[Rows];
        private readonly Func<List<(string Name, string Text)>> m_Read;
        private long m_Revision = -1;
        private int m_Layout, m_Style = -1;
        private float m_Growth;

        public bool IsOpen { get; private set; }
        public PanelFrame Frame => m_Frame;

        public ResortPanel(Func<string, Entity> find, Func<List<(string Name, string Text)>> read)
        {
            m_Read = read;
            m_OpenButton = find("Resort Button");
            m_Open = new ButtonClick(m_OpenButton);
            m_Frame = new PanelFrame(find, m_Visibility, "Resort Panel");
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_Title = Text("Resort Title");
            m_Subtitle = Text("Resort Subtitle");
            m_CloseEntity = find("Resort Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseLabel = Text("Resort Close Label");
            m_CloseIcon = find("Resort Close Icon")?.GetComponent<UIImageComponent>();
            for (int i = 0; i < Rows; ++i)
            {
                m_Rules[i] = find($"Resort Rule {i}");
                m_Names[i] = Text($"Resort Name {i}");
                m_Texts[i] = Text($"Resort Text {i}");
            }
            m_SeasonEntity = find("Resort Season");
            m_Season = new ButtonClick(m_SeasonEntity);
            m_SeasonLabel = Text("Resort Season Label");
            SetText(m_SeasonLabel, "How the last season went");
            SetText(Text("Resort Button Label"), "Resort");
            SetText(m_Title, "Resort");
            SetText(m_Subtitle, "How today is going");
            SetText(m_CloseLabel, "x");
            ApplyStyle();
            m_Visibility.SetShown(m_Frame.Panel, false);
        }

        /// <summary>The rows, from the views.</summary>
        internal static List<(string Name, string Text)> Read(IResortStateView view, GuestDay day, string expected = null, string patrol = null, string lessons = null)
        {
            string none = view.Guests == null ? "Unavailable" : "No guests yet today";
            var rows = new List<(string, string)>
            {
                ("Satisfaction", day != null ? $"{day.SatisfactionPercent} %, the average of today's guests" : none),
                ("Complaints today", day?.ComplaintLine() ?? none),
                ("Meals today", day?.MealLine() ?? none),
                ("Lifts", view.Lifts == null ? "Unavailable" : HudFormat.LiftOperations(view.Lifts)),
                ("Guests to expect", expected ?? "Unavailable")
            };
            if (patrol != null)
                rows.Add(("Ski patrol", patrol));
            if (lessons != null)
                rows.Add(("Ski school", lessons));
            return rows;
        }

        public void SetOpen(bool open)
        {
            if (open && !IsOpen)
                m_Frame.Rewind();
            IsOpen = open;
            m_Visibility.SetShown(m_Frame.Panel, open);
            m_Revision = -1;
        }

        public void Close() => SetOpen(false);

        public bool Contains(Vector2 cursor, Vector2 viewport) =>
            CanvasRect.Contains(m_OpenButton, cursor, viewport, s_Reference) || (IsOpen && CanvasRect.Contains(m_Frame.Panel, cursor, viewport, s_Reference));

        /// <summary>Once per frame, with the view's revision. True on the frame the panel opened, so the HUD
        /// can close its others.</summary>
        public bool Update(long revision)
        {
            bool opened = false;
            if (m_Open.Poll())
            {
                SetOpen(!IsOpen);
                opened = IsOpen;
            }
            if (m_Close.Poll())
                Close();
            m_SeasonClicked = m_Season.Poll() && IsOpen;
            m_Frame.Update();
            if (IsOpen && (revision != m_Revision || m_Style != KestrelStyle.Version || m_Layout != HudLayout.Revision || Math.Abs(m_Growth - UiText.Growth) > 0.001f))
            {
                m_Revision = revision;
                Present();
            }
            return opened;
        }

        /// <summary>Whether the player asks for the page of the last season (#2179), once.</summary>
        public bool TakeSeasonClick()
        {
            bool clicked = m_SeasonClicked;
            m_SeasonClicked = false;
            return clicked;
        }

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            KestrelChrome.IconButton(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Subtitle);
            KestrelChrome.Body(m_CloseLabel, muted: true);
            KestrelChrome.Part(m_SeasonEntity?.GetComponent<UIButtonComponent>(), m_SeasonLabel, UiPart.Button, false);
            if (m_SeasonLabel != null)
                m_SeasonLabel.FontSize = KestrelChrome.BodyType;
            for (int i = 0; i < Rows; ++i)
            {
                KestrelChrome.Rule(m_Rules[i]?.GetComponent<UIPanelComponent>(), subtle: true);
                KestrelChrome.Strong(m_Names[i]);
                KestrelChrome.Body(m_Texts[i]);
            }
            m_Revision = -1;
        }

        // Title, then a row per matter: its name over what there is to say, a rule between two.
        private void Present()
        {
            m_Style = KestrelStyle.Version;
            m_Layout = HudLayout.Revision;
            m_Growth = UiText.Growth;
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, width = HudLayout.Grow(form ? 330 : PanelWidth, 0.5f), pad = form ? PanelFrame.Pad : KestrelStyle.PanelPadding;
            Vector2 close = form ? KestrelChrome.CloseSize : new Vector2(24, 22);
            float head = m_Frame.Head(width, null, m_Title, m_Subtitle, m_CloseEntity, close, "resort");
            m_Visibility.SetShown(m_CloseIcon?.Entity, form);
            m_Visibility.SetShown(m_CloseLabel?.Entity, !form);
            KestrelChrome.FitIcon(m_CloseIcon, close, g);
            m_Visibility.Place(m_CloseLabel?.Entity, Vector2.Zero, close * g);

            List<(string Name, string Text)> rows = m_Read();
            float inner = width - 2 * pad, gap = KestrelChrome.Px(9), y = 0;
            for (int i = 0; i < Rows; ++i)
            {
                bool shown = i < rows.Count;
                m_Visibility.SetShown(m_Rules[i], shown && i > 0);
                m_Visibility.SetShown(m_Names[i]?.Entity, shown);
                m_Visibility.SetShown(m_Texts[i]?.Entity, shown);
                if (!shown)
                    continue;
                if (i > 0)
                {
                    m_Visibility.Place(m_Rules[i], new Vector2(pad, y + gap), new Vector2(inner, 1));
                    y += 2 * gap;
                }
                SetText(m_Names[i], rows[i].Name);
                SetText(m_Texts[i], rows[i].Text);
                float name = UiText.Wrap(m_Names[i], inner, 14), text = UiText.Wrap(m_Texts[i], inner, 14);
                m_Visibility.Place(m_Names[i]?.Entity, new Vector2(pad, y), new Vector2(inner, name));
                m_Visibility.Place(m_Texts[i]?.Entity, new Vector2(pad, y + name), new Vector2(inner, text));
                y += name + text;
            }
            float left = Math.Min(544, HudLayout.Canvas.X - HudLayout.Margin - width), top = form ? HudLayout.LeftTop : Math.Max(46, HudLayout.LeftTop - 6);
            if (form)
                left = HudLayout.RailRight + KestrelChrome.Px(24);
            // Once a season is over its page can be opened again.
            bool season = GameState.GetRowCount(SeasonReport.View) == 1;
            float act = season ? Math.Max(24, UiText.Line(m_SeasonLabel) + (form ? KestrelChrome.Px(17) : 9)) : 0, foot = form ? KestrelChrome.Px(24) : pad;
            m_Visibility.SetShown(m_SeasonEntity, season);
            float at = m_Frame.Fit(head, y, season ? act + gap + foot : foot, HudLayout.RoomBelow(top));
            m_Visibility.Place(m_SeasonEntity, new Vector2(pad, at + gap), new Vector2(inner, act));
            m_Visibility.Place(m_SeasonLabel?.Entity, Vector2.Zero, new Vector2(inner, act));
            m_Frame.MoveTo(left, top);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
