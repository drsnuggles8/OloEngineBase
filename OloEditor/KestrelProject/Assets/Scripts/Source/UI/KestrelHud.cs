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
        // canvas the top bar ends at 40 and the build dock starts at 300.
        private const float LiftPanelTop = 46;
        private const float LiftPanelCollapsedHeight = 160;
        // Expanded height: the detail text starts 158 units down and a 12-unit line
        // takes about 12.4 units; the panel ends just below its last line.
        private const float DetailTop = 162;
        private const float DetailLineHeight = 12.4f;
        private const float ClickSlopPixels = 5;
        private static readonly Vector2 s_Reference = new Vector2(1280, 720);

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
            var panelRect = m_LiftPanel?.GetComponent<UIRectTransformComponent>();
            if (panelRect != null)
                panelRect.AnchoredPosition = new Vector2(panelRect.AnchoredPosition.X, LiftPanelTop);
            m_LiftTitle = Text("Lift Title");
            m_LiftSubtitle = Text("Lift Subtitle");
            m_LiftSummary = Text("Lift Summary");
            m_LiftGlyph = Text("Lift Badge Glyph");
            m_LiftBadge = FindEntityByName("Lift Badge")?.GetComponent<UIPanelComponent>();
            m_LiftDetail = FindEntityByName("Lift Detail");
            m_LiftDetailText = m_LiftDetail?.GetComponent<UITextComponent>();
            m_LiftDetailsLabel = Text("Lift Details Label");
            m_LiftClose = new ButtonClick(FindEntityByName("Lift Close"));
            m_LiftDetails = new ButtonClick(FindEntityByName("Lift Details Button"));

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

            ApplyStyle();
            m_Visibility.SetShown(m_LiftPanel, false);
            m_Visibility.SetShown(m_AdvanceDialog, false);
        }

        private void OnUpdate(float dt)
        {
            if (m_BuildMode == null)
                m_BuildMode = FindEntityByName("Strategy Camera")?.As<StrategyBuildMode>();

            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();

            ++m_UpdateCount;
            m_Resort.Refresh();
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
            float rowsBottom = feedRect.AnchoredPosition.Y + m_ShownFeedRows * 34.0f;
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
            // Esc cancels a build tool first, then closes the advance dialog. The tool
            // state is the one from before this tick, so the answer does not depend
            // on which script ran first.
            bool escape = Input.IsKeyJustPressed(KeyCode.Escape) && !BuildToolWasActiveAtTickStart();
            if (escape && m_Theme.IsOpen)
            {
                m_Theme.Close();
                escape = false;
            }
            if (escape && m_Advance.IsOpen)
            {
                m_Advance.Close();
                escape = false;
            }
            if (m_LiftClose.Poll() || escape)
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
                float x = 6 + (int)m_View.Speed * 38 + 4;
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

            var rect = m_LiftPanel.GetComponent<UIRectTransformComponent>();
            int detailLines = content.Detail.Split('\n').Length;
            float height = m_ShowDetail ? DetailTop + detailLines * DetailLineHeight : LiftPanelCollapsedHeight;
            if (Math.Abs(rect.SizeDelta.Y - height) > 0.01f)
                rect.SizeDelta = new Vector2(rect.SizeDelta.X, height);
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

            m_Research?.ApplyStyle();
            m_Theme?.ApplyStyle();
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
