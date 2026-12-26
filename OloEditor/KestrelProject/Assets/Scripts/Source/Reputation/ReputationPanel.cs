using System;
using System.Collections.Generic;
using OloEngine;
using Kestrel.UI;

namespace Kestrel
{
    /// <summary>
    /// The rating panel (#1860), opened by the RATING readout in the top bar: the stars, the six
    /// reputations they summarise beside today's, and what costs the most. A driver with a place on
    /// the mountain is a button that shows it there. It adds nothing up and commands nothing.
    /// In a world without reputation the readout is no button and the panel cannot open.
    /// </summary>
    internal sealed class ReputationPanel
    {
        public const int CategoryRows = 6, DriverRows = 4;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly KestrelReputation m_View;
        private readonly Func<MapOverlay> m_ActiveMap;
        private readonly Action<MapOverlay> m_ShowMap;
        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly PanelFrame m_Frame;
        private readonly UIImageComponent m_CloseIcon;
        private readonly Entity m_OpenButton, m_Panel, m_CloseEntity;
        private readonly ButtonClick m_Open, m_Close;
        private readonly UITextComponent m_CloseLabel, m_Title, m_Score, m_Trend, m_Headline, m_ScoresCaption, m_TodayCaption, m_DriversCaption, m_Praise;
        private readonly UIProgressBarComponent m_Bar;
        private readonly UITextComponent[] m_Names = new UITextComponent[CategoryRows], m_Scores = new UITextComponent[CategoryRows],
                                           m_Today = new UITextComponent[CategoryRows];
        private readonly UIProgressBarComponent[] m_Bars = new UIProgressBarComponent[CategoryRows];
        private readonly Entity[] m_DriverEntities = new Entity[DriverRows];
        private readonly ButtonClick[] m_DriverClicks = new ButtonClick[DriverRows];
        private readonly UITextComponent[] m_DriverTexts = new UITextComponent[DriverRows], m_DriverNotes = new UITextComponent[DriverRows],
                                           m_DriverCosts = new UITextComponent[DriverRows], m_DriverMaps = new UITextComponent[DriverRows];
        // What each row shows, and what it showed when its button went down: midnight can reorder them.
        private readonly MapOverlay[] m_Shown = new MapOverlay[DriverRows], m_Held = new MapOverlay[DriverRows];
        private (ulong Version, MapOverlay Map, int Style, int Layout, float Growth)? m_Presented;

        public bool IsOpen { get; private set; }
        public PanelFrame Frame => m_Frame;

        /// <summary>The widgets are found by their scene names (KestrelStart.olo).</summary>
        public ReputationPanel(Func<string, Entity> find, KestrelReputation view, Func<MapOverlay> activeMap, Action<MapOverlay> showMap)
        {
            m_View = view ?? throw new ArgumentNullException(nameof(view));
            m_ActiveMap = activeMap ?? throw new ArgumentNullException(nameof(activeMap));
            m_ShowMap = showMap ?? throw new ArgumentNullException(nameof(showMap));
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_OpenButton = find("Reputation Button");
            m_Open = new ButtonClick(m_OpenButton);
            m_Frame = new PanelFrame(find, m_Visibility, "Reputation Panel");
            m_Panel = m_Frame.Panel;
            m_CloseEntity = find("Reputation Close");
            m_Close = new ButtonClick(m_CloseEntity);
            m_CloseLabel = Text("Reputation Close Label");
            m_CloseIcon = find("Reputation Close Icon")?.GetComponent<UIImageComponent>();
            m_Title = Text("Reputation Title");
            m_Score = Text("Reputation Score");
            m_Bar = find("Reputation Bar")?.GetComponent<UIProgressBarComponent>();
            m_Trend = Text("Reputation Trend");
            m_Headline = Text("Reputation Headline");
            m_ScoresCaption = Text("Reputation Scores Caption");
            m_TodayCaption = Text("Reputation Today Caption");
            m_DriversCaption = Text("Reputation Drivers Caption");
            m_Praise = Text("Reputation Praise");
            for (int i = 0; i < CategoryRows; ++i)
            {
                m_Names[i] = Text($"Reputation Name {i}");
                m_Bars[i] = find($"Reputation Bar {i}")?.GetComponent<UIProgressBarComponent>();
                m_Scores[i] = Text($"Reputation Score {i}");
                m_Today[i] = Text($"Reputation Today {i}");
                SetText(m_Names[i], ReputationText.Category((ReputationCategory)i));
            }
            for (int i = 0; i < DriverRows; ++i)
            {
                m_DriverEntities[i] = find($"Reputation Driver {i}");
                m_DriverClicks[i] = new ButtonClick(m_DriverEntities[i]);
                m_DriverTexts[i] = Text($"Reputation Driver Text {i}");
                m_DriverNotes[i] = Text($"Reputation Driver Note {i}");
                m_DriverCosts[i] = Text($"Reputation Driver Cost {i}");
                m_DriverMaps[i] = Text($"Reputation Driver Map {i}");
            }
            SetText(m_Title, "Resort rating");
            SetText(m_CloseLabel, "x");
            SetText(m_ScoresCaption, "REPUTATION");
            SetText(m_TodayCaption, "TODAY");
            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
            m_Visibility.SetShown(m_OpenButton, false);
        }

