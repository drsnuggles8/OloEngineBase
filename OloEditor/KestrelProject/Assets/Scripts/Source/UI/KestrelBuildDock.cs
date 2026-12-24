using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The tool and overlay dock on the left edge, the build menu it opens and the
    // overlay legend (#1754). "Quiet edges" (owner, 2026-12-10): one small dock holds
    // the tools and the overlays together, and detail opens in panels on demand.
    // Widgets are authored in KestrelStart.olo under the Kestrel HUD canvas.
    //
    // The menu lists content definitions with their costs and greys out what the
    // funds cannot pay, saying why. Choosing a row selects a build tool; the build
    // mode submits the placement command and shows the module's outcome. Overlays
    // are presentation: toggling one asks the module to draw it, and changes no
    // simulation state. This script never writes simulation state.
    public sealed class KestrelBuildDock : Entity
    {
        private const int MenuRows = 6;
        private const string SignsRow = "kestrel.signs"; // a tool, not a content ID
        private const int LegendRows = 7;
        // Characters per line of the legend's notes: the text widget does not wrap.
        private const int NoteColumns = 62;
        // The notes area holds this many lines; longer notes page, with the More button.
        internal const int NoteLines = 11;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly MapOverlayControl m_Overlays = new MapOverlayControl();
        private readonly ButtonClick[] m_TabClicks = new ButtonClick[(int)BuildMenuTab.Count];
        private readonly ButtonClick[] m_RowClicks = new ButtonClick[MenuRows];
        private readonly Entity[] m_Rows = new Entity[MenuRows];
        private readonly UIButtonComponent[] m_RowButtons = new UIButtonComponent[MenuRows];
        private readonly UITextComponent[] m_RowName = new UITextComponent[MenuRows];
        private readonly UITextComponent[] m_RowDetail = new UITextComponent[MenuRows];
        private readonly UITextComponent[] m_RowReason = new UITextComponent[MenuRows];
        private readonly UITextComponent[] m_RowGlyph = new UITextComponent[MenuRows];
        private readonly UIButtonComponent[] m_TabButtons = new UIButtonComponent[(int)BuildMenuTab.Count];
        private readonly UITextComponent[] m_TabLabels = new UITextComponent[(int)BuildMenuTab.Count];
        private readonly Entity[] m_LegendRows = new Entity[LegendRows];
        private readonly UIPanelComponent[] m_LegendSwatch = new UIPanelComponent[LegendRows];
        private readonly UIImageComponent[] m_LegendPattern = new UIImageComponent[LegendRows];
        private readonly UITextComponent[] m_LegendLabel = new UITextComponent[LegendRows];
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        // The mockup build panel (#2071): icon tiles, a SELECTED pill and the price split from its rates.
        private readonly UIPanelComponent[] m_RowTile = new UIPanelComponent[MenuRows];
        private readonly UIImageComponent[] m_RowIcon = new UIImageComponent[MenuRows];
        private readonly Entity[] m_RowBadge = new Entity[MenuRows];
        private readonly UITextComponent[] m_RowBadgeLabel = new UITextComponent[MenuRows];
        private readonly UITextComponent[] m_RowExtra = new UITextComponent[MenuRows];
        private readonly Entity[] m_RowMarks = new Entity[2];
        private PanelFrame m_MenuFrame, m_LegendFrame;
        private Entity m_MenuCloseEntity;
        private UIImageComponent m_MenuCloseIcon;
        private int m_LaidLayout;
        private float m_LaidGrowth;
        private ButtonClick m_MenuCloseClick;
        private UITextComponent m_MenuEyebrow, m_MenuHeading, m_Section, m_SectionNote;

        private ButtonClick m_BuildClick, m_SlopeClick, m_RunsClick, m_NotesMoreClick;
        private ButtonClick m_DepthClick, m_QualityClick, m_GuestsClick;
        private Entity m_NotesMore;
        private UITextComponent m_NotesMoreLabel;
        private List<string> m_NoteLines = new List<string>();
        private int m_NotePage;
        private int m_StyledVersion = -1;
        private Entity m_Menu, m_Legend;
        private UITextComponent m_MenuTitle, m_MenuFooter, m_LegendTitle, m_LegendNotes;
        private StrategyBuildMode m_BuildMode;
        private NativeResort m_Resort;
        private LiftOffer[] m_Lifts = Array.Empty<LiftOffer>();
        private readonly ResearchAvailability m_Research = new ResearchAvailability();
        private string m_LiftProblem;
        private ulong m_LiftRevision = ulong.MaxValue;
        private Entity m_MapTools;
        private BuildMenuTab m_Tab = BuildMenuTab.Lifts;
        private bool m_MenuOpen;
        private BuildMenuRow[] m_Shown = Array.Empty<BuildMenuRow>();
        private int m_PresentedLegend = -1;
        // What the open menu was last built from; it is rebuilt only when one of these changes.
        private (BuildMenuTab Tab, int Page, ulong Catalog, int Selected, int Offered, long? Money, long Built, ulong Lifts, ulong Availability,
                 string Message, int Refusals) m_PresentedMenu;

        // Everything the open menu's rows are built from.
        private (BuildMenuTab, int, ulong, int, int, long?, long, ulong, ulong, string, int) MenuState()
        {
            BuildToolCatalog catalog = m_BuildMode?.Catalog;
            // The selected tool: a building's index, or a lift type's after every building's.
            int lift = m_BuildMode?.Lifts.SelectedIndex ?? -1;
            int selected = m_BuildMode?.DrawingTrail == true ? -2 : m_BuildMode?.DrawingRun != null ? -3 : catalog?.Selected >= 0 ? catalog.Selected : lift >= 0 ? 10_000 + lift : -1;
            return (m_Tab, m_Page, catalog?.Revision ?? 0, selected, catalog?.Buildings.Length ?? 0, m_Resort.Money,
                    m_BuildMode?.Construction.Version ?? 0, GameContent.Revision, m_BuildMode?.Availability.Revision ?? 0,
                    m_BuildMode?.LastCommandMessage, m_BuildMode?.RefusalsVersion ?? 0);
        }
        private int m_Page;
        private bool m_MenuPresented;
        private const float LookUpSeconds = 1.0f;
        private float m_SinceLookUp = LookUpSeconds;

        /// <summary>The rows the open tab shows, for checks and tools.</summary>
        public IReadOnlyList<BuildMenuRow> Rows => m_Shown;
        public bool IsMenuOpen => m_MenuOpen;
        public MapOverlay ActiveOverlay => m_Overlays.Active;

        private void OnCreate()
        {
            m_Resort = new NativeResort();
            m_MapTools = FindEntityByName("Map Tools");
            // The rail (HudRail) places and paints these buttons; the clicks are this script's.
            Button("Dock Build", out m_BuildClick);
            Button("Dock Slope", out m_SlopeClick);
            Button("Dock Runs", out m_RunsClick);
            Button("Dock Depth", out m_DepthClick);
            Button("Dock Quality", out m_QualityClick);
            Button("Dock Guests", out m_GuestsClick);
            foreach (string key in new[] { "Build", "Slope", "Runs", "Depth", "Quality", "Guests" })
                SetText(Text($"Dock {key} Label"), key);

            m_Menu = FindEntityByName("Build Menu");
            m_MenuFrame = new PanelFrame(FindEntityByName, m_Visibility, "Build Menu");
            m_LegendFrame = new PanelFrame(FindEntityByName, m_Visibility, "Overlay Legend");
            for (int i = 0; i < m_RowMarks.Length; ++i)
                m_RowMarks[i] = FindEntityByName($"Build Row Mark {i}");
            m_MenuTitle = Text("Build Menu Title");
            m_MenuEyebrow = Text("Build Menu Eyebrow");
            m_MenuHeading = Text("Build Menu Heading");
            m_Section = Text("Build Section");
            m_SectionNote = Text("Build Section Note");
            Button("Build Menu Close", out m_MenuCloseClick);
            m_MenuCloseEntity = FindEntityByName("Build Menu Close");
            m_MenuCloseIcon = FindEntityByName("Build Menu Close Icon")?.GetComponent<UIImageComponent>();
            SetText(m_MenuEyebrow, "CONSTRUCTION");
            SetText(m_MenuHeading, "Build");
            SetText(Text("Build Dock Title"), "TOOLS");
            SetText(Text("Map Tools Title"), "OVERLAYS");
            m_MenuFooter = Text("Build Menu Footer");
            for (int i = 0; i < m_TabClicks.Length; ++i)
            {
                m_TabButtons[i] = Button($"Build Tab {i}", out m_TabClicks[i]);
                m_TabLabels[i] = Text($"Build Tab Label {i}");
                KestrelStyle.ActionLabel(m_TabLabels[i]);
                SetText(m_TabLabels[i], BuildMenuModel.TabName((BuildMenuTab)i));
            }
            for (int i = 0; i < MenuRows; ++i)
            {
                m_Rows[i] = FindEntityByName($"Build Row {i}");
                m_RowButtons[i] = Button($"Build Row {i}", out m_RowClicks[i]);
                m_RowName[i] = Text($"Build Row Name {i}");
                m_RowDetail[i] = Text($"Build Row Detail {i}");
                m_RowReason[i] = Text($"Build Row Reason {i}");
                m_RowGlyph[i] = Text($"Build Row Glyph {i}");
                m_RowTile[i] = FindEntityByName($"Build Row Tile {i}")?.GetComponent<UIPanelComponent>();
                m_RowIcon[i] = FindEntityByName($"Build Row Icon {i}")?.GetComponent<UIImageComponent>();
                m_RowBadge[i] = FindEntityByName($"Build Row Badge {i}");
                m_RowBadgeLabel[i] = Text($"Build Row Badge Label {i}");
                m_RowExtra[i] = Text($"Build Row Extra {i}");
                // The icon tile replaces the text glyph where the scene has one.
                if (m_RowIcon[i] != null)
                    m_Visibility.SetShown(m_RowGlyph[i]?.Entity, false);
            }

            m_Legend = FindEntityByName("Overlay Legend");
            m_LegendTitle = Text("Overlay Title");
            m_LegendNotes = Text("Overlay Notes");
            m_NotesMore = FindEntityByName("Overlay Notes More");
            Button("Overlay Notes More", out m_NotesMoreClick);
            m_NotesMoreLabel = Text("Overlay Notes More Label");
            for (int i = 0; i < LegendRows; ++i)
            {
                m_LegendRows[i] = FindEntityByName($"Legend Row {i}");
                m_LegendSwatch[i] = FindEntityByName($"Legend Swatch {i}")?.GetComponent<UIPanelComponent>();
                m_LegendPattern[i] = FindEntityByName($"Legend Pattern {i}")?.GetComponent<UIImageComponent>();
                m_LegendLabel[i] = Text($"Legend Label {i}");
            }

            ApplyStyle();
            m_Visibility.SetShown(m_Menu, false);
            m_Visibility.SetShown(m_Legend, false);
        }

        private void OnUpdate(float dt)
        {
            // Retried while missing (its script may start after this one), but at most
            // once a second: a scene without one must not pay a name search every frame.
            m_SinceLookUp += dt;
            m_MenuFrame.Update();
            m_LegendFrame.Update();
            if (m_BuildMode == null && m_SinceLookUp >= LookUpSeconds)
            {
                m_SinceLookUp = 0;
                m_BuildMode = FindEntityByName("Strategy Camera")?.As<StrategyBuildMode>();
            }
            m_Resort.Refresh();

            if (m_BuildClick.Poll())
                SetMenuOpen(!m_MenuOpen);
            if (m_MenuCloseClick.Poll() && m_MenuOpen)
                SetMenuOpen(false);
            if (m_SlopeClick.Poll())
                m_Overlays.Toggle(MapOverlay.Slope);
            if (m_RunsClick.Poll())
                m_Overlays.Toggle(MapOverlay.RunDifficulty);
            if (m_DepthClick.Poll())
                m_Overlays.Toggle(MapOverlay.SnowDepth);
            if (m_QualityClick.Poll())
                m_Overlays.Toggle(MapOverlay.SnowQuality);
            if (m_GuestsClick.Poll())
                m_Overlays.Toggle(MapOverlay.Guests);
            for (int i = 0; i < m_TabClicks.Length; ++i)
            {
                if (m_TabClicks[i].Poll())
                    SelectTab((BuildMenuTab)i);
            }
            for (int i = 0; i < MenuRows; ++i)
            {
                int row = m_Page * MenuRows + i;
                if (!m_RowClicks[i].Poll() || row >= m_Shown.Length || !m_Shown[row].Enabled)
                    continue;
                if (m_Tab == BuildMenuTab.Built && ulong.TryParse(m_Shown[row].Id, out ulong id) && m_BuildMode?.SelectBuiltRoute(id) == true)
                    SetMenuOpen(false);
                else if (m_Tab == BuildMenuTab.Pistes)
                {
                    if (row == 0)
                        m_BuildMode?.SelectTrail();
                    else if (m_Shown[row].Id == SignsRow)
                        m_BuildMode?.SelectSigns();
                    else
                        m_BuildMode?.SelectRun(m_Shown[row].Id);
                    SetMenuOpen(false);
                }
                else if (m_Tab == BuildMenuTab.Buildings)
                {
                    m_BuildMode?.SelectBuilding(m_Shown[row].Id);
                    SetMenuOpen(false);
                }
                else if (m_Tab == BuildMenuTab.Lifts && m_BuildMode?.SelectLift(m_Shown[row].Id) == true)
                    SetMenuOpen(false);
            }
            m_Overlays.SelectRating(m_BuildMode?.TrailRating ?? 0);
            m_Overlays.Update(dt);
            if (m_NotesMoreClick.Poll())
            {
                m_NotePage = (m_NotePage + 1) % Math.Max(1, PagesFor(m_NoteLines.Count, m_NoteRoom));
                PresentNotes();
            }

            if (m_StyledVersion != KestrelStyle.Version)
            {
                ApplyStyle();
                m_MenuPresented = false;
                // Same overlay, new look: keep the notes page the player is on.
                if (m_PresentedLegend == m_Overlays.Version)
                    PresentLegend(keepPage: true);
            }
            // The player's text size, or what stands above and beside the panels, moves them.
            float growth = UiText.Growth;
            if (m_LaidLayout != HudLayout.Revision || Math.Abs(growth - m_LaidGrowth) > 0.001f)
            {
                m_LaidLayout = HudLayout.Revision;
                m_LaidGrowth = growth;
                m_MenuPresented = false;
                if (m_PresentedLegend == m_Overlays.Version)
                    PresentLegend(keepPage: true);
            }
            if (m_MenuOpen)
            {
                if (!m_MenuPresented || !MenuState().Equals(m_PresentedMenu))
                {
                    PresentMenu();
                    // After PresentMenu, which may wrap the page.
                    m_PresentedMenu = MenuState();
                    m_MenuPresented = true;
                }
            }
            if (m_Overlays.Version != m_PresentedLegend)
            {
                m_PresentedLegend = m_Overlays.Version;
                // The same overlay with newer numbers: keep the notes page the player is on.
                PresentLegend(keepPage: m_Overlays.Active != MapOverlay.None && m_Overlays.Active == m_LegendOverlay);
                m_LegendOverlay = m_Overlays.Active;
            }
        }

        /// <summary>True when the pointer is over the dock or an open panel, so a click there
        /// neither places a building nor selects a lift.</summary>
        public bool IsPointerOver(Vector2 cursor, Vector2 viewport)
        {
            return CanvasRect.Contains(this, cursor, viewport, s_Reference) ||
                   (m_MapTools != null && CanvasRect.Contains(m_MapTools, cursor, viewport, s_Reference)) ||
                   (m_MenuOpen && CanvasRect.Contains(m_Menu, cursor, viewport, s_Reference)) ||
                   (IsLegendShown && m_LegendFits && CanvasRect.Contains(m_Legend, cursor, viewport, s_Reference));
        }

        /// <summary>Where the menu ends at its least height: it cannot give way to the feed beyond that.</summary>
        internal float MenuLeastBottom { get; private set; }

        /// <summary>Where the panel above the legend ends, in canvas units, or 0 without one. The
        /// legend's notes take the room that is left; the More button turns their pages. Where less than its
        /// least height is left, or its place is <paramref name="covered"/> by a panel, the legend waits
        /// until the panel closes; the rail still marks the overlay that is on.</summary>
        internal void LeaveRoomBelow(float panelBottom, bool covered)
        {
            if (Math.Abs(panelBottom - m_PanelBottom) < 0.5f && covered == m_LegendCovered)
                return;
            m_PanelBottom = panelBottom;
            m_LegendCovered = covered;
            if (IsLegendShown)
                PresentLegend(keepPage: true);
        }

        internal PanelFrame MenuFrame => m_MenuFrame;
        internal PanelFrame LegendFrame => m_LegendFrame;

        private float m_PanelBottom;
        private bool m_LegendCovered, m_LegendFits = true;
        private int m_NoteRoom = NoteLines;
        private MapOverlay m_LegendOverlay = MapOverlay.None;

        /// <summary>Whether the wheel turns the open menu or the legend rather than the camera.</summary>
        internal bool TakesWheel(Vector2 cursor, Vector2 viewport) =>
            m_MenuFrame.TakesWheel(cursor, viewport) || m_LegendFrame.TakesWheel(cursor, viewport);

        /// <summary>Open or close the build menu (the Build button).</summary>
        public void SetMenuOpen(bool open)
        {
            if (open && !m_MenuOpen)
                m_MenuFrame.Rewind();
            m_MenuOpen = open;
            m_MenuPresented = false;
            m_Visibility.SetShown(m_Menu, open);
        }

        /// <summary>Show one of the dock's map overlays, or hide the current map.</summary>
        public void SetOverlay(MapOverlay overlay) => m_Overlays.Set(overlay);

        /// <summary>Show a tab. Pressing the open tab again turns to its next page of rows.</summary>
        public void SelectTab(BuildMenuTab tab)
        {
            m_Page = tab == m_Tab ? m_Page + 1 : 0;
            m_Tab = tab;
            m_MenuPresented = false;
            m_MenuFrame.Rewind();
        }

        private BuildMenuRow[] CurrentRows()
        {
            switch (m_Tab)
            {
                case BuildMenuTab.Buildings:
                    if (!(m_BuildMode?.Catalog is BuildToolCatalog catalog))
                        return Array.Empty<BuildMenuRow>();
                    return BuildMenuModel.Buildings(catalog, m_Resort.Money);
                case BuildMenuTab.Pistes:
                {
                    var rows = new List<BuildMenuRow>
                    {
                        new BuildMenuRow("kestrel.work.trail", "Draw a piste", "T", m_BuildMode != null,
                            m_BuildMode?.DrawingTrail == true, "Click the top station, then down the mountain, then the bottom station.")
                    };
                    foreach (string kind in RunTool.Kinds())
                        rows.Add(new BuildMenuRow(kind, "Draw a " + GameContent.GetString(kind, "Name").ToLowerInvariant(), rows.Count == 1 ? "B" : "",
                            m_BuildMode != null, m_BuildMode?.DrawingRun == kind, "Click where it starts, then each curve down the hill, then the finish."));
                    rows.Add(new BuildMenuRow(SignsRow, "Move or remove signs", "", m_BuildMode != null,
                        m_BuildMode?.MovingSigns == true, "The game puts up every sign by itself."));
                    return rows.ToArray();
                }
                case BuildMenuTab.Lifts:
                    if (m_LiftRevision != GameContent.Revision)
                    {
                        m_LiftRevision = GameContent.Revision;
                        m_Lifts = LiftCatalog.Load(out m_LiftProblem);
                    }
                    // Research decides here too, even before the build mode is found.
                    return BuildMenuModel.Lifts(m_Lifts, m_BuildMode?.Availability ?? m_Research, m_Resort.Money, m_BuildMode?.Lifts.Selected?.Id);
                case BuildMenuTab.Built:
                    return m_BuildMode != null ? BuildMenuModel.Built(m_BuildMode.Construction.Records(), m_Resort, m_BuildMode.Refusals)
                                               : Array.Empty<BuildMenuRow>();
                default:
                    return Array.Empty<BuildMenuRow>();
            }
        }

        private void PresentMenu()
        {
            m_Shown = CurrentRows();
            for (int i = 0; i < m_TabButtons.Length; ++i)
            {
                KestrelChrome.Quiet(m_TabButtons[i], m_TabLabels[i], (int)m_Tab == i);
                if (m_TabLabels[i] != null)
                {
                    m_TabLabels[i].FontSize = KestrelChrome.SmallType + 0.5f;
                    if ((int)m_Tab != i && !KestrelChrome.HasForm)
                        m_TabLabels[i].Color = KestrelStyle.TextMuted;
                }
            }
            SetText(m_Section, KestrelChrome.HasForm ? BuildMenuModel.TabName(m_Tab) : BuildMenuModel.TabName(m_Tab).ToUpperInvariant());

            string empty = m_Tab switch
            {
                BuildMenuTab.Buildings => m_BuildMode?.Catalog?.Problem,
                BuildMenuTab.Lifts => m_LiftProblem ?? (m_Lifts.Length == 0 ? "The content defines no lift types" : null),
                BuildMenuTab.Built => "Nothing built yet",
                _ => null
            };
            SetText(m_MenuTitle, m_Shown.Length == 0 && empty != null ? empty
                                 : m_Tab == BuildMenuTab.Built ? "What you have built"
                                 : $"{HudFormat.Money(m_Resort.Money)}   ·   click to choose, then click the map");

            int pages = Math.Max(1, (m_Shown.Length + MenuRows - 1) / MenuRows);
            m_Page %= pages;
            SetText(m_SectionNote, pages > 1 ? $"page {m_Page + 1} of {pages}" : m_Shown.Length == 1 ? "1 entry" : $"{m_Shown.Length} entries");
            for (int i = 0; i < MenuRows; ++i)
            {
                int index = m_Page * MenuRows + i;
                bool shown = index < m_Shown.Length;
                m_Visibility.SetShown(m_Rows[i], shown);
                if (!shown)
                    continue;
                BuildMenuRow row = m_Shown[index];
                bool route = m_Tab == BuildMenuTab.Built && ulong.TryParse(row.Id, out ulong id) &&
                             m_BuildMode?.Construction.HasActions(id) == true;
                bool interactable = row.Enabled && (m_Tab != BuildMenuTab.Built || route);
                bool activeHighlight = row.Selected && interactable;
                bool disabledRow = !row.Enabled && m_Tab != BuildMenuTab.Built;
                if (m_RowButtons[i] != null)
                {
                    m_RowButtons[i].Interactable = interactable;
                    StyleToggle(m_RowButtons[i], m_RowName[i], activeHighlight);
                }
                SetText(m_RowGlyph[i], row.Glyph);
                SetText(m_RowName[i], row.Name);
                SetText(m_RowDetail[i], row.Detail);
                SetText(m_RowReason[i], row.Reason ?? "");
                if (m_RowName[i] != null && !activeHighlight)
                {
                    if (disabledRow)
                        KestrelStyle.DisabledLabel(m_RowName[i]);
                    else
                        KestrelStyle.Label(m_RowName[i]);
                }
                if (m_RowDetail[i] != null)
                {
                    if (activeHighlight)
                    {
                        m_RowDetail[i].Color = KestrelChrome.ChosenRowInk;
                        m_RowDetail[i].SetFont(KestrelStyle.NumericFont);
                    }
                    else if (disabledRow)
                    {
                        KestrelStyle.DisabledLabel(m_RowDetail[i]);
                    }
                    else
                    {
                        KestrelStyle.NumericLabel(m_RowDetail[i]);
                    }
                }
                if (m_RowReason[i] != null)
                {
                    if (activeHighlight)
                    {
                        m_RowReason[i].Color = KestrelChrome.ChosenRowInk;
                        m_RowReason[i].SetFont(KestrelStyle.BodyFont);
                    }
                    else
                    {
                        KestrelStyle.Label(m_RowReason[i], muted: true);
                    }
                }
                if (m_RowGlyph[i] != null)
                    m_RowGlyph[i].Color = activeHighlight ? KestrelChrome.ChosenRowInk
                        : m_Tab == BuildMenuTab.Built ? KestrelStyle.Tone(row.Tone) : KestrelStyle.TextMuted;
                PresentRowCard(i, row, interactable, activeHighlight, disabledRow);
            }
            string more = pages > 1 ? $"Page {m_Page + 1} of {pages}: press the tab again for more   ·   " : "";
            SetText(m_MenuFooter, more + (m_BuildMode?.LastCommandMessage ?? ""));
            LayMenu(Math.Min(MenuRows, Math.Max(0, m_Shown.Length - m_Page * MenuRows)));
        }

        // The menu: title, tabs and section stay; the rows scroll; the footer says what happened. A row's
        // price stands on the right of its name, or under it where both do not fit.
        private void LayMenu(int rows)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, width = HudLayout.Grow(form ? 330 : 248, 0.42f), pad = form ? PanelFrame.Pad : 10, inner = width - 2 * pad;
            float y = m_MenuFrame.Head(width, m_MenuEyebrow, m_MenuHeading, m_MenuTitle, m_MenuCloseEntity, form ? KestrelChrome.CloseSize : new Vector2(16, 16), "building");
            KestrelChrome.FitIcon(m_MenuCloseIcon, form ? KestrelChrome.CloseSize : new Vector2(16, 16), g);
            Entity rule = FindEntityByName("Build Menu Rule"), strip = FindEntityByName("Build Tab Strip");
            m_Visibility.SetShown(strip, !form);
            if (!form)
            {
                m_Visibility.Place(rule, new Vector2(0, y), new Vector2(width, 1));
                y += 6;
            }
            y += LayTabs(form, pad, y, inner, strip, rule);

            float caps = Math.Max(10, Math.Max(UiText.Line(m_Section), UiText.Line(m_SectionNote)));
            float note = UiText.Width(m_SectionNote);
            m_Visibility.Place(m_Section?.Entity, new Vector2(pad, y), new Vector2(inner - note - 4, caps));
            m_Visibility.Place(m_SectionNote?.Entity, new Vector2(pad + inner - note, y), new Vector2(note, caps));
            y += caps + 4;

            float at = 0, gap = form ? KestrelChrome.Px(9) : 4, left = form ? pad : 8, row = form ? inner : width - 16;
            foreach (Entity mark in m_RowMarks)
                m_Visibility.SetShown(mark, false);
            for (int i = 0; i < rows; ++i)
                at += LayRow(i, m_Shown[m_Page * MenuRows + i], left, at, row, g, form) + gap;
            if (rows == 0)
                at = form ? KestrelChrome.Px(20) : 37;

            float footer = UiText.Wrap(m_MenuFooter, inner, 18), foot = 5 + footer + (form ? KestrelChrome.Px(20) : 4);
            MenuLeastBottom = HudLayout.LeftTop + PanelFrame.LeastHeight(y, at, foot);
            float end = m_MenuFrame.Fit(y, at, foot, HudLayout.RoomBelow(HudLayout.LeftTop));
            Entity footerRule = FindEntityByName("Build Menu Footer Rule");
            m_Visibility.SetShown(footerRule, !form);
            m_Visibility.Place(footerRule, new Vector2(0, end), new Vector2(width, 1));
            m_Visibility.Place(m_MenuFooter?.Entity, new Vector2(form ? KestrelChrome.Px(34) : pad, end + 4), new Vector2(form ? inner - KestrelChrome.Px(28) : inner, footer));
            m_MenuFrame.MoveTo(HudLayout.RailRight + (form ? KestrelChrome.Px(24) : KestrelStyle.PanelGap), HudLayout.LeftTop);
        }

        // Four tabs in a row, in two rows where their names need it. Returns the height they take.
        private float LayTabs(bool form, float pad, float y, float inner, Entity strip, Entity rule)
        {
            int count = m_TabButtons.Length;
            float need = 0, line = 0;
            for (int i = 0; i < count; ++i)
            {
                need = Math.Max(need, UiText.Width(m_TabLabels[i]) + (form ? KestrelChrome.Px(22) : 6));
                line = Math.Max(line, UiText.Line(m_TabLabels[i]));
            }
            int columns = need * count <= inner ? count : need * 2 <= inner ? 2 : 1;
            float space = form ? KestrelChrome.Px(5) : 0, tab = (inner - space * (columns - 1)) / columns, height = Math.Max(18, line + (form ? KestrelChrome.Px(14) : 5));
            int lines = (count + columns - 1) / columns;
            for (int i = 0; i < count; ++i)
            {
                m_Visibility.Place(m_TabButtons[i]?.Entity, new Vector2(pad + i % columns * (tab + space), y + (form ? 0 : 2) + i / columns * (height + space)), new Vector2(tab, height));
                m_Visibility.Place(m_TabLabels[i]?.Entity, Vector2.Zero, new Vector2(tab, height));
            }
            float total = lines * (height + space) - space;
            if (form)
            {
                // The tabs stand on the rule, and the open one is part of it.
                m_Visibility.Place(rule, new Vector2(pad, y + total - 1), new Vector2(inner, KestrelChrome.RuleHeight));
                return total + KestrelChrome.RuleHeight + KestrelChrome.Px(8);
            }
            m_Visibility.Place(strip, new Vector2(8, y), new Vector2(inner + 4, total + 4));
            return total + 8;
        }

        private float LayRow(int i, BuildMenuRow row, float x, float y, float width, float g, bool form)
        {
            float tile = (form ? KestrelChrome.Px(46) : 23) * g, tileX = form ? KestrelChrome.Px(12) : 5, textX = tileX + tile + (form ? KestrelChrome.Px(11) : 7);
            float tip = form ? KestrelChrome.Px(34) : 6, room = width - textX - tip;
            bool extra = !string.IsNullOrEmpty(m_RowExtra[i]?.Text), reason = !string.IsNullOrEmpty(m_RowReason[i]?.Text);
            float name = UiText.Width(m_RowName[i]), price = UiText.Width(m_RowDetail[i]), rates = extra ? UiText.Width(m_RowExtra[i]) : 0;
            bool badge = row.Selected && m_RowBadge[i] != null;
            float mark = badge ? UiText.Width(m_RowBadgeLabel[i]) + 10 * Math.Min(g, 1.5f) : 0, right = Math.Max(price, rates);
            bool beside = name + (badge ? mark + 5 : 0) + 8 + right <= room;
            float textWidth = beside ? room - right - 8 : room;
            float nameHeight = UiText.Wrap(m_RowName[i], badge && beside ? name : textWidth, 14);
            float reasonHeight = reason ? UiText.Wrap(m_RowReason[i], textWidth, 12) : 0;
            float priceLine = UiText.Line(m_RowDetail[i], 14), ratesLine = extra ? UiText.Line(m_RowExtra[i], 11) : 0;
            float padY = form ? KestrelChrome.Px(9) : 3, text = nameHeight + reasonHeight;
            if (!beside)
                text += (badge ? UiText.Line(m_RowBadgeLabel[i]) + 2 : 0) + priceLine + ratesLine;
            float height = Math.Max(33, Math.Max(tile + (form ? KestrelChrome.Px(10) : 10), Math.Max(text, beside ? priceLine + ratesLine : 0) + 2 * padY));

            m_Visibility.Place(m_Rows[i], new Vector2(x, y), new Vector2(width, height));
            m_Visibility.Place(m_RowTile[i]?.Entity, new Vector2(tileX, (height - tile) * 0.5f), new Vector2(tile, tile));
            float icon = tile * (form ? 0.62f : 0.56f);
            m_Visibility.Place(m_RowIcon[i]?.Entity, new Vector2(tileX + (tile - icon) * 0.5f, (height - icon) * 0.5f), new Vector2(icon, icon));
            m_Visibility.Place(m_RowGlyph[i]?.Entity, new Vector2(tileX, (height - tile) * 0.5f), new Vector2(tile, tile));
            float top = (height - (beside ? Math.Max(text, 0) : text)) * 0.5f;
            m_Visibility.Place(m_RowName[i]?.Entity, new Vector2(textX, top), new Vector2(badge && beside ? name : textWidth, nameHeight));
            float below = top + nameHeight;
            if (badge)
            {
                float pill = UiText.Line(m_RowBadgeLabel[i]) + 1;
                m_Visibility.Place(m_RowBadge[i], beside ? new Vector2(textX + name + 5, top + (nameHeight - pill) * 0.5f) : new Vector2(textX, below), new Vector2(mark, pill));
                m_Visibility.Place(m_RowBadgeLabel[i]?.Entity, Vector2.Zero, new Vector2(mark, pill));
                if (!beside)
                    below += pill + 2;
            }
            m_Visibility.Place(m_RowReason[i]?.Entity, new Vector2(textX, below), new Vector2(textWidth, reasonHeight));
            below += reasonHeight;
            float priceTop = beside ? (height - priceLine - ratesLine) * 0.5f : below;
            m_Visibility.Place(m_RowDetail[i]?.Entity, new Vector2(beside ? width - tip - right : textX, priceTop), new Vector2(beside ? right : room, priceLine));
            m_Visibility.Place(m_RowExtra[i]?.Entity, new Vector2(beside ? width - tip - right : textX, priceTop + priceLine), new Vector2(beside ? right : room, ratesLine));
            foreach (var label in new[] { m_RowDetail[i], m_RowExtra[i] })
                if (label != null)
                    label.Alignment = beside ? 5 : 3;

            // In Enamel signs the chosen row carries the path's red and white mark, as the chosen tool does.
            if (KestrelStyle.Form == KestrelForm.Signs && row.Selected && m_RowButtons[i]?.Interactable == true)
                for (int m = 0; m < m_RowMarks.Length; ++m)
                {
                    Vector4 color = m == 0 ? KestrelStyle.StateClosed : KestrelStyle.TextOnState;
                    KestrelChrome.Dress(m_RowMarks[m]?.GetComponent<UIPanelComponent>(), UiPart.Row,
                                        new PartPaint(color, color, color, m == 0 ? KestrelStyle.StateClosedBorder : color, Vector4.Zero, color));
                    m_Visibility.SetShown(m_RowMarks[m], true);
                    m_Visibility.Place(m_RowMarks[m], new Vector2(x, y), new Vector2(width + KestrelChrome.Px(m == 0 ? 14 : 7), height));
                }
            return height;
        }

        // The disc a row's icon stands on. In Enamel signs it stays plain on the chosen row; elsewhere it lights up.
        private static UiPaint RowTile(bool active, bool disabled) =>
            disabled ? UiPaint.Off : active && KestrelStyle.Form != KestrelForm.Signs ? UiPaint.Main : UiPaint.Plain;

        // A row is a card: an icon tile, the name with a SELECTED pill, the price on the right with its
        // rates under it, and the reason (what it needs) in the alert ink when it cannot be built.
        private void PresentRowCard(int i, BuildMenuRow row, bool interactable, bool active, bool disabled)
        {
            UIButtonComponent button = m_RowButtons[i];
            bool form = KestrelChrome.HasForm;
            PartPaint paint = form ? KestrelChrome.Paint(UiPart.Row, active ? UiPaint.Main : disabled ? UiPaint.Off : UiPaint.Plain) : default;
            if (form)
            {
                KestrelChrome.Dress(button, UiPart.Row, paint);
                // A placed thing with nothing to do is still a row to read, not a refusal.
                if (button != null && !button.Interactable && !disabled)
                {
                    button.DisabledColor = paint.Fill;
                    button.BorderColor = paint.Rim;
                }
            }
            else if (button != null)
            {
                KestrelChrome.Toggle(button, null, active);
                if (!active)
                    button.NormalColor = KestrelStyle.SurfaceInset;
                button.DisabledColor = KestrelStyle.SurfaceInset;
                button.DisabledDashed = disabled;
            }
            if (KestrelChrome.IsNotebook)
                KestrelChrome.Clear(m_RowTile[i]); // drawn straight onto the page
            else if (form)
                KestrelChrome.Dress(m_RowTile[i], UiPart.Disc, RowTile(active, disabled));
            else if (m_RowTile[i] != null)
                KestrelChrome.Inset(m_RowTile[i], active ? KestrelStyle.Accent : KestrelStyle.SurfaceRaised, KestrelStyle.BorderSubtle);
            KestrelChrome.Icon(m_RowIcon[i], RowIcon(row), KestrelChrome.IsNotebook ? disabled ? KestrelStyle.TextDisabled : KestrelStyle.TextMuted
                                                          : form ? KestrelChrome.Paint(UiPart.Disc, RowTile(active, disabled)).Ink
                                                          : active ? KestrelStyle.ContrastInkOn(KestrelStyle.Accent)
                                                          : disabled ? KestrelStyle.TextDisabled : KestrelStyle.TextMuted);

            string detail = row.Detail ?? "";
            // Split the price from its rates only where the scene has a label for the rates.
            int split = m_RowExtra[i] != null ? detail.IndexOf(" + ", StringComparison.Ordinal) : -1;
            string price = split > 0 ? detail.Substring(0, split) : detail;
            string extra = split > 0 ? detail.Substring(split + 1).Replace(" + ", "  ·  +") : "";
            SetText(m_RowDetail[i], price);
            SetText(m_RowExtra[i], extra);
            if (m_RowDetail[i] != null)
            {
                m_RowDetail[i].Alignment = 5;
                m_RowDetail[i].FontSize = KestrelChrome.BodyType;
            }
            if (m_RowExtra[i] != null)
            {
                KestrelChrome.Small(m_RowExtra[i]);
                m_RowExtra[i].FontSize = KestrelChrome.MicroType;
                m_RowExtra[i].Alignment = 5;
                if (active)
                    m_RowExtra[i].Color = KestrelChrome.ChosenRowInk;
            }
            if (m_RowName[i] != null)
            {
                m_RowName[i].FontSize = KestrelChrome.BodyType;
                if (!active && !disabled)
                    KestrelStyle.Heading(m_RowName[i], applySize: false);
            }
            // An unaffordable row says so with its dashed border and the reason in the alert ink;
            // its name and price stay readable on the row's actual fill.
            if (disabled)
            {
                Vector4 ink = DisabledRowInk;
                if (m_RowName[i] != null)
                    m_RowName[i].Color = ink;
                if (m_RowDetail[i] != null)
                    m_RowDetail[i].Color = ink;
                if (m_RowExtra[i] != null)
                    m_RowExtra[i].Color = ink;
            }
            if (m_RowReason[i] != null)
            {
                m_RowReason[i].FontSize = KestrelChrome.SmallType;
                if (disabled && !string.IsNullOrEmpty(row.Reason))
                    m_RowReason[i].Color = KestrelStyle.ToneText(BadgeTone.Alert);
            }
            if (form && active)
                foreach (var label in new[] { m_RowName[i], m_RowDetail[i], m_RowExtra[i], m_RowReason[i] })
                    if (label != null)
                        label.Color = paint.Ink;

            bool badge = row.Selected && m_RowBadge[i] != null;
            m_Visibility.SetShown(m_RowBadge[i], badge);
            if (badge)
            {
                KestrelChrome.Pill(m_RowBadge[i].GetComponent<UIPanelComponent>(), form ? KestrelStyle.StateTest : KestrelStyle.Accent, Vector4.Zero);
                SetText(m_RowBadgeLabel[i], form ? "Selected" : "SELECTED");
                if (m_RowBadgeLabel[i] != null)
                {
                    KestrelStyle.Heading(m_RowBadgeLabel[i], applySize: false);
                    m_RowBadgeLabel[i].FontSize = form ? KestrelChrome.MicroType : KestrelChrome.Px(9);
                    m_RowBadgeLabel[i].Kerning = form ? 0 : 0.05f;
                    m_RowBadgeLabel[i].Color = KestrelStyle.ContrastInkOn(form ? KestrelStyle.StateTest : KestrelStyle.Accent);
                }
            }
        }

        /// <summary>The ink for an unaffordable row's name and price: the disabled ink where it keeps
        /// 4.5:1 on the row's inset fill, else the theme's muted or full text.</summary>
        internal static Vector4 DisabledRowInk => KestrelChrome.InkOver(KestrelStyle.TextDisabled, KestrelStyle.SurfaceInset);

        private string RowIcon(BuildMenuRow row)
        {
            switch (m_Tab)
            {
                case BuildMenuTab.Lifts:
                    return KestrelChrome.HasForm ? LiftIcon(row.Name) : "lift";
                case BuildMenuTab.Pistes:
                    return "piste";
                case BuildMenuTab.Buildings:
                    return "building";
                default:
                    if (ulong.TryParse(row.Id, out ulong id) && m_BuildMode != null)
                        return m_BuildMode.Construction.IsLift(id) ? "lift" : m_BuildMode.Construction.IsRouteAsset(id) ? "piste" : "building";
                    return "building";
            }
        }

        /// <summary>A lift type's own icon, from the words of its name in the content.</summary>
        internal static string LiftIcon(string name)
        {
            bool Says(string word) => (name ?? "").IndexOf(word, StringComparison.OrdinalIgnoreCase) >= 0;
            return Says("chair") ? "chair" : Says("bar") ? "tbar" : Says("rope") || Says("tow") ? "rope" : "lift";
        }

        // The legend shows the active overlay, or why the one asked for cannot show.
        private bool IsLegendShown => m_Overlays.Active != MapOverlay.None || m_Overlays.Problem != null;
        internal Vector2 LegendInset { get; private set; }

        private void PresentLegend(bool keepPage = false)
        {
            bool shown = IsLegendShown;
            m_Visibility.SetShown(m_Legend, shown && m_LegendFits);
            if (!shown)
            {
                HudLayout.Set(legendLeast: 0);
                LegendInset = Vector2.Zero;
                return;
            }
            OverlayDescription description = m_Overlays.Description;
            SetText(m_LegendTitle, m_Overlays.Problem != null ? "Overlay unavailable" : description.Title);
            for (int i = 0; i < LegendRows; ++i)
            {
                bool row = i < description.Legend.Length;
                m_Visibility.SetShown(m_LegendRows[i], row);
                if (!row)
                    continue;
                OverlayLegendEntry entry = description.Legend[i];
                KestrelChrome.Inset(m_LegendSwatch[i], entry.Color, KestrelStyle.BorderSubtle);
                KestrelChrome.Icon(m_LegendPattern[i], entry.Icon, entry.Icon.Length > 0 ? entry.MarkColor : Vector4.Zero);
                SetText(m_LegendLabel[i], $"{entry.Label}   ({entry.Pattern})");
            }
            var notes = new List<string>();
            if (m_Overlays.Problem != null)
                notes.Add(m_Overlays.Problem);
            if (description.Legend.Length > LegendRows)
                notes.Add($"{description.Legend.Length - LegendRows} more classes not shown");
            notes.AddRange(description.Notes);
            var lines = new List<string>();
            LayLegendRows(Math.Min(LegendRows, description.Legend.Length));
            foreach (string note in notes)
                lines.AddRange(OverlayDescription.Wrap(note, m_NoteColumns));
            // A new description starts at its first page; every run's reasons stay reachable.
            m_NoteLines = lines;
            int rows = Math.Min(LegendRows, description.Legend.Length);
            m_NoteRoom = NoteRoom(m_LegendHead + m_LegendRowsHeight, m_PanelBottom, HudLayout.Canvas.Y, NoteLineHeight);
            m_NotePage = keepPage ? Math.Min(m_NotePage, PagesFor(lines.Count, m_NoteRoom) - 1) : 0;
            PresentNotes();
            FitLegend(Math.Min(m_NoteRoom, lines.Count));
        }

        private int m_NoteColumns = NoteColumns;
        private float m_LegendHead = 30, m_LegendRowsHeight = 7 * 18 + 6;

        private float NoteLineHeight => m_LegendNotes == null ? KestrelChrome.SmallType * 1.25f
                                                              : KestrelChrome.RenderedFontSize(m_LegendNotes.FontSize) * 1.36f + m_LegendNotes.LineSpacing;

        /// <summary>The note lines that fit between a panel ending at <paramref name="panelBottom"/>
        /// and the bottom of the canvas under a legend whose title and rows take <paramref name="above"/>:
        /// 1 to NoteLines.</summary>
        internal static int NoteRoom(float above, float panelBottom, float canvasHeight, float lineHeight)
        {
            float top = panelBottom > 0 ? panelBottom + KestrelStyle.PanelGap : HudLayout.AuthoredTop;
            float room = canvasHeight - HudLayout.Margin - top - above - 10;
            return Math.Max(1, Math.Min(NoteLines, (int)(room / lineHeight)));
        }

        // The title and the classes: a swatch in its colour and pattern, then the class in words. Also how
        // many characters of the notes fit a line at the player's text size.
        private void LayLegendRows(int rows)
        {
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, pad = form ? PanelFrame.Pad : 10, width = HudLayout.Grow(form ? 340 : 300, 0.5f), inner = width - 2 * pad;
            float more = UiText.Width(m_NotesMoreLabel) + 16;
            more = Math.Max(56, more);
            float head;
            if (form)
            {
                head = m_LegendFrame.Head(width, null, m_LegendTitle, null, null, Vector2.Zero, reserve: more + KestrelChrome.Px(8));
            }
            else
            {
                m_LegendFrame.Head(width, null, m_LegendTitle, null, null, Vector2.Zero);
                float title = UiText.Wrap(m_LegendTitle, inner - more - 4, 14);
                m_Visibility.Place(m_LegendTitle?.Entity, new Vector2(pad, 8), new Vector2(inner - more - 4, title));
                head = 8 + title + 8;
            }
            float button = Math.Max(16, UiText.Line(m_NotesMoreLabel) + 4);
            m_Visibility.Place(m_NotesMore, new Vector2(width - pad - more, form ? Math.Max(2, (head - KestrelChrome.Px(18) - button) * 0.5f) : 7), new Vector2(more, button));
            m_Visibility.Place(m_NotesMoreLabel?.Entity, Vector2.Zero, new Vector2(more, button));
            float swatch = 16 * g, tall = swatch, y = 0; // square, so the pattern is not stretched
            for (int i = 0; i < rows; ++i)
            {
                float label = UiText.Wrap(m_LegendLabel[i], inner - swatch - 8, 16), height = Math.Max(tall, label);
                m_Visibility.Place(m_LegendRows[i], new Vector2(pad, y), new Vector2(inner, height));
                m_Visibility.Place(m_LegendSwatch[i]?.Entity, new Vector2(0, (height - tall) * 0.5f), new Vector2(swatch, tall));
                m_Visibility.Place(m_LegendPattern[i]?.Entity, Vector2.Zero, new Vector2(swatch, tall));
                m_Visibility.Place(m_LegendLabel[i]?.Entity, new Vector2(swatch + 8, 0), new Vector2(inner - swatch - 8, height));
                y += height + 2;
            }
            m_LegendHead = head;
            m_LegendRowsHeight = y + 6;
            // The average width of the letters the notes are made of, in their own type.
            if (m_LegendNotes != null)
            {
                const string sample = "Panorama: advertised Blue, assessed Red. Guests expect an easier run of 25 % or less.";
                string shown = m_LegendNotes.Text;
                m_LegendNotes.WordWrap = false;
                m_LegendNotes.Text = sample;
                float letter = UiText.Measure(m_LegendNotes).X / sample.Length;
                m_LegendNotes.Text = shown;
                m_NoteColumns = letter > 0 ? Math.Max(18, (int)(inner / letter * 0.97f)) : NoteColumns;
            }
        }

        // The legend card ends under its notes, so a short legend is a short card. Pages turn the notes
        // (More 1/3); where even one page does not fit with the classes, the middle scrolls.
        private void FitLegend(int noteLines)
        {
            bool form = KestrelChrome.HasForm;
            float pad = form ? PanelFrame.Pad : 10, width = m_LegendFrame.Width, notes = Math.Max(1, noteLines) * NoteLineHeight;
            m_Visibility.Place(m_LegendNotes?.Entity, new Vector2(pad, m_LegendRowsHeight), new Vector2(width - 2 * pad, notes));
            float top = m_PanelBottom > 0 ? m_PanelBottom + KestrelStyle.PanelGap : HudLayout.RightTop;
            float content = m_LegendRowsHeight + notes, foot = form ? KestrelChrome.Px(24) : 10, room = HudLayout.Canvas.Y - HudLayout.Margin - top;
            m_LegendFrame.Fit(m_LegendHead, content, foot, room);
            // It grows upwards from the lower edge, so without its least height it would cover the panel.
            float least = PanelFrame.LeastHeight(m_LegendHead, content, foot);
            m_LegendFits = !m_LegendCovered && (m_PanelBottom <= 0 || room >= least - 0.5f);
            m_Visibility.SetShown(m_Legend, m_LegendFits);
            HudLayout.Set(legendLeast: least, legendLeft: HudLayout.Canvas.X - HudLayout.Margin - width);
            var rect = m_Legend?.GetComponent<UIRectTransformComponent>();
            LegendInset = Vector2.Zero;
            if (rect != null && m_LegendFits)
                LegendInset = new Vector2(rect.SizeDelta.X - rect.AnchoredPosition.X, rect.SizeDelta.Y - rect.AnchoredPosition.Y);
        }

        /// <summary>Pages of <paramref name="room"/> lines; at least one.</summary>
        internal static int PagesFor(int lines, int room = NoteLines) => Math.Max(1, (lines + room - 1) / room);

        /// <summary>The lines on one page of the notes.</summary>
        internal static List<string> NotesPage(List<string> lines, int page, int room = NoteLines)
        {
            int start = Math.Min(page * room, lines.Count);
            return lines.GetRange(start, Math.Min(room, lines.Count - start));
        }

        private void PresentNotes()
        {
            int pages = PagesFor(m_NoteLines.Count, m_NoteRoom);
            SetText(m_LegendNotes, string.Join("\n", NotesPage(m_NoteLines, m_NotePage, m_NoteRoom)));
            m_Visibility.SetShown(m_NotesMore, pages > 1);
            SetText(m_NotesMoreLabel, $"More {m_NotePage + 1}/{pages}");
        }

        private void ApplyStyle()
        {
            m_StyledVersion = KestrelStyle.Version;
            m_MenuFrame.ApplyStyle(UiPart.Title);
            m_LegendFrame.ApplyStyle(UiPart.Title);
            KestrelChrome.Caps(Text("Map Tools Title"), accent: true);
            KestrelChrome.Caps(Text("Build Dock Title"), accent: true);
            KestrelChrome.Control(m_NotesMore?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_NotesMoreLabel, muted: false);
            for (int i = 0; i < m_TabButtons.Length; ++i)
            {
                KestrelChrome.Control(m_TabButtons[i]);
                KestrelStyle.ActionLabel(m_TabLabels[i]);
            }
            KestrelChrome.Inset(FindEntityByName("Build Tab Strip")?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(FindEntityByName("Build Menu Rule")?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(FindEntityByName("Build Menu Footer Rule")?.GetComponent<UIPanelComponent>());
            KestrelChrome.IconButton(m_MenuCloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_MenuCloseIcon, "close", KestrelChrome.KnobInk);
            foreach (UIButtonComponent button in m_RowButtons)
                KestrelChrome.Control(button);
            KestrelChrome.Caps(m_MenuEyebrow, accent: true);
            KestrelChrome.PlateTitle(m_MenuHeading);
            KestrelChrome.PlateSmall(m_MenuTitle);
            KestrelChrome.Caps(m_Section);
            KestrelChrome.Caps(m_SectionNote);
            KestrelChrome.Small(m_MenuFooter);
            KestrelChrome.PlateTitle(m_LegendTitle);
            KestrelChrome.Small(m_LegendNotes);
            for (int i = 0; i < MenuRows; ++i)
            {
                KestrelChrome.Strong(m_RowName[i]);
                KestrelChrome.Value(m_RowDetail[i]);
                KestrelChrome.Small(m_RowReason[i]);
            }
            for (int i = 0; i < LegendRows; ++i)
            {
                KestrelChrome.Small(m_LegendLabel[i], muted: false);
            }
        }

        // A toggle's active state uses the theme's active fill and active ink; the label says what it is.
        private static void StyleToggle(UIButtonComponent button, UITextComponent label, bool on) =>
            KestrelStyle.ToggleButton(button, label, on);

        private UIButtonComponent Button(string name, out ButtonClick click)
        {
            Entity entity = FindEntityByName(name);
            click = new ButtonClick(entity);
            return entity?.GetComponent<UIButtonComponent>();
        }

        private UITextComponent Text(string name) => FindEntityByName(name)?.GetComponent<UITextComponent>();

        // Writing the same string each frame would re-layout the text for nothing.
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
