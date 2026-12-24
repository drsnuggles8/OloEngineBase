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
        private readonly PanelFrame m_Frame; // for where the panel stands; the panel lays itself out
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
        private (ulong Version, MapOverlay Map)? m_Presented;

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
            SetText(m_CloseLabel, "Close");
            SetText(m_ScoresCaption, "REPUTATION");
            SetText(m_TodayCaption, "TODAY");
            ApplyStyle();
            m_Visibility.SetShown(m_Panel, false);
            m_Visibility.SetShown(m_OpenButton, false);
        }

        public bool IsBound => m_Panel != null && m_Open.IsBound;

        public void ApplyStyle()
        {
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            StyleOpenButton();
            KestrelChrome.Control(m_CloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_CloseLabel, muted: false);
            KestrelChrome.Title(m_Title);
            KestrelChrome.Title(m_Score);
            KestrelChrome.Small(m_Trend, muted: false);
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
            KestrelChrome.Toggle(button, null, IsOpen, pill: true);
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
            var state = (m_View.Version, m_ActiveMap());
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