        public bool IsBound => m_Panel != null && m_Open.IsBound;

        public void ApplyStyle()
        {
            m_Frame.ApplyStyle(UiPart.Title);
            StyleOpenButton();
            KestrelChrome.IconButton(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_CloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.Body(m_CloseLabel, muted: true);
            KestrelChrome.PlateTitle(m_Title);
            KestrelChrome.PlateSmall(m_Trend);
            KestrelChrome.Title(m_Score);
            KestrelChrome.Small(m_Headline);
            KestrelChrome.Caps(m_ScoresCaption, accent: true);
            KestrelChrome.Caps(m_TodayCaption, accent: true);
            KestrelChrome.Caps(m_DriversCaption, accent: true);
            KestrelChrome.Small(m_Praise, muted: false);
            for (int i = 0; i < CategoryRows; ++i)
            {
                KestrelChrome.Body(m_Names[i]);
                KestrelChrome.Value(m_Scores[i]);
                KestrelChrome.Small(m_Today[i]);
            }
            for (int i = 0; i < DriverRows; ++i)
            {
                KestrelChrome.Body(m_DriverTexts[i]);
                KestrelChrome.Small(m_DriverNotes[i]);
                KestrelChrome.Value(m_DriverCosts[i]);
                KestrelChrome.Small(m_DriverMaps[i], muted: false);
            }
            m_Presented = null;
        }

        // Under the RATING readout: outlined at rest so it reads as something to press.
        private void StyleOpenButton()
        {
            var button = m_OpenButton?.GetComponent<UIButtonComponent>();
            // A form fills what is chosen, and the readout's own inks do not read on that.
            KestrelChrome.Toggle(button, null, IsOpen && !KestrelChrome.HasForm, pill: true);
        }

        /// <summary>Puts the button under the readout the top bar has just laid out.</summary>
        public void FollowReadout(Vector2 position, Vector2 size, bool shown)
        {
            if (m_OpenButton == null)
                return;
            m_Visibility.Place(m_OpenButton, position, size);
            m_Visibility.SetShown(m_OpenButton, shown && m_View.Available);
        }

        public void Close() => SetOpen(false);

        /// <summary>Opens the panel as its button does (for visual evidence stages).</summary>
        internal void Open() => SetOpen(m_View.Available);

        private void SetOpen(bool open)
        {
            if (IsOpen == open)
                return;
            IsOpen = open;
            m_Presented = null;
            if (open)
                m_Frame.Rewind();
            m_Visibility.SetShown(m_Panel, open);
            StyleOpenButton();
        }

        /// <summary>True when the pointer is over the open panel. Its button lies in the top bar.</summary>
        public bool Contains(Vector2 cursor, Vector2 viewport) => IsOpen && CanvasRect.Contains(m_Panel, cursor, viewport, s_Reference);

        /// <summary>Once per frame, after the view was refreshed. True on the frame the panel opened.</summary>
        public bool Update()
        {
            bool opened = false;
            if (m_Open.Poll() && m_View.Available)
            {
                SetOpen(!IsOpen);
                opened = IsOpen;
            }
            // A load can bring in a world without reputation under an open panel.
            if (m_Close.Poll() || !m_View.Available)
                Close();
            m_Frame.Update();
            MapOverlay? asked = null;
            for (int i = 0; i < DriverRows; ++i)
            {
                bool held = m_DriverClicks[i].IsPressed;
                bool clicked = m_DriverClicks[i].Poll();
                if (!held && m_DriverClicks[i].IsPressed)
                    m_Held[i] = m_Shown[i];
                if (clicked && IsOpen && m_Held[i] != MapOverlay.None)
                    asked = m_Held[i];
            }
            if (asked is MapOverlay map)
                m_ShowMap(m_ActiveMap() == map ? MapOverlay.None : map);
            if (IsOpen)
                Present();
            return opened;
        }

        private static BadgeTone ToneOf(float stars) => stars >= 4 ? BadgeTone.Good : stars >= 3 ? BadgeTone.Caution : BadgeTone.Alert;

        // Five blocks, one a star; the last fills in part. The number beside it says the same.
        private static void Fill(UIProgressBarComponent bar, float? stars)
        {
            if (bar == null)
                return;
            KestrelChrome.Progress(bar, stars is float known ? ToneOf(known) : BadgeTone.Neutral, (stars ?? 0) / 5);
            bar.Segments = 5;
        }

        private void Present()
        {
            var state = (m_View.Version, m_ActiveMap(), KestrelStyle.Version, HudLayout.Revision, UiText.Growth);
            if (m_Presented is { } last && last.Equals(state))
                return;
            m_Presented = state;
            SetText(m_Score, m_View.Rated ? ReputationText.Stars(m_View.Stars) + " / 5 stars" : "Not yet");
            Fill(m_Bar, m_View.Rated ? m_View.Stars : (float?)null);
            SetText(m_Trend, m_View.Rated ? ReputationText.Trend(m_View.Change, m_View.ChangeDays) : "");
            SetText(m_Headline, ReputationText.Headline(m_View.Rated, m_View.GuestsRated, m_View.GuestsNeeded, m_View.GuestsToday));
            for (int i = 0; i < CategoryRows; ++i)
            {
                CategoryReputation? row = i < m_View.Categories.Length ? m_View.Categories[i] : (CategoryReputation?)null;
                float? stars = row?.Stars, today = row?.Today;
                Fill(m_Bars[i], stars);
                SetText(m_Scores[i], stars is float s ? ReputationText.Stars(s) : "-");
                SetText(m_Today[i], today is float t ? ReputationText.Stars(t) : "-");
            }
            List<CauseReputation> drivers = ReputationText.Drivers(m_View.Causes, m_View.Rated);
            SetText(m_DriversCaption, drivers.Count == 0 ? "NOTHING COSTS STARS" : m_View.Rated ? "WHAT COSTS THE MOST STARS" : "TROUBLE TODAY");
            for (int i = 0; i < DriverRows; ++i)
            {
                bool shown = i < drivers.Count;
                m_Visibility.SetShown(m_DriverEntities[i], shown);
                m_Shown[i] = MapOverlay.None;
                if (!shown)
                    continue;
                CauseReputation driver = drivers[i];
                (string _, string remedy, MapOverlay map) = ReputationText.Cause(driver.Cause);
                m_Shown[i] = map;
                var button = m_DriverEntities[i]?.GetComponent<UIButtonComponent>();
                if (button != null)
                    button.Interactable = map != MapOverlay.None;
                bool active = map != MapOverlay.None && m_ActiveMap() == map;
                KestrelChrome.Toggle(button, null, active);
                Vector4 ink = active ? KestrelStyle.ActiveText : KestrelStyle.Text;
                foreach (UITextComponent text in new[] { m_DriverTexts[i], m_DriverCosts[i], m_DriverMaps[i] })
                    if (text != null)
                        text.Color = ink;
                if (m_DriverNotes[i] != null)
                    m_DriverNotes[i].Color = active ? ink : KestrelStyle.TextMuted;
                SetText(m_DriverTexts[i], ReputationText.Line(driver, today: !m_View.Rated));
                SetText(m_DriverNotes[i], remedy);
                SetText(m_DriverCosts[i], m_View.Rated ? ReputationText.Cost(driver.StarsLost) : "");
                SetText(m_DriverMaps[i], map == MapOverlay.None ? "" : active ? "On map" : "Show");
            }
            SetText(m_Praise, m_View.Rated ? ReputationText.Praise(m_View.Categories) : "");
            Layout(drivers.Count);
        }

        // The title and its trend stay; the stars, the six reputations and what costs the most scroll when
        // the words need more room than there is.
        private void Layout(int drivers)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, width = HudLayout.Grow(470, 0.5f), pad = PanelFrame.Pad, inner = width - 2 * pad, gap = KestrelChrome.Px(9);
            Vector2 close = form ? KestrelChrome.CloseSize : new Vector2(24, 22);
            float head = m_Frame.Head(width, null, m_Title, m_Trend, m_CloseEntity, close, "star");
            m_Visibility.SetShown(m_CloseIcon?.Entity, form);
            m_Visibility.SetShown(m_CloseLabel?.Entity, !form);
            KestrelChrome.FitIcon(m_CloseIcon, close, g);
            m_Visibility.Place(m_CloseLabel?.Entity, Vector2.Zero, close * g);

            // The stars beside their number.
            float score = UiText.Width(m_Score) + 2, tall = UiText.Line(m_Score, 24), stars = 12 * g, y = 0;
            m_Visibility.Place(m_Score?.Entity, new Vector2(pad, y), new Vector2(score, tall));
            m_Visibility.Place(m_Bar?.Entity, new Vector2(pad + score + gap, y + (tall - stars) * 0.5f), new Vector2(Math.Max(0, inner - score - gap), stars));
            y += tall + 2;
            float words = UiText.Wrap(m_Headline, inner, 16);
            m_Visibility.Place(m_Headline?.Entity, new Vector2(pad, y), new Vector2(inner, words));
            y += words + gap;

            // A name, its bar, its stars and today's, in columns as wide as their longest word.
            float name = 0, value = UiText.Width(m_TodayCaption), row = 22, bar = 8 * g;
            for (int i = 0; i < CategoryRows; ++i)
            {
                name = Math.Max(name, UiText.Width(m_Names[i]) + 2);
                value = Math.Max(value, Math.Max(UiText.Width(m_Scores[i]), UiText.Width(m_Today[i])));
                row = Math.Max(row, Math.Max(UiText.Line(m_Names[i]), UiText.Line(m_Scores[i])));
            }
            value += 4;
            float caps = UiText.Line(m_ScoresCaption, 14), figures = pad + inner - 2 * value - gap, room = figures - gap - (pad + name + gap);
            m_Visibility.Place(m_ScoresCaption?.Entity, new Vector2(pad, y), new Vector2(inner - value - gap, caps));
            m_Visibility.Place(m_TodayCaption?.Entity, new Vector2(pad + inner - value, y), new Vector2(value, caps));
            y += caps + 2;
            for (int i = 0; i < CategoryRows; ++i)
            {
                m_Visibility.Place(m_Names[i]?.Entity, new Vector2(pad, y), new Vector2(name, row));
                m_Visibility.SetShown(m_Bars[i]?.Entity, room >= 24);
                m_Visibility.Place(m_Bars[i]?.Entity, new Vector2(pad + name + gap, y + (row - bar) * 0.5f), new Vector2(Math.Max(0, room), bar));
                m_Visibility.Place(m_Scores[i]?.Entity, new Vector2(figures, y), new Vector2(value, row));
                m_Visibility.Place(m_Today[i]?.Entity, new Vector2(pad + inner - value, y), new Vector2(value, row));
                y += row;
            }
            y += gap;

            float line = UiText.Wrap(m_DriversCaption, inner, 14);
            m_Visibility.Place(m_DriversCaption?.Entity, new Vector2(pad, y), new Vector2(inner, line));
            y += line + 4;
            // Its cost and its map keep to the right, what it is and what helps wrap in the room before them.
            float cost = 0, map = 0;
            for (int i = 0; i < drivers && i < DriverRows; ++i)
            {
                cost = Math.Max(cost, UiText.Width(m_DriverCosts[i]) + 2);
                map = Math.Max(map, UiText.Width(m_DriverMaps[i]) + 2);
            }
            float side = 8, text = inner - 2 * side - (cost > 2 ? cost + gap : 0) - (map > 2 ? map + gap : 0);
            for (int i = 0; i < drivers && i < DriverRows; ++i)
            {
                float what = UiText.Wrap(m_DriverTexts[i], text, 17), helps = UiText.Wrap(m_DriverNotes[i], text, 16), height = what + helps + 4;
                m_Visibility.Place(m_DriverEntities[i], new Vector2(pad, y), new Vector2(inner, height));
                m_Visibility.Place(m_DriverTexts[i]?.Entity, new Vector2(side, 2), new Vector2(text, what));
                m_Visibility.Place(m_DriverNotes[i]?.Entity, new Vector2(side, 2 + what), new Vector2(text, helps));
                m_Visibility.Place(m_DriverMaps[i]?.Entity, new Vector2(inner - side - map, 0), new Vector2(map, height));
                m_Visibility.Place(m_DriverCosts[i]?.Entity, new Vector2(inner - side - (map > 2 ? map + gap : 0) - cost, 0), new Vector2(cost, height));
                y += height + 4;
            }
            float praise = string.IsNullOrEmpty(m_Praise?.Text) ? 0 : UiText.Wrap(m_Praise, inner, 16);
            m_Visibility.SetShown(m_Praise?.Entity, praise > 0);
            if (praise > 0)
            {
                m_Visibility.Place(m_Praise?.Entity, new Vector2(pad, y + 2), new Vector2(inner, praise));
                y += praise + 2;
            }

            float top = form ? HudLayout.LeftTop : Math.Max(48, HudLayout.LeftTop - 4);
            float left = form ? HudLayout.RailRight + KestrelChrome.Px(24)
                              : Math.Max(HudLayout.RailRight + KestrelStyle.PanelGap, Math.Min(372, HudLayout.Canvas.X - HudLayout.Margin - width));
            m_Frame.Fit(head, y, form ? KestrelChrome.Px(24) : pad, HudLayout.RoomBelow(top));
            m_Frame.MoveTo(left, top);
        }

        private void SetText(UITextComponent text, string value)
        {
            if (text == null)
                return;
            ulong key = text.Entity.ID;
            if (m_LastText.TryGetValue(key, out string last) && last == value)
                return;
            m_LastText[key] = value;
            text.Text = value;
        }
    }
}
