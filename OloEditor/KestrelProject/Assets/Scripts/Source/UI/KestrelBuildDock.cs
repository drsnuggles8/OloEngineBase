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
        private readonly UITextComponent[] m_LegendGlyph = new UITextComponent[LegendRows];
        private readonly UITextComponent[] m_LegendLabel = new UITextComponent[LegendRows];
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        // The mockup build panel (#2071): icon tiles, a SELECTED pill and the price split from its rates.
        private readonly UIPanelComponent[] m_RowTile = new UIPanelComponent[MenuRows];
        private readonly UIImageComponent[] m_RowIcon = new UIImageComponent[MenuRows];
        private readonly Entity[] m_RowBadge = new Entity[MenuRows];
        private readonly UITextComponent[] m_RowBadgeLabel = new UITextComponent[MenuRows];
        private readonly UITextComponent[] m_RowExtra = new UITextComponent[MenuRows];
        private static readonly string[] s_ToolKeys = { "Build", "Slope", "Runs", "Depth", "Quality", "Guests" };
        private ButtonClick m_MenuCloseClick;
        private UITextComponent m_MenuEyebrow, m_MenuHeading, m_Section, m_SectionNote;

        private ButtonClick m_BuildClick, m_SlopeClick, m_RunsClick, m_NotesMoreClick;
        private ButtonClick m_DepthClick, m_QualityClick, m_GuestsClick;
        private Entity m_NotesMore;
        private UITextComponent m_NotesMoreLabel;
        private List<string> m_NoteLines = new List<string>();
        private int m_NotePage;
        private UIButtonComponent m_BuildButton, m_SlopeButton, m_RunsButton;
        private UIButtonComponent m_DepthButton, m_QualityButton, m_GuestsButton;
        private UITextComponent m_BuildLabel, m_SlopeLabel, m_RunsLabel, m_DepthLabel, m_QualityLabel, m_GuestsLabel;
        private int m_StyledVersion = -1;
        private (bool MenuOpen, MapOverlay Overlay, int StyleVersion) m_PresentedDock = (false, MapOverlay.None, -1);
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
            int selected = m_BuildMode?.DrawingTrail == true ? -2 : catalog?.Selected >= 0 ? catalog.Selected : lift >= 0 ? 10_000 + lift : -1;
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
            KestrelStyle.Panel(m_MapTools?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.ActionLabel(Text("Map Tools Title"));
            foreach (var key in s_ToolKeys)
                KestrelStyle.ActionLabel(Text($"Dock {key} Label"));
            m_BuildButton = Button("Dock Build", out m_BuildClick);
            m_SlopeButton = Button("Dock Slope", out m_SlopeClick);
            m_RunsButton = Button("Dock Runs", out m_RunsClick);
            m_DepthButton = Button("Dock Depth", out m_DepthClick);
            m_QualityButton = Button("Dock Quality", out m_QualityClick);
            m_GuestsButton = Button("Dock Guests", out m_GuestsClick);
            m_BuildLabel = Text("Dock Build Label");
            m_SlopeLabel = Text("Dock Slope Label");
            m_RunsLabel = Text("Dock Runs Label");
            m_DepthLabel = Text("Dock Depth Label");
            m_QualityLabel = Text("Dock Quality Label");
            m_GuestsLabel = Text("Dock Guests Label");
            SetText(m_BuildLabel, "Build");
            SetText(m_SlopeLabel, "Slope");
            SetText(m_RunsLabel, "Runs");
            SetText(m_DepthLabel, "Depth");
            SetText(m_QualityLabel, "Quality");
            SetText(m_GuestsLabel, "Guests");

            m_Menu = FindEntityByName("Build Menu");
            KestrelStyle.DockSizes(this, m_MapTools, m_Menu);
            m_MenuTitle = Text("Build Menu Title");
            m_MenuEyebrow = Text("Build Menu Eyebrow");
            m_MenuHeading = Text("Build Menu Heading");
            m_Section = Text("Build Section");
            m_SectionNote = Text("Build Section Note");
            Button("Build Menu Close", out m_MenuCloseClick);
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
                m_LegendGlyph[i] = Text($"Legend Glyph {i}");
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
                    if (m_Shown[row].Id == SignsRow)
                        m_BuildMode?.SelectSigns();
                    else
                        m_BuildMode?.SelectTrail();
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
            var dockState = (m_MenuOpen, m_Overlays.Active, KestrelStyle.Version);
            if (!dockState.Equals(m_PresentedDock))
            {
                m_PresentedDock = dockState;
                PresentDock();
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
                   (IsLegendShown && CanvasRect.Contains(m_Legend, cursor, viewport, s_Reference));
        }

        /// <summary>Where the panel above the legend ends, in canvas units, or 0 without one. The
        /// legend's notes take the room that is left; the More button turns their pages.</summary>
        internal void LeaveRoomBelow(float panelBottom)
        {
            if (Math.Abs(panelBottom - m_PanelBottom) < 0.5f)
                return;
            m_PanelBottom = panelBottom;
            if (IsLegendShown)
                PresentLegend(keepPage: true);
        }

        private float m_PanelBottom;
        private int m_NoteRoom = NoteLines;
        private MapOverlay m_LegendOverlay = MapOverlay.None;

        /// <summary>Open or close the build menu (the Build button).</summary>
        public void SetMenuOpen(bool open)
        {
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
                    return new[] { new BuildMenuRow("kestrel.work.trail", "Draw a piste", "T", m_BuildMode != null,
                        m_BuildMode?.DrawingTrail == true, "Snap the first and last points to the stations."),
                        new BuildMenuRow(SignsRow, "Move or remove signs", "", m_BuildMode != null,
                        m_BuildMode?.MovingSigns == true, "The game puts up every sign by itself.") };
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

        private void PresentDock()
        {
            StyleTool("Build", m_BuildButton, m_BuildLabel, m_MenuOpen);
            StyleTool("Slope", m_SlopeButton, m_SlopeLabel, m_Overlays.Active == MapOverlay.Slope);
            StyleTool("Runs", m_RunsButton, m_RunsLabel, m_Overlays.Active == MapOverlay.RunDifficulty);
            StyleTool("Depth", m_DepthButton, m_DepthLabel, m_Overlays.Active == MapOverlay.SnowDepth);
            StyleTool("Quality", m_QualityButton, m_QualityLabel, m_Overlays.Active == MapOverlay.SnowQuality);
            StyleTool("Guests", m_GuestsButton, m_GuestsLabel, m_Overlays.Active == MapOverlay.Guests);
        }

        // A rail tool: an icon over its name; the active one is filled and outlined in the accent.
        private void StyleTool(string key, UIButtonComponent button, UITextComponent label, bool on)
        {
            KestrelChrome.Quiet(button, label, on);
            if (label != null)
            {
                label.FontSize = KestrelChrome.SmallType;
                if (!on)
                    label.Color = KestrelStyle.TextMuted;
            }
            string icon = key == "Build" ? "building" : key.ToLowerInvariant();
            KestrelChrome.Icon(FindEntityByName($"Dock {key} Icon")?.GetComponent<UIImageComponent>(), icon,
                               on ? KestrelStyle.ActiveText : KestrelStyle.TextMuted);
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
                    if ((int)m_Tab != i)
                        m_TabLabels[i].Color = KestrelStyle.TextMuted;
                }
            }
            SetText(m_Section, BuildMenuModel.TabName(m_Tab).ToUpperInvariant());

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
                        m_RowDetail[i].Color = KestrelStyle.ActiveText;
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
                        m_RowReason[i].Color = KestrelStyle.ActiveText;
                        m_RowReason[i].SetFont(KestrelStyle.BodyFont);
                    }
                    else
                    {
                        KestrelStyle.Label(m_RowReason[i], muted: true);
                    }
                }
                if (m_RowGlyph[i] != null)
                    m_RowGlyph[i].Color = activeHighlight ? KestrelStyle.ActiveText
                        : m_Tab == BuildMenuTab.Built ? KestrelStyle.Tone(row.Tone) : KestrelStyle.TextMuted;
                PresentRowCard(i, row, interactable, activeHighlight, disabledRow);
            }
            FitMenuToRows(Math.Min(MenuRows, Math.Max(0, m_Shown.Length - m_Page * MenuRows)));
            string more = pages > 1 ? $"Page {m_Page + 1} of {pages}: press the tab again for more   ·   " : "";
            SetText(m_MenuFooter, more + (m_BuildMode?.LastCommandMessage ?? ""));
        }

        // The menu ends under its last row: rule, footer, then the card's bottom edge.
        private void FitMenuToRows(int rows)
        {
            const float rowsTop = 98, rowPitch = 37;
            float y = rowsTop + Math.Max(1, rows) * rowPitch + 2;
            m_Visibility.Place(FindEntityByName("Build Menu Footer Rule"), new Vector2(0, y), new Vector2(248, 1));
            m_Visibility.Place(m_MenuFooter?.Entity, new Vector2(10, y + 4), new Vector2(228, 18));
            var rect = m_Menu?.GetComponent<UIRectTransformComponent>();
            float height = y + 26;
            if (rect != null && Math.Abs(rect.SizeDelta.Y - height) > 0.5f)
                rect.SizeDelta = new Vector2(rect.SizeDelta.X, height);
        }

        // A row is a card: an icon tile, the name with a SELECTED pill, the price on the right with its
        // rates under it, and the reason (what it needs) in the alert ink when it cannot be built.
        private void PresentRowCard(int i, BuildMenuRow row, bool interactable, bool active, bool disabled)
        {
            UIButtonComponent button = m_RowButtons[i];
            if (button != null)
            {
                KestrelChrome.Toggle(button, null, active);
                if (!active)
                    button.NormalColor = KestrelStyle.SurfaceInset;
                button.DisabledColor = KestrelStyle.SurfaceInset;
                button.DisabledDashed = disabled;
            }
            if (m_RowTile[i] != null)
                KestrelChrome.Inset(m_RowTile[i], active ? KestrelStyle.Accent : KestrelStyle.SurfaceRaised, KestrelStyle.BorderSubtle);
            KestrelChrome.Icon(m_RowIcon[i], RowIcon(row), active ? KestrelStyle.ContrastInkOn(KestrelStyle.Accent)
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
                    m_RowExtra[i].Color = KestrelStyle.ActiveText;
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
                var reasonRect = m_RowReason[i].Entity.GetComponent<UIRectTransformComponent>();
                float reasonWidth = string.IsNullOrEmpty(extra) ? 188 : 110;
                if (reasonRect != null && Math.Abs(reasonRect.SizeDelta.X - reasonWidth) > 0.5f)
                    reasonRect.SizeDelta = new Vector2(reasonWidth, reasonRect.SizeDelta.Y);
            }

            bool badge = row.Selected && m_RowBadge[i] != null;
            m_Visibility.SetShown(m_RowBadge[i], badge);
            if (badge)
            {
                // The name is set in the display face (KestrelChrome.Strong).
                float nameWidth = KestrelChrome.EstimateWidth(row.Name, KestrelChrome.BodyType) * KestrelChrome.DisplayFaceWidth;
                m_Visibility.Place(m_RowBadge[i], new Vector2(Math.Min(35 + nameWidth + 5, 150), 5), new Vector2(38, 10));
                KestrelChrome.Pill(m_RowBadge[i].GetComponent<UIPanelComponent>(), KestrelStyle.Accent, Vector4.Zero);
                SetText(m_RowBadgeLabel[i], "SELECTED");
                if (m_RowBadgeLabel[i] != null)
                {
                    KestrelStyle.Heading(m_RowBadgeLabel[i], applySize: false);
                    m_RowBadgeLabel[i].FontSize = KestrelChrome.Px(9);
                    m_RowBadgeLabel[i].Kerning = 0.05f;
                    m_RowBadgeLabel[i].Color = KestrelStyle.ContrastInkOn(KestrelStyle.Accent);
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
                    return "lift";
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

        // The legend shows the active overlay, or why the one asked for cannot show.
        private bool IsLegendShown => m_Overlays.Active != MapOverlay.None || m_Overlays.Problem != null;
        internal Vector2 LegendInset { get; private set; }

        private void PresentLegend(bool keepPage = false)
        {
            bool shown = IsLegendShown;
            m_Visibility.SetShown(m_Legend, shown);
            if (!shown)
                return;
            var rect = m_Legend?.GetComponent<UIRectTransformComponent>();
            Vector2 size = rect?.SizeDelta ?? Vector2.Zero;
            Vector2 offset = rect?.AnchoredPosition ?? Vector2.Zero;
            LegendInset = new Vector2(size.X - offset.X, size.Y - offset.Y);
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
                KestrelStyle.BadgeGlyphColor(m_LegendGlyph[i], entry.Color);
                SetText(m_LegendGlyph[i], entry.Glyph);
                SetText(m_LegendLabel[i], $"{entry.Label}   ({entry.Pattern})");
            }
            var notes = new List<string>();
            if (m_Overlays.Problem != null)
                notes.Add(m_Overlays.Problem);
            if (description.Legend.Length > LegendRows)
                notes.Add($"{description.Legend.Length - LegendRows} more classes not shown");
            notes.AddRange(description.Notes);
            var lines = new List<string>();
            foreach (string note in notes)
                lines.AddRange(OverlayDescription.Wrap(note, NoteColumns));
            // A new description starts at its first page; every run's reasons stay reachable.
            m_NoteLines = lines;
            int rows = Math.Min(LegendRows, description.Legend.Length);
            m_NoteRoom = NoteRoom(rows, m_PanelBottom, CanvasHeight);
            m_NotePage = keepPage ? Math.Min(m_NotePage, PagesFor(lines.Count, m_NoteRoom) - 1) : 0;
            PresentNotes();
            FitLegend(rows, Math.Min(m_NoteRoom, lines.Count));
        }

        private static float NoteLineHeight => KestrelChrome.SmallType * 1.25f;

        private static float CanvasHeight
        {
            get
            {
                Vector2 viewport = Input.GetWindowSize();
                return viewport.Y > 0 ? viewport.Y / CanvasRect.Scale(viewport, s_Reference) : s_Reference.Y;
            }
        }

        /// <summary>The note lines that fit between a panel ending at <paramref name="panelBottom"/>
        /// and the bottom of the canvas under <paramref name="rows"/> legend rows: 1 to NoteLines.</summary>
        internal static int NoteRoom(int rows, float panelBottom, float canvasHeight)
        {
            if (panelBottom <= 0)
                return NoteLines;
            float room = canvasHeight - 11 - (panelBottom + KestrelStyle.PanelGap) - (30 + rows * 18 + 6) - 10;
            return Math.Max(1, Math.Min(NoteLines, (int)(room / NoteLineHeight)));
        }

        // The legend card ends under its notes, so a short legend is a short card.
        private void FitLegend(int rows, int noteLines)
        {
            float notesTop = 30 + rows * 18 + 6;
            float notesHeight = Math.Max(1, noteLines) * NoteLineHeight;
            m_Visibility.Place(m_LegendNotes?.Entity, new Vector2(10, notesTop), new Vector2(280, notesHeight));
            var rect = m_Legend?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            float height = notesTop + notesHeight + 10;
            if (Math.Abs(rect.SizeDelta.Y - height) > 0.5f)
                rect.SizeDelta = new Vector2(rect.SizeDelta.X, height);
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
            KestrelChrome.Card(GetComponent<UIPanelComponent>());
            KestrelChrome.Card(m_MapTools?.GetComponent<UIPanelComponent>());
            KestrelChrome.Card(m_Menu?.GetComponent<UIPanelComponent>());
            KestrelChrome.Card(m_Legend?.GetComponent<UIPanelComponent>());
            KestrelChrome.Caps(Text("Map Tools Title"), accent: true);
            KestrelChrome.Caps(Text("Build Dock Title"), accent: true);
            foreach (string key in s_ToolKeys)
            {
                var label = Text($"Dock {key} Label");
                KestrelStyle.ActionLabel(label);
                if (label != null)
                    label.FontSize = KestrelChrome.SmallType;
            }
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
            KestrelChrome.IconButton(FindEntityByName("Build Menu Close")?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(FindEntityByName("Build Menu Close Icon")?.GetComponent<UIImageComponent>(), "close", KestrelStyle.TextMuted);
            foreach (UIButtonComponent button in m_RowButtons)
                KestrelChrome.Control(button);
            KestrelChrome.Caps(m_MenuEyebrow, accent: true);
            KestrelChrome.Title(m_MenuHeading);
            KestrelChrome.Small(m_MenuTitle);
            KestrelChrome.Caps(m_Section);
            KestrelChrome.Caps(m_SectionNote);
            KestrelChrome.Small(m_MenuFooter);
            KestrelChrome.Title(m_LegendTitle);
            KestrelChrome.Small(m_LegendNotes);
            for (int i = 0; i < MenuRows; ++i)
            {
                KestrelChrome.Strong(m_RowName[i]);
                KestrelChrome.Value(m_RowDetail[i]);
                KestrelChrome.Small(m_RowReason[i]);
            }
            for (int i = 0; i < LegendRows; ++i)
            {
                KestrelStyle.BadgeGlyph(m_LegendGlyph[i]);
                if (m_LegendGlyph[i] != null)
                    m_LegendGlyph[i].FontSize = KestrelChrome.MicroType;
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
