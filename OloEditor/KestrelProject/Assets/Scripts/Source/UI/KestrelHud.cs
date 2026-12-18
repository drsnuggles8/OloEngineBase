using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The KESTREL game UI (#1753): the HUD bar and speed controls, the advance-to
    // dialog (#1995), a lift info panel opened by clicking a lift, and the
    // notification feed. Widgets are
    // authored in KestrelStart.olo; this script styles them, fills them from an
    // IResortStateView and turns clicks and keys into IResortCommands. It never
    // writes simulation state.
    public sealed class KestrelHud : Entity
    {
        // Configurable indicators (U-04), editable on the script component.
        public bool ShowDate = true;
        public bool ShowWeather = true;
        public bool ShowMoney = true;
        public bool ShowGuests = true;
        public bool ShowRating = true;

        private const int SpeedButtons = 6; // pause + five levels (#1842)
        private const int FeedRows = 4;
        private const int DateButtons = 6; // day, month, year: back and forward
        // "<" and ">", not "-" and "+": at the HUD's smallest scale a hyphen's one
        // thin stroke falls between pixels and the label reads "Day".
        private static readonly string[] s_DateButtonLabels = { "< Day", "Day >", "< Month", "Month >", "< Year", "Year >" };
        // Keep the summary and its button fixed when expanding. In the 1280x720
        // canvas the top bar ends at 40 and the build dock starts at 366.
        private const float ClickSlopPixels = 5;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly NotificationFeed m_Feed = new NotificationFeed(FeedRows);
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly ButtonClick[] m_SpeedClicks = new ButtonClick[SpeedButtons];
        private readonly Entity[] m_SpeedButtons = new Entity[SpeedButtons];
        private readonly ButtonClick[] m_FeedClicks = new ButtonClick[FeedRows];
        private readonly Entity[] m_FeedRows = new Entity[FeedRows];
        private readonly UITextComponent[] m_FeedText = new UITextComponent[FeedRows];
        private readonly UITextComponent[] m_FeedGlyph = new UITextComponent[FeedRows];
        private readonly UIPanelComponent[] m_FeedBadge = new UIPanelComponent[FeedRows];

        private readonly AdvanceDialog m_Advance = new AdvanceDialog();
        private readonly ButtonClick[] m_AdvanceTargetClicks = new ButtonClick[(int)AdvanceTarget.Count];
        private readonly ButtonClick[] m_AdvanceStopClicks = new ButtonClick[(int)ClockEvent.Count];
        private readonly ButtonClick[] m_AdvanceDateClicks = new ButtonClick[DateButtons];
        private ButtonClick m_AdvanceOpen, m_AdvanceGo, m_AdvanceCancel;
        private Entity m_AdvanceDialog, m_AdvanceButton;
        private int m_PresentedAdvance = -1;

        private NativeResort m_Resort;
        private IResortStateView m_View;
        private IResortCommands m_Commands;
        private StrategyBuildMode m_BuildMode;
        private KestrelBuildDock m_Dock;
        private int m_DockLookUpAt = -60;
        private bool m_MenuWasOpen;

        // Retried while missing, at most once a second: a scene without a dock must not
        // pay a name search every frame, and a dock that starts late is still found.
        private void FindDock()
        {
            if (m_Dock != null || m_UpdateCount - m_DockLookUpAt < 60)
                return;
            m_DockLookUpAt = m_UpdateCount;
            m_Dock = FindEntityByName("Build Dock")?.As<KestrelBuildDock>();
        }
        private Entity m_Terrain;
        private Entity m_Bar, m_Speed, m_FeedRoot, m_LiftPanel, m_LiftDetail, m_SpeedMarker;
        private ResearchPanel m_Research; // #1752
        private ThemePanel m_Theme; // #2071
        private int m_StyledVersion = -1;
        private UITextComponent m_Indicators, m_Clock, m_LiftTitle, m_LiftSubtitle, m_LiftSummary, m_LiftDetailText,
                                m_LiftGlyph, m_LiftDetailsLabel;
        private UIPanelComponent m_LiftBadge;
        private ButtonClick m_LiftClose, m_LiftDetails;
        private UIRectTransformComponent m_LiftPanelRect, m_LiftDetailsRect;
        internal bool PausedByMenu { get; private set; }
        private Entity m_PauseMenu, m_Notice, m_Hover;
        private UITextComponent m_NoticeText, m_HoverText;
        private ButtonClick m_Resume, m_Quit;
        private bool m_PauseWaitRelease;
        private SimSpeed m_ResumeSpeed;
        private float m_NoticeTime;
        private ulong m_Return, m_HoverId;
        private ulong m_ReturnLift;
        private long m_ReturnVersion;
        private string m_ReturnLabel;
        private readonly Dictionary<ulong, ulong> m_Tests = new Dictionary<ulong, ulong>();
        private readonly List<ulong> m_Finished = new List<ulong>();
        private readonly Dictionary<string, (Entity Entity, ButtonClick Click, UIButtonComponent Button, UITextComponent Label)> m_Actions =
            new Dictionary<string, (Entity, ButtonClick, UIButtonComponent, UITextComponent)>();

        internal void Notice(string text)
        {
            SetText(m_NoticeText, text);
            m_Visibility.SetShown(m_Notice, true);
            m_NoticeTime = 7;
        }

        internal void TestStarted(ulong id)
        {
            InternalCalls.Construction_GetOperation(id, out ulong remaining, out _, out _, out _);
            m_Tests[id] = m_View.Now + remaining;
        }

        private void UpdateTests(float dt)
        {
            if (m_NoticeTime > 0 && (m_NoticeTime -= dt) <= 0)
                m_Visibility.SetShown(m_Notice, false);
            m_Finished.Clear();
            foreach (var test in m_Tests)
            {
                var row = m_View.FindBuilding(test.Key);
                if (row?.Lifecycle == BuildingLifecycle.TestRun && m_View.Now < test.Value)
                    continue;
                // The command receipt can arrive before the published building row turns
                // yellow. Confirm an apparent stop or expiry against the live timer.
                InternalCalls.Construction_GetOperation(test.Key, out ulong remaining, out _, out _, out _);
                if (remaining > 0)
                    continue;
                m_Finished.Add(test.Key);
                Notice(row?.Lifecycle == BuildingLifecycle.TestRun || row?.Lifecycle == BuildingLifecycle.Open
                    ? $"Lift #{test.Key} passed its test."
                    : $"Lift #{test.Key} test stopped. Start a new test.");
            }
            foreach (var id in m_Finished)
                m_Tests.Remove(id);
        }

        private void BindActions()
        {
            m_PauseMenu = FindEntityByName("Pause Menu");
            m_Notice = FindEntityByName("Route Notice");
            m_NoticeText = Text("Route Notice Text");
            m_Hover = FindEntityByName("Run Hover");
            m_HoverText = Text("Run Hover Text");
            KestrelStyle.PanelSizes(m_PauseMenu, m_Notice, m_Hover);
            KestrelStyle.ActionLabel(m_NoticeText);
            KestrelStyle.ActionLabel(m_HoverText);
            KestrelStyle.ActionLabel(Text("Pause Title"));
            foreach (var panel in new[] { m_PauseMenu, m_Notice, m_Hover })
            {
                KestrelStyle.Panel(panel?.GetComponent<UIPanelComponent>(), KestrelStyle.SurfaceRaised);
                m_Visibility.SetShown(panel, false);
            }
            foreach (string key in new[] { "Close", "Test", "Open", "Return", "Edit", "Remove", "Resume", "Quit Game" })
            {
                bool route = key != "Resume" && key != "Quit Game";
                string name = route ? "Route " + key : key;
                var entity = FindEntityByName(name);
                var button = entity?.GetComponent<UIButtonComponent>();
                KestrelStyle.Button(button);
                var label = Text(name + " Label");
                KestrelStyle.ActionLabel(label);
                KestrelStyle.RouteWidget(entity, key);
                KestrelStyle.RouteWidget(label?.Entity, key);
                var click = new ButtonClick(entity);
                if (route)
                {
                    m_Actions.Add(key, (entity, click, button, label));
                    if (button != null && TryRouteActionTone(key, out BadgeTone tone))
                    {
                        button.NormalColor = KestrelStyle.Tone(tone);
                        button.DisabledColor = KestrelStyle.Tone(tone) * KestrelStyle.DisabledIntensity;
                        StyleRouteActionLabel(key, button, label);
                    }
                }
                else if (key == "Resume")
                    m_Resume = click;
                else
                    m_Quit = click;
            }
        }

        private void ShowActions(IBuildingView row)
        {
            bool route = row != null && m_BuildMode?.Construction.IsRouteAsset(row.Id) == true;
            bool lift = route && m_BuildMode.Construction.IsLift(row.Id);
            // Construction publishes on lifecycle and network changes. Clock
            // ticks alone change the countdown, but never the return graph.
            ulong liftId = lift ? row.Id : 0;
            if (liftId != m_ReturnLift || m_ReturnVersion != m_Resort.ConstructionVersion)
            {
                m_ReturnLift = liftId;
                m_ReturnVersion = m_Resort.ConstructionVersion;
                m_Return = lift ? InternalCalls.Construction_GetClosedReturn(liftId) : 0;
                m_ReturnLabel = m_Return == 0 ? null : $"Open return piste #{m_Return}";
            }
            ulong remaining = 0;
            uint opened = 0;
            if (route)
                InternalCalls.Construction_GetOperation(row.Id, out remaining, out _, out opened, out _);
            bool closed = row?.Lifecycle == BuildingLifecycle.Closed;
            foreach (var pair in m_Actions)
            {
                string key = pair.Key;
                var action = pair.Value;
                bool visible = route && (key switch
                {
                    "Test" => lift,
                    "Return" => lift && m_Return != 0,
                    "Edit" => !lift,
                    _ => true
                });
                m_Visibility.SetShown(action.Entity, visible);
                if (!visible || action.Button == null)
                    continue;
                action.Button.Interactable = key switch
                {
                    "Test" => closed,
                    "Open" => lift ? row.Lifecycle == BuildingLifecycle.TestRun && remaining == 0 : closed,
                    "Close" => !closed,
                    "Edit" => closed,
                    _ => true
                };
                StyleRouteActionLabel(key, action.Button, action.Label);
                string label = key switch
                {
                    "Remove" => opened == 0 ? "Undo build" : "Demolish",
                    "Return" => m_ReturnLabel,
                    "Edit" => closed ? "Edit piste" : "Close to edit",
                    "Close" when closed => "Closed",
                    "Open" when row.Lifecycle == BuildingLifecycle.Open => "Open",
                    "Open" when lift && closed => "Test first",
                    "Open" when remaining > 0 => "Wait for test",
                    "Test" when row.Lifecycle == BuildingLifecycle.Open => "Close first",
                    "Test" when !closed => remaining > 0 ? "Testing" : "Passed",
                    _ => key
                };
                SetText(action.Label, label);
            }
        }

        private void PollActions()
        {
            ulong id = SelectedBuildingId;
            foreach (var pair in m_Actions)
            {
                var action = pair.Value;
                if (!action.Click.Poll(id != 0 && action.Button?.Interactable == true && m_Visibility.IsShown(action.Entity)))
                    continue;
                string key = pair.Key;
                if (key == "Remove")
                {
                    InternalCalls.Construction_GetOperation(id, out _, out _, out uint opened, out _);
                    key = opened == 0 ? "Undo" : "Demolish";
                }
                if (key == "Return")
                {
                    ulong target = InternalCalls.Construction_GetClosedReturn(id);
                    if (target == 0 || target != m_Return)
                        break;
                    m_BuildMode?.RouteAction("Open", target);
                    break;
                }
                m_BuildMode?.RouteAction(key, id);
                break;
            }
        }

        private void UpdateHover(Vector2 cursor, Vector2 viewport)
        {
            ulong id = 0;
            if (m_Dock?.ActiveOverlay == MapOverlay.RunDifficulty && StrategyCamera.IsOverViewport(cursor, viewport) &&
                !IsPointerOverHud(cursor, viewport) && viewport.X > 0 && viewport.Y > 0)
            {
                var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
                if (Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) &&
                    Physics.Raycast(origin, direction, 40000, out RaycastHit hit) && hit.EntityID == m_Terrain?.ID)
                {
                    var absolute = hit.Position + ConstructionCommands.WorldOrigin;
                    id = InternalCalls.Trail_GetAt(ref absolute);
                }
            }
            if (id == 0)
            {
                if (m_HoverId != 0)
                    m_Visibility.SetShown(m_Hover, false);
            }
            else
            {
                if (id != m_HoverId)
                {
                    m_Visibility.SetShown(m_Hover, true);
                    SetText(m_HoverText, m_View.FindBuilding(id)?.Name ?? $"Piste #{id}");
                }
                float scale = CanvasRect.Scale(viewport, s_Reference);
                m_Hover.GetComponent<UIRectTransformComponent>().AnchoredPosition =
                    KestrelStyle.HoverPosition(cursor, viewport, scale, m_Dock.LegendInset);
            }
            m_HoverId = id;
        }
        private int m_SelectedLift = -1;
        private ulong m_SelectedBuilding;
        private bool m_ShowDetail;
        private bool m_LiftShortcutDown;
        private int m_UpdateCount;
        private long m_PresentedRevision = -1;
        private (int Lift, ulong Building, bool Detail, int Shown, int Dismissed) m_PresentedUiState = (int.MinValue, 0, false, -1, -1);
        private bool m_LeftWasDown;
        private Vector2 m_PressPosition;
        private bool m_PressStartedOverWorld;
        private int m_ShownFeedRows;

        /// <summary>The state view the UI reads.</summary>
        public IResortStateView View => m_View;
        internal ulong SelectedBuildingId => m_View?.FindBuilding(m_SelectedBuilding)?.Id ?? 0;

        private void OnCreate()
        {
            m_Terrain = FindEntityByName("Prototype Massif");
            m_Resort = new NativeResort();
            m_View = m_Resort;
            m_Commands = m_Resort;

            m_Bar = FindEntityByName("HUD Bar");
            m_Indicators = Text("HUD Indicators");
            m_Speed = FindEntityByName("HUD Speed");
            m_SpeedMarker = FindEntityByName("Speed Marker");
            m_Clock = Text("HUD Clock");
            for (int i = 0; i < SpeedButtons; ++i)
            {
                m_SpeedButtons[i] = FindEntityByName($"Speed Button {i}");
                m_SpeedClicks[i] = new ButtonClick(m_SpeedButtons[i]);
                SetText(Text($"Speed Label {i}"), HudFormat.SpeedButtonLabel((SimSpeed)i));
            }

            m_FeedRoot = FindEntityByName("HUD Feed");
            for (int i = 0; i < FeedRows; ++i)
            {
                m_FeedRows[i] = FindEntityByName($"Feed Row {i}");
                m_FeedClicks[i] = new ButtonClick(m_FeedRows[i]);
                m_FeedText[i] = Text($"Feed Text {i}");
                m_FeedGlyph[i] = Text($"Feed Glyph {i}");
                m_FeedBadge[i] = FindEntityByName($"Feed Badge {i}")?.GetComponent<UIPanelComponent>();
            }

            m_LiftPanel = FindEntityByName("Lift Panel");
            m_LiftPanelRect = m_LiftPanel?.GetComponent<UIRectTransformComponent>();
            if (m_LiftPanelRect != null)
                m_LiftPanelRect.AnchoredPosition = new Vector2(m_LiftPanelRect.AnchoredPosition.X, KestrelStyle.LiftPanelTop);
            m_LiftTitle = Text("Lift Title");
            m_LiftSubtitle = Text("Lift Subtitle");
            m_LiftSummary = Text("Lift Summary");
            m_LiftGlyph = Text("Lift Badge Glyph");
            m_LiftBadge = FindEntityByName("Lift Badge")?.GetComponent<UIPanelComponent>();
            m_LiftDetail = FindEntityByName("Lift Detail");
            m_LiftDetailText = m_LiftDetail?.GetComponent<UITextComponent>();
            m_LiftDetailsLabel = Text("Lift Details Label");
            m_LiftClose = new ButtonClick(FindEntityByName("Lift Close"));
            var details = FindEntityByName("Lift Details Button");
            m_LiftDetails = new ButtonClick(details);
            m_LiftDetailsRect = details?.GetComponent<UIRectTransformComponent>();

            m_AdvanceButton = FindEntityByName("Advance Button");
            m_AdvanceOpen = new ButtonClick(m_AdvanceButton);
            m_AdvanceDialog = FindEntityByName("Advance Dialog");
            m_AdvanceGo = new ButtonClick(FindEntityByName("Advance Go"));
            m_AdvanceCancel = new ButtonClick(FindEntityByName("Advance Cancel"));
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
                m_AdvanceTargetClicks[i] = new ButtonClick(FindEntityByName($"Advance Target {i}"));
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
                m_AdvanceStopClicks[i] = new ButtonClick(FindEntityByName($"Advance Stop {i}"));
            for (int i = 0; i < DateButtons; ++i)
            {
                m_AdvanceDateClicks[i] = new ButtonClick(FindEntityByName($"Advance Date Button {i}"));
                SetText(Text($"Advance Date Label {i}"), s_DateButtonLabels[i]);
            }
            SetText(Text("Advance Label"), "Advance");
            SetText(Text("Advance Title"), "Advance to");
            SetText(Text("Advance Stops Title"), "Stop early when");
            SetText(Text("Advance Go Label"), "Go");
            SetText(Text("Advance Cancel Label"), "Cancel");

            KestrelStyle.LoadSavedTheme();

            m_Research = new ResearchPanel(FindEntityByName, () => m_View.ClockAvailable ? m_View.Date.Year : (int?)null, () => m_View.Money);
            m_Theme = new ThemePanel(FindEntityByName);

            BindActions();
            ApplyStyle();
            m_Visibility.SetShown(m_LiftPanel, false);
            m_Visibility.SetShown(m_AdvanceDialog, false);
        }

        internal static bool PauseClicksEnabled(ref bool waitRelease, bool mouseDown, bool buttonPressed)
        {
            if (!waitRelease)
                return true;
            if (!mouseDown && !buttonPressed)
                waitRelease = false;
            return false;
        }

        private void OnUpdate(float dt)
        {
            if (m_BuildMode == null)
                m_BuildMode = FindEntityByName("Strategy Camera")?.As<StrategyBuildMode>();

            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();

            ++m_UpdateCount;
            m_Resort.Refresh();
            UpdateTests(dt);
            bool escape = Input.IsKeyJustPressed(KeyCode.Escape);
            if (!PausedByMenu)
            {
                m_Quit?.Poll(false);
                m_Resume?.Poll(false);
            }
            if (PausedByMenu)
            {
                ConsumePausedClicks();
                bool buttonPressed = m_Quit?.IsPressed == true || m_Resume?.IsPressed == true;
                bool clicksEnabled = PauseClicksEnabled(ref m_PauseWaitRelease, Input.IsMouseButtonDown(0), buttonPressed);
                if (m_Quit?.Poll(clicksEnabled) == true)
                    GameApplication.Quit();
                if (m_Resume?.Poll(clicksEnabled) == true || escape)
                {
                    PausedByMenu = false;
                    m_PauseWaitRelease = false;
                    m_Visibility.SetShown(m_PauseMenu, false);
                    if (m_ResumeSpeed != SimSpeed.Paused)
                        m_Commands.RequestSpeed(m_ResumeSpeed);
                }
                return;
            }
            FindDock();
            if (escape && !BuildToolWasActiveAtTickStart())
            {
                if (m_Dock?.IsMenuOpen == true)
                    m_Dock.SetMenuOpen(false);
                else if (m_Research.IsOpen)
                    m_Research.Close();
                else if (m_Theme.IsOpen)
                    m_Theme.Close();
                else if (m_Advance.IsOpen)
                    m_Advance.Close();
                else if (m_SelectedLift >= 0 || m_SelectedBuilding != 0)
                    Select(-1, 0);
                else
                {
                    m_ResumeSpeed = m_View.Speed;
                    m_Commands.RequestSpeed(SimSpeed.Paused);
                    PausedByMenu = true;
                    m_PauseWaitRelease = Input.IsMouseButtonDown(0);
                    m_Visibility.SetShown(m_PauseMenu, true);
                    m_Visibility.SetShown(m_Hover, false);
                    m_HoverId = 0;
                    ConsumePausedClicks();
                    return;
                }
            }
            UpdateHover(cursor, viewport);
            // One contextual panel at a time: opening research, the theme switcher,
            // the advance dialog or the build menu (KestrelBuildDock) closes the others.
            bool advanceWasOpen = m_Advance.IsOpen;
            HandleAdvanceInput();
            bool advanceOpened = !advanceWasOpen && m_Advance.IsOpen;
            if (advanceOpened)
            {
                m_Research.Close();
                m_Theme.Close();
            }
            bool researchOpened = m_Research.Update();
            if (researchOpened)
            {
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Theme.Close();
            }
            bool themeOpened = m_Theme.Update();
            if (themeOpened)
            {
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Research.Close();
            }
            FindDock();
            if (m_Dock != null)
            {
                bool menuOpened = m_Dock.IsMenuOpen && !m_MenuWasOpen;
                if (menuOpened)
                {
                    Select(-1, 0);
                    m_Research.Close();
                    m_Theme.Close();
                    m_Advance.Close();
                }
                else if ((advanceOpened || researchOpened || themeOpened) && m_Dock.IsMenuOpen)
                {
                    m_Dock.SetMenuOpen(false);
                }
                m_MenuWasOpen = m_Dock.IsMenuOpen;
            }
            if (m_StyledVersion != KestrelStyle.Version)
            {
                ApplyStyle();
                m_PresentedRevision = -1;
            }
            HandleSpeedInput();
            HandleWorldClick(cursor, viewport);
            HandlePanelInput(PollLiftShortcut(cursor, viewport));

            // Rebuild the strings only when the view or the UI's own state changed:
            // formatting every tick allocated a dozen strings per tick for nothing.
            int shown = (ShowDate ? 1 : 0) | (ShowWeather ? 2 : 0) | (ShowMoney ? 4 : 0) | (ShowGuests ? 8 : 0) | (ShowRating ? 16 : 0);
            var uiState = (m_SelectedLift, m_SelectedBuilding, m_ShowDetail, shown, m_Feed.DismissedCount);
            if (m_View.Revision != m_PresentedRevision || !uiState.Equals(m_PresentedUiState) || m_Advance.Revision != m_PresentedAdvance)
            {
                m_PresentedRevision = m_View.Revision;
                m_PresentedUiState = uiState;
                m_PresentedAdvance = m_Advance.Revision;
                Present();
            }
        }

        /// <summary>True when the pointer is over a HUD widget, so a world click
        /// there neither places a building nor selects a lift.</summary>
        public bool IsPointerOverHud(Vector2 cursor, Vector2 viewport)
        {
            FindDock();
            if (m_Dock != null && m_Dock.IsPointerOver(cursor, viewport))
                return true;
            if (CanvasRect.Contains(m_Bar, cursor, viewport, s_Reference) ||
                CanvasRect.Contains(m_Speed, cursor, viewport, s_Reference))
                return true;
            if (m_AdvanceDialog != null && m_Advance.IsOpen && CanvasRect.Contains(m_AdvanceDialog, cursor, viewport, s_Reference))
                return true;
            if (m_Research != null && m_Research.Contains(cursor, viewport))
                return true;
            if (m_Theme != null && m_Theme.Contains(cursor, viewport))
                return true;
            if (m_LiftPanel != null && m_Visibility.IsShown(m_LiftPanel) &&
                CanvasRect.Contains(m_LiftPanel, cursor, viewport, s_Reference))
                return true;
            return m_ShownFeedRows > 0 &&
                   CanvasRect.Contains(m_FeedRoot, cursor, viewport, s_Reference) &&
                   IsOverVisibleFeedRow(cursor, viewport);
        }

        private bool IsOverVisibleFeedRow(Vector2 cursor, Vector2 viewport)
        {
            // The feed's rect spans all rows; only rows with a notification are there.
            float scale = CanvasRect.Scale(viewport, s_Reference);
            var feedRect = m_FeedRoot.GetComponent<UIRectTransformComponent>();
            float rowsBottom = feedRect.AnchoredPosition.Y + m_ShownFeedRows * KestrelStyle.FeedRowHeight;
            return cursor.Y / scale < rowsBottom;
        }

        private void HandleSpeedInput()
        {
            bool enabled = m_View.ClockAvailable && !(m_BuildMode?.NamingOwnsTick(m_UpdateCount) ?? false);
            // "Just pressed" is relative to this script's previous tick, so a tap
            // that starts and ends between two simulation steps still counts once.
            if (enabled && Input.IsKeyJustPressed(KeyCode.Space))
                SpeedControl.TogglePause(m_View, m_Commands);
            if (enabled && (Input.IsKeyJustPressed(KeyCode.Minus) || Input.IsKeyJustPressed(KeyCode.KPSubtract)))
                SpeedControl.Step(m_View, m_Commands, -1);
            if (enabled && (Input.IsKeyJustPressed(KeyCode.Equal) || Input.IsKeyJustPressed(KeyCode.KPAdd)))
                SpeedControl.Step(m_View, m_Commands, +1);

            for (int i = 0; i < SpeedButtons; ++i)
            {
                if (m_SpeedClicks[i].Poll(enabled))
                {
                    if (i == 0)
                        SpeedControl.TogglePause(m_View, m_Commands);
                    else
                        m_Commands.RequestSpeed((SimSpeed)i);
                }
            }
        }

        // The advance dialog: every click edits only the dialog's own state, and Go
        // sends one Kestrel.AdvanceTo command. A refusal comes back through the view.
        private void HandleAdvanceInput()
        {
            // A dialog the clock can no longer serve closes, so it neither swallows
            // Esc nor comes back by itself.
            if (m_Advance.IsOpen && !m_View.ClockAvailable)
                m_Advance.Close();
            if (m_AdvanceOpen.Poll() && m_View.ClockAvailable)
            {
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                else
                    m_Advance.Open(m_View);
            }
            // Every button is polled every frame, open or not: a click is a press
            // then a release seen in consecutive polls, so a skipped frame could
            // pair a press from before the dialog closed with a later hover.
            bool open = m_Advance.IsOpen;
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
            {
                if (m_AdvanceTargetClicks[i].Poll() && open)
                    m_Advance.Select((AdvanceTarget)i);
            }
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
            {
                if (m_AdvanceStopClicks[i].Poll() && open)
                    m_Advance.Toggle((ClockEvent)i);
            }
            for (int i = 0; i < DateButtons; ++i)
            {
                if (!m_AdvanceDateClicks[i].Poll() || !open)
                    continue;
                int step = i % 2 == 0 ? -1 : 1;
                m_Advance.StepDate(i / 2 == 0 ? step : 0, i / 2 == 1 ? step : 0, i / 2 == 2 ? step : 0);
            }
            bool go = m_AdvanceGo.Poll();
            bool cancel = m_AdvanceCancel.Poll();
            if (open && go)
                m_Advance.Submit(m_View, m_Commands);
            else if (open && cancel)
                m_Advance.Close();
        }

        // World picking selects a construction object. Keep that selection for
        // test/open/close, even while showing the registered segment's status.
        private ILiftView SelectedLift()
        {
            if (m_SelectedLift >= 0)
                return m_View.FindLift(m_SelectedLift);
            return LineFor(m_View, SelectedBuildingId);
        }

        internal static ILiftView LineFor(IResortStateView view, ulong building)
        {
            if (building != 0 && view.Lifts != null)
                foreach (ILiftView row in view.Lifts)
                    if (row is IOperatorCoverage coverage && coverage.ConstructionObject == building)
                        return row;
            return null;
        }

        // Match StrategyBuildMode's LiftBit even while the panel is closed.
        // Releasing the last Ctrl while holding L starts a new lift shortcut.
        private bool PollLiftShortcut(Vector2 cursor, Vector2 viewport)
        {
            if (m_BuildMode == null || viewport.X <= 0 || viewport.Y <= 0)
                return false;

            bool down = Input.IsKeyDown(KeyCode.L) &&
                        !Input.IsKeyDown(KeyCode.LeftControl) && !Input.IsKeyDown(KeyCode.RightControl);
            bool pressed = down && !m_LiftShortcutDown;
            m_LiftShortcutDown = down;
            return pressed && StrategyCamera.IsOverViewport(cursor, viewport);
        }

        private void HandleOperatorInput()
        {
            if (!m_ShowDetail || m_Advance.IsOpen || m_Research.IsOpen || m_Theme.IsOpen || m_Dock?.IsMenuOpen == true ||
                m_BuildMode?.NamingOwnsTick(m_UpdateCount) == true ||
                m_BuildMode?.IsToolActive == true || BuildToolWasActiveAtTickStart())
                return;

            KeyCode key;
            if (Input.IsKeyJustPressed(KeyCode.Home))
                key = KeyCode.Home;
            else if (Input.IsKeyJustPressed(KeyCode.PageDown))
                key = KeyCode.PageDown;
            else if (Input.IsKeyJustPressed(KeyCode.PageUp))
                key = KeyCode.PageUp;
            else
                return;

            if (m_BuildMode == null || !ToolShortcutPressed())
                ApplyOperatorKey(SelectedLift(), key);
        }

        // The HUD can run before StrategyBuildMode.UpdateToolAndHistory has
        // activated the tool. Give its shortcuts priority in either order.
        private static bool ToolShortcutPressed()
        {
            if (Input.IsKeyJustPressed(KeyCode.T) || Input.IsKeyJustPressed(KeyCode.L))
                return true;
            for (int i = 0; i < BuildToolCatalog.ToolKeys; ++i)
                if (Input.IsKeyJustPressed((KeyCode)((int)KeyCode.D1 + i)))
                    return true;
            return false;
        }

        internal static bool ApplyOperatorKey(ILiftView lift, KeyCode key)
        {
            if (!(lift is IOperatorCoverage staff) || staff.FixtureStaffing)
                return false;

            // From automatic, one step down should affect the current pool even
            // on a one-lift mountain. The simulation owns the resulting assignments.
            uint limit = staff.OperatorLimit;
            uint next = key switch
            {
                KeyCode.Home => NativeLifts.Automatic,
                KeyCode.PageDown => Math.Max(1u, limit == NativeLifts.Automatic ? staff.Hired : limit) - 1,
                KeyCode.PageUp when limit < NativeLifts.Automatic => limit + 1,
                _ => limit
            };
            return next != limit && NativeLifts.SetOperatorLimit(next).Accepted;
        }

        private void HandlePanelInput(bool liftShortcutPressed)
        {
            PollActions();
            if (m_LiftClose.Poll())
                Select(-1, 0);
            if (m_LiftDetails.Poll())
                m_ShowDetail = !m_ShowDetail;
            if (!liftShortcutPressed)
                HandleOperatorInput();

            // N opens what the newest notification is about, without the mouse.
            int keyed = !(m_BuildMode?.NamingOwnsTick(m_UpdateCount) ?? false) && Input.IsKeyJustPressed(KeyCode.N) && m_Feed.Visible.Count > 0 ? 0 : -1;
            for (int i = 0; i < FeedRows; ++i)
            {
                if ((!m_FeedClicks[i].Poll() && i != keyed) || i >= m_Feed.Visible.Count)
                    continue;
                ResortNotification notification = m_Feed.Visible[i];
                if (notification.SubjectLiftId >= 0)
                    Select(notification.SubjectLiftId, 0);
                m_Feed.Dismiss(notification.Id);
            }
        }

        // A tool cancelled by Escape still owns input for the rest of the tick,
        // whichever of the two scripts ran first.
        private bool BuildToolWasActiveAtTickStart()
        {
            if (m_BuildMode == null)
                return false;
            return m_BuildMode.UpdateCount == m_UpdateCount ? m_BuildMode.ToolActiveBeforeInput : m_BuildMode.IsToolActive;
        }

        private void HandleWorldClick(Vector2 cursor, Vector2 viewport)
        {
            bool left = Input.IsMouseButtonDown(0);
            bool over = StrategyCamera.IsOverViewport(cursor, viewport) && !IsPointerOverHud(cursor, viewport);
            if (left && !m_LeftWasDown)
            {
                m_PressPosition = cursor;
                m_PressStartedOverWorld = over;
            }
            else if (!left && m_LeftWasDown && m_PressStartedOverWorld && over && !(m_BuildMode?.IsToolActive ?? false))
            {
                float dx = cursor.X - m_PressPosition.X, dy = cursor.Y - m_PressPosition.Y;
                if (dx * dx + dy * dy <= ClickSlopPixels * ClickSlopPixels)
                    Pick(cursor, viewport);
            }
            m_LeftWasDown = left;
        }

        internal void SelectConstruction(ulong id) => Select(-1, id);

        private void Select(int liftId, ulong buildingId)
        {
            // Progressive disclosure (U-05): a newly selected thing opens on its summary.
            if (liftId >= 0 && m_View.FindLift(liftId) is IOperatorCoverage line &&
                line.ConstructionObject != 0 && m_View.FindBuilding(line.ConstructionObject) != null)
            {
                buildingId = line.ConstructionObject;
                liftId = -1;
            }
            if (liftId != m_SelectedLift || buildingId != m_SelectedBuilding)
                m_ShowDetail = false;
            m_SelectedLift = liftId;
            m_SelectedBuilding = buildingId;
        }

        // The nearest placed building under the cursor, in front of the terrain.
        // A click on empty ground clears the selection.
        private void Pick(Vector2 cursor, Vector2 viewport)
        {
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                return;
            float terrainDistance = Physics.Raycast(origin, direction, 40000, out RaycastHit hit) && hit.EntityID == m_Terrain?.ID
                ? hit.Distance
                : float.MaxValue;
            ulong bestBuilding = 0;
            float bestDistance = terrainDistance;
            Vector3 absoluteOrigin = origin + ConstructionCommands.WorldOrigin;
            foreach (IBuildingView building in m_View.Buildings)
            {
                // A trail's anchor and extents do not form a building box.
                // Its named row in Built selects it for lifecycle actions.
                if (m_BuildMode?.Construction.IsNamedTrail(building.Id) == true)
                    continue;
                if (RayBox(absoluteOrigin, direction, building.Center, building.Size, out float distance) && distance < bestDistance)
                {
                    bestDistance = distance;
                    bestBuilding = building.Id;
                }
            }
            if (bestBuilding == 0 && terrainDistance < float.MaxValue)
            {
                var absolute = hit.Position + ConstructionCommands.WorldOrigin;
                bestBuilding = InternalCalls.Trail_GetAt(ref absolute);
            }
            Select(-1, bestBuilding);
        }

        private static bool RayBox(Vector3 origin, Vector3 direction, Vector3 center, Vector3 size, out float distance)
        {
            // Slab test against an axis-aligned box, slightly padded so thin pylons stay clickable.
            float tMin = 0, tMax = float.MaxValue;
            float[] o = { origin.X, origin.Y, origin.Z };
            float[] d = { direction.X, direction.Y, direction.Z };
            float[] c = { center.X, center.Y, center.Z };
            float[] h = { size.X * 0.5f + 2, size.Y * 0.5f + 2, size.Z * 0.5f + 2 };
            distance = 0;
            for (int axis = 0; axis < 3; ++axis)
            {
                if (Math.Abs(d[axis]) < 1e-8f)
                {
                    if (o[axis] < c[axis] - h[axis] || o[axis] > c[axis] + h[axis])
                        return false;
                    continue;
                }
                float inv = 1.0f / d[axis];
                float t0 = (c[axis] - h[axis] - o[axis]) * inv;
                float t1 = (c[axis] + h[axis] - o[axis]) * inv;
                if (t0 > t1)
                {
                    float swap = t0;
                    t0 = t1;
                    t1 = swap;
                }
                tMin = Math.Max(tMin, t0);
                tMax = Math.Min(tMax, t1);
                if (tMin > tMax)
                    return false;
            }
            distance = tMin;
            return true;
        }

        private void Present()
        {
            HudIndicators shown = (ShowDate ? HudIndicators.Date : 0) | (ShowWeather ? HudIndicators.Weather : 0) |
                                  (ShowMoney ? HudIndicators.Money : 0) | (ShowGuests ? HudIndicators.Guests : 0) |
                                  (ShowRating ? HudIndicators.Rating : 0);
            SetText(m_Indicators, HudFormat.Indicators(m_View, shown));
            SetText(m_Clock, HudFormat.ClockState(m_View));

            int maxSpeed = (int)m_View.MaxSpeed;
            for (int i = 0; i < SpeedButtons; ++i)
                m_Visibility.SetShown(m_SpeedButtons[i], m_View.ClockAvailable && i <= maxSpeed);
            bool showMarker = m_View.ClockAvailable && (!m_View.Advancing || m_View.Speed != SimSpeed.Paused);
            m_Visibility.SetShown(m_SpeedMarker, showMarker);
            var marker = showMarker ? m_SpeedMarker?.GetComponent<UIRectTransformComponent>() : null;
            if (marker != null)
            {
                float x = KestrelStyle.SpeedMarkerX(m_View.Speed);
                if (Math.Abs(marker.AnchoredPosition.X - x) > 0.01f)
                    marker.AnchoredPosition = new Vector2(x, marker.AnchoredPosition.Y);
            }

            m_Visibility.SetShown(m_AdvanceButton, m_View.ClockAvailable);
            PresentFeed();
            PresentAdvance();
            PresentInfoPanel();
        }

        private void PresentAdvance()
        {
            bool open = m_Advance.IsOpen && m_View.ClockAvailable;
            m_Visibility.SetShown(m_AdvanceDialog, open);
            if (!open)
                return;
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
                SetText(Text($"Advance Target Label {i}"), m_Advance.TargetButtonText((AdvanceTarget)i));
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
                SetText(Text($"Advance Stop Label {i}"), m_Advance.StopButtonText((ClockEvent)i));
            SetText(Text("Advance Date"), m_Advance.ChosenDateText());
            SetText(Text("Advance Status"), m_Advance.StatusText(m_View));
        }

        private void PresentFeed()
        {
            m_Feed.Update(m_View.Notifications ?? Array.Empty<ResortNotification>());
            string refusal = HudFormat.CommandRefusals(m_View);
            var (lifts, notices) = HudFormat.ServiceAvailability(m_View);
            string feedback = ShowGuests && m_View is NativeResort native ? native.GuestFeedback : null;
            int liftRow = m_Feed.Visible.Count + (refusal == null ? 0 : 1);
            int noticeRow = liftRow + 1 + (feedback == null ? 0 : 1);
            m_ShownFeedRows = Math.Min(FeedRows, noticeRow + (notices == null ? 0 : 1));
            for (int i = 0; i < FeedRows; ++i)
            {
                m_Visibility.SetShown(m_FeedRows[i], i < m_ShownFeedRows);
                if (i >= m_ShownFeedRows)
                    continue;
                bool isNotification = i < m_Feed.Visible.Count;
                var button = m_FeedRows[i]?.GetComponent<UIButtonComponent>();
                if (button != null)
                    button.Interactable = isNotification;
                ResortNotification notification = isNotification ? m_Feed.Visible[i] : null;
                bool isRefusal = !isNotification && refusal != null && i == m_Feed.Visible.Count;
                StatusBadge badge = isNotification ? HudFormat.NotificationBadge(notification.Kind)
                    : isRefusal ? HudFormat.NotificationBadge(NotificationKind.Warning) : HudFormat.NotificationBadge(NotificationKind.Info);
                string line = i == liftRow ? lifts : i == noticeRow ? notices : feedback;
                SetText(m_FeedText[i], isNotification ? HudFormat.NotificationLine(notification) : isRefusal ? refusal : line);
                SetText(m_FeedGlyph[i], badge.Glyph);
                KestrelStyle.Panel(m_FeedBadge[i], KestrelStyle.Tone(badge.Tone));
                KestrelStyle.BadgeGlyphColor(m_FeedGlyph[i], badge.Tone);
            }
        }

        // The same tow has a construction record and an operating line. Keep the
        // record selected for commands while the expanded panel shows the line.
        internal static InfoPanelContent RoutePanel(IResortStateView view, IBuildingView row, bool isLift, bool expanded)
        {
            ILiftView line = expanded && isLift ? LineFor(view, row.Id) : null;
            uint link = InternalCalls.Construction_GetOperation(row.Id, out ulong remaining, out uint cause, out uint committed, out long testCost);
            return InfoPanel.ForRoute(row, isLift, link, remaining, (LiftCause)cause, committed != 0, testCost, line);
        }

        private void PresentInfoPanel()
        {
            ILiftView lift = m_SelectedLift >= 0 ? m_View.FindLift(m_SelectedLift) : null;
            IBuildingView building = m_SelectedBuilding != 0 ? m_View.FindBuilding(m_SelectedBuilding) : null;
            if (lift == null && building == null && (m_SelectedLift >= 0 || m_SelectedBuilding != 0))
                Select(-1, 0); // the selected thing is gone (an undone building): do not reopen on redo
            ShowActions(building);
            m_Visibility.SetShown(m_LiftPanel, lift != null || building != null);
            if (lift == null && building == null)
                return;

            InfoPanelContent content;
            if (building != null && m_BuildMode?.Construction.IsRouteAsset(building.Id) == true)
                content = RoutePanel(m_View, building, m_BuildMode.Construction.IsLift(building.Id), m_ShowDetail);
            else if ((lift ?? SelectedLift()) is ILiftView selected)
                content = InfoPanel.ForLift(selected);
            else
                content = InfoPanel.ForBuilding(building);
            SetText(m_LiftTitle, content.Title);
            SetText(m_LiftSubtitle, content.Subtitle);
            SetText(m_LiftSummary, content.Summary);
            SetText(m_LiftGlyph, content.Badge.Glyph);
            KestrelStyle.Panel(m_LiftBadge, KestrelStyle.Tone(content.Badge.Tone));
            KestrelStyle.BadgeGlyphColor(m_LiftGlyph, content.Badge.Tone);
            SetText(m_LiftDetailsLabel, m_ShowDetail ? "Hide details" : "Show details");
            m_Visibility.SetShown(m_LiftDetail, m_ShowDetail);
            if (m_ShowDetail)
                SetText(m_LiftDetailText, content.Detail);

            int detailLines = 1;
            if (m_ShowDetail)
                foreach (char c in content.Detail)
                    if (c == '\n')
                        ++detailLines;
            bool route = building != null && m_BuildMode?.Construction.IsRouteAsset(building.Id) == true;
            if (m_LiftDetailsRect != null)
                m_LiftDetailsRect.AnchoredPosition = new Vector2(KestrelStyle.PanelInset, route ? KestrelStyle.RouteDetailsY : KestrelStyle.DetailsY);
            float height = m_ShowDetail ? KestrelStyle.DetailTop + detailLines * KestrelStyle.DetailLineHeight :
                route ? KestrelStyle.RouteDetailsY + KestrelStyle.ActionHeight + KestrelStyle.PanelGap : KestrelStyle.LiftPanelCollapsedHeight;
            if (m_LiftPanelRect != null && Math.Abs(m_LiftPanelRect.SizeDelta.Y - height) > 0.01f)
                m_LiftPanelRect.SizeDelta = new Vector2(m_LiftPanelRect.SizeDelta.X, height);
        }

        /// <summary>Open or close the Theme switcher popover (for tests and tools).</summary>
        public void SetThemePanelOpen(bool open) => m_Theme?.SetOpen(open);

        /// <summary>True while the Theme switcher popover is open (for tests and visual evidence checks).</summary>
        public bool IsThemePanelOpen => m_Theme?.IsOpen ?? false;

        /// <summary>Select a theme option through ThemePanel with an optional preferences path override (for tests).</summary>
        internal bool SelectThemeOption(int index, string preferencesPath = null) =>
            m_Theme?.SelectOption(index, preferencesPath) ?? false;

        private void ApplyStyle()
        {
            m_StyledVersion = KestrelStyle.Version;
            KestrelStyle.Panel(m_Bar?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_Speed?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_LiftPanel?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_SpeedMarker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent);
            KestrelStyle.NumericLabel(m_Indicators);
            KestrelStyle.DisplayLabel(m_Clock);
            KestrelStyle.Heading(m_LiftTitle);
            KestrelStyle.Label(m_LiftSubtitle, muted: true);
            KestrelStyle.Label(m_LiftSummary);
            KestrelStyle.Label(m_LiftDetailText, muted: true);
            KestrelStyle.BadgeGlyph(m_LiftGlyph);
            KestrelStyle.Label(m_LiftDetailsLabel);
            KestrelStyle.MicroLabel(Text("HUD Keys"), muted: true);
            for (int i = 0; i < SpeedButtons; ++i)
            {
                KestrelStyle.Button(m_SpeedButtons[i]?.GetComponent<UIButtonComponent>());
                KestrelStyle.NumericLabel(Text($"Speed Label {i}"));
            }
            for (int i = 0; i < FeedRows; ++i)
            {
                KestrelStyle.Button(m_FeedRows[i]?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(m_FeedText[i]);
                KestrelStyle.BadgeGlyph(m_FeedGlyph[i]);
            }
            KestrelStyle.Button(FindEntityByName("Lift Close")?.GetComponent<UIButtonComponent>());
            KestrelStyle.Button(FindEntityByName("Lift Details Button")?.GetComponent<UIButtonComponent>());
            KestrelStyle.Label(Text("Lift Close Label"));

            KestrelStyle.Panel(m_AdvanceDialog?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            foreach (string name in new[] { "Advance Button", "Advance Go", "Advance Cancel" })
                KestrelStyle.Button(FindEntityByName(name)?.GetComponent<UIButtonComponent>());
            KestrelStyle.Heading(Text("Advance Title"), applySize: false);
            foreach (string name in new[] { "Advance Label", "Advance Date", "Advance Go Label", "Advance Cancel Label" })
                KestrelStyle.Label(Text(name));
            KestrelStyle.Label(Text("Advance Stops Title"), muted: true);
            KestrelStyle.Label(Text("Advance Status"), muted: true);
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
            {
                KestrelStyle.Button(FindEntityByName($"Advance Target {i}")?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(Text($"Advance Target Label {i}"));
            }
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
            {
                KestrelStyle.Button(FindEntityByName($"Advance Stop {i}")?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(Text($"Advance Stop Label {i}"));
            }
            for (int i = 0; i < DateButtons; ++i)
            {
                KestrelStyle.Button(FindEntityByName($"Advance Date Button {i}")?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(Text($"Advance Date Label {i}"));
            }

            foreach (var panel in new[] { m_PauseMenu, m_Notice, m_Hover })
                KestrelStyle.Panel(panel?.GetComponent<UIPanelComponent>(), KestrelStyle.SurfaceRaised);
            KestrelStyle.ActionLabel(m_NoticeText);
            KestrelStyle.ActionLabel(m_HoverText);
            KestrelStyle.ActionLabel(Text("Pause Title"));
            foreach (string name in new[] { "Resume", "Quit Game" })
            {
                KestrelStyle.Button(FindEntityByName(name)?.GetComponent<UIButtonComponent>());
                KestrelStyle.ActionLabel(Text(name + " Label"));
            }
            foreach (var pair in m_Actions)
            {
                KestrelStyle.Button(pair.Value.Button);
                KestrelStyle.ActionLabel(pair.Value.Label);
                if (pair.Value.Button != null && TryRouteActionTone(pair.Key, out BadgeTone tone))
                {
                    pair.Value.Button.NormalColor = KestrelStyle.Tone(tone);
                    pair.Value.Button.DisabledColor = KestrelStyle.Tone(tone) * KestrelStyle.DisabledIntensity;
                    StyleRouteActionLabel(pair.Key, pair.Value.Button, pair.Value.Label);
                }
            }

            m_Research?.ApplyStyle();
            m_Theme?.ApplyStyle();
        }

        private static bool TryRouteActionTone(string key, out BadgeTone tone)
        {
            if (key == "Close")
            {
                tone = BadgeTone.Alert;
                return true;
            }
            if (key == "Open")
            {
                tone = BadgeTone.Good;
                return true;
            }
            if (key == "Test")
            {
                tone = BadgeTone.Caution;
                return true;
            }
            tone = BadgeTone.Neutral;
            return false;
        }

        private static void StyleRouteActionLabel(string key, UIButtonComponent button, UITextComponent label)
        {
            if (label == null || !TryRouteActionTone(key, out BadgeTone tone))
                return;
            Vector4 fill = KestrelStyle.Tone(tone);
            Vector4 effectiveBg = button != null && !button.Interactable
                ? KestrelStyle.CompositeOver(fill * KestrelStyle.DisabledIntensity, KestrelStyle.Surface)
                : fill;
            KestrelStyle.BadgeGlyphColor(label, effectiveBg);
        }

        private void ConsumePausedClicks()
        {
            for (int i = 0; i < m_SpeedClicks.Length; ++i)
                m_SpeedClicks[i]?.Poll(false);
            for (int i = 0; i < m_FeedClicks.Length; ++i)
                m_FeedClicks[i]?.Poll(false);
            m_LiftClose?.Poll(false);
            m_LiftDetails?.Poll(false);
            m_AdvanceOpen?.Poll(false);
            m_AdvanceGo?.Poll(false);
            m_AdvanceCancel?.Poll(false);
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
                m_AdvanceTargetClicks[i]?.Poll(false);
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
                m_AdvanceStopClicks[i]?.Poll(false);
            for (int i = 0; i < m_AdvanceDateClicks.Length; ++i)
                m_AdvanceDateClicks[i]?.Poll(false);
            foreach (var pair in m_Actions)
                pair.Value.Click?.Poll(false);
            m_Research?.ConsumeClicks();
            m_Theme?.ConsumeClicks();
        }

        private UITextComponent Text(string name) => FindEntityByName(name)?.GetComponent<UITextComponent>();

        // Writing a text property re-uploads nothing by itself, but skipping equal
        // strings keeps the per-frame cost to a comparison.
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
