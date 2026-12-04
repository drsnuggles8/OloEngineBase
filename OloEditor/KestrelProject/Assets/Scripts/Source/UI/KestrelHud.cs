using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The KESTREL game UI (#1753): the HUD bar and speed controls, a lift info
    // panel opened by clicking a lift, and the notification feed. Widgets are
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
        private const float LiftPanelCollapsedHeight = 160;
        // Expanded height: the detail text starts 158 units down and a 12-unit line
        // takes about 12.4 units; the panel ends just below its last line.
        private const float DetailTop = 162;
        private const float DetailLineHeight = 12.4f;
        private const float ClickSlopPixels = 5;
        private static readonly Vector2 s_Reference = new Vector2(1280, 720);
        private static readonly Vector3 s_Down = new Vector3(0, -1, 0);

        private sealed class LiftGeometry
        {
            public int LiftId;
            public readonly List<Vector3> Centers = new List<Vector3>();
            public readonly List<Vector3> Sizes = new List<Vector3>();
        }

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly NotificationFeed m_Feed = new NotificationFeed(FeedRows);
        private readonly List<LiftGeometry> m_LiftGeometry = new List<LiftGeometry>();
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly ButtonClick[] m_SpeedClicks = new ButtonClick[SpeedButtons];
        private readonly Entity[] m_SpeedButtons = new Entity[SpeedButtons];
        private readonly ButtonClick[] m_FeedClicks = new ButtonClick[FeedRows];
        private readonly Entity[] m_FeedRows = new Entity[FeedRows];
        private readonly UITextComponent[] m_FeedText = new UITextComponent[FeedRows];
        private readonly UITextComponent[] m_FeedGlyph = new UITextComponent[FeedRows];
        private readonly UIPanelComponent[] m_FeedBadge = new UIPanelComponent[FeedRows];

        private PlaceholderResort m_Resort;
        private IResortStateView m_View;
        private IResortCommands m_Commands;
        private StrategyBuildMode m_BuildMode;
        private Entity m_Terrain;
        private Entity m_Bar, m_Speed, m_FeedRoot, m_LiftPanel, m_LiftDetail, m_SpeedMarker;
        private UITextComponent m_Indicators, m_Clock, m_LiftTitle, m_LiftSubtitle, m_LiftSummary, m_LiftDetailText,
                                m_LiftGlyph, m_LiftDetailsLabel;
        private UIPanelComponent m_LiftBadge;
        private ButtonClick m_LiftClose, m_LiftDetails;
        private int m_SelectedLift = -1;
        private ulong m_SelectedBuilding;
        private bool m_ShowDetail;
        private readonly SpeedControl m_SpeedControl = new SpeedControl();
        private int m_UpdateCount;
        private long m_PresentedRevision = -1;
        private (int Lift, ulong Building, bool Detail, int Shown, int Dismissed) m_PresentedUiState = (int.MinValue, 0, false, -1, -1);
        private bool m_LeftWasDown;
        private Vector2 m_PressPosition;
        private bool m_PressStartedOverWorld;

        /// <summary>The state view the UI reads; the placeholder until #1731 lands.</summary>
        public IResortStateView View => m_View;

        private void OnCreate()
        {
            m_Terrain = FindEntityByName("Prototype Massif");
            m_Resort = new PlaceholderResort(() => m_BuildMode?.Balance ?? 0,
                                             () => m_BuildMode?.PlacedBuildings() ?? Array.Empty<BuildingRecord>(),
                                             () => m_BuildMode?.PlacementVersion ?? 0);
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

            ApplyStyle();
            SpawnPlaceholderLifts();
            m_Visibility.SetShown(m_LiftPanel, false);
        }

        private void OnUpdate(float dt)
        {
            if (m_BuildMode == null)
                m_BuildMode = FindEntityByName("Strategy Camera")?.As<StrategyBuildMode>();

            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();

            ++m_UpdateCount;
            HandleSpeedInput();
            HandleWorldClick(cursor, viewport);
            HandlePanelInput();
            m_Resort.Advance(dt);

            // Rebuild the strings only when the view or the UI's own state changed:
            // formatting every tick allocated a dozen strings per tick for nothing.
            int shown = (ShowDate ? 1 : 0) | (ShowWeather ? 2 : 0) | (ShowMoney ? 4 : 0) | (ShowGuests ? 8 : 0) | (ShowRating ? 16 : 0);
            var uiState = (m_SelectedLift, m_SelectedBuilding, m_ShowDetail, shown, m_Feed.DismissedCount);
            if (m_View.Revision != m_PresentedRevision || !uiState.Equals(m_PresentedUiState))
            {
                m_PresentedRevision = m_View.Revision;
                m_PresentedUiState = uiState;
                Present();
            }
        }

        /// <summary>True when the pointer is over a HUD widget, so a world click
        /// there neither places a building nor selects a lift.</summary>
        public bool IsPointerOverHud(Vector2 cursor, Vector2 viewport)
        {
            if (CanvasRect.Contains(m_Bar, cursor, viewport, s_Reference) ||
                CanvasRect.Contains(m_Speed, cursor, viewport, s_Reference))
                return true;
            if (m_LiftPanel != null && m_Visibility.IsShown(m_LiftPanel) &&
                CanvasRect.Contains(m_LiftPanel, cursor, viewport, s_Reference))
                return true;
            return m_Feed.Visible.Count > 0 &&
                   CanvasRect.Contains(m_FeedRoot, cursor, viewport, s_Reference) &&
                   IsOverVisibleFeedRow(cursor, viewport);
        }

        private bool IsOverVisibleFeedRow(Vector2 cursor, Vector2 viewport)
        {
            // The feed's rect spans all rows; only rows with a notification are there.
            float scale = CanvasRect.Scale(viewport, s_Reference);
            var feedRect = m_FeedRoot.GetComponent<UIRectTransformComponent>();
            float rowsBottom = feedRect.AnchoredPosition.Y + m_Feed.Visible.Count * 34.0f;
            return cursor.Y / scale < rowsBottom;
        }

        private void HandleSpeedInput()
        {
            // "Just pressed" is relative to this script's previous tick, so a tap
            // that starts and ends between two simulation steps still counts once.
            m_SpeedControl.Observe(m_View);
            if (Input.IsKeyJustPressed(KeyCode.Space))
                m_SpeedControl.TogglePause(m_View, m_Commands);
            if (Input.IsKeyJustPressed(KeyCode.Minus) || Input.IsKeyJustPressed(KeyCode.KPSubtract))
                SpeedControl.Step(m_View, m_Commands, -1);
            if (Input.IsKeyJustPressed(KeyCode.Equal) || Input.IsKeyJustPressed(KeyCode.KPAdd))
                SpeedControl.Step(m_View, m_Commands, +1);

            for (int i = 0; i < SpeedButtons; ++i)
            {
                if (m_SpeedClicks[i].Poll())
                {
                    if (i == 0)
                        m_SpeedControl.TogglePause(m_View, m_Commands);
                    else
                        m_Commands.RequestSpeed((SimSpeed)i);
                }
            }
        }

        private void HandlePanelInput()
        {
            // Esc cancels a build tool first. The tool state is the one from before
            // this tick, so the answer does not depend on which script ran first.
            if (m_LiftClose.Poll() || (Input.IsKeyJustPressed(KeyCode.Escape) && !BuildToolHadEscape()))
                Select(-1, 0);
            if (m_LiftDetails.Poll())
                m_ShowDetail = !m_ShowDetail;

            // N opens what the newest notification is about, without the mouse.
            int keyed = Input.IsKeyJustPressed(KeyCode.N) && m_Feed.Visible.Count > 0 ? 0 : -1;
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

        // Esc belongs to an active build tool. The answer is the tool state from
        // before this tick's input, whichever of the two scripts ran first.
        private bool BuildToolHadEscape()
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

        private void Select(int liftId, ulong buildingId)
        {
            // Progressive disclosure (U-05): a newly selected thing opens on its summary.
            if (liftId != m_SelectedLift || buildingId != m_SelectedBuilding)
                m_ShowDetail = false;
            m_SelectedLift = liftId;
            m_SelectedBuilding = buildingId;
        }

        // The nearest lift or building under the cursor, in front of the terrain.
        // A click on empty ground clears the selection.
        private void Pick(Vector2 cursor, Vector2 viewport)
        {
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                return;
            float terrainDistance = Physics.Raycast(origin, direction, 40000, out RaycastHit hit) && hit.EntityID == m_Terrain?.ID
                ? hit.Distance
                : float.MaxValue;
            int bestLift = -1;
            ulong bestBuilding = 0;
            float bestDistance = terrainDistance;
            foreach (LiftGeometry lift in m_LiftGeometry)
            {
                for (int i = 0; i < lift.Centers.Count; ++i)
                {
                    if (RayBox(origin, direction, lift.Centers[i], lift.Sizes[i], out float distance) && distance < bestDistance)
                    {
                        bestDistance = distance;
                        bestLift = lift.LiftId;
                        bestBuilding = 0;
                    }
                }
            }
            foreach (IBuildingView building in m_View.Buildings)
            {
                if (RayBox(origin, direction, building.Center, building.Size, out float distance) && distance < bestDistance)
                {
                    bestDistance = distance;
                    bestBuilding = building.Id;
                    bestLift = -1;
                }
            }
            Select(bestLift, bestBuilding);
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
                m_Visibility.SetShown(m_SpeedButtons[i], i <= maxSpeed);
            var marker = m_SpeedMarker?.GetComponent<UIRectTransformComponent>();
            if (marker != null)
            {
                float x = 6 + (int)m_View.Speed * 38 + 4;
                if (Math.Abs(marker.AnchoredPosition.X - x) > 0.01f)
                    marker.AnchoredPosition = new Vector2(x, marker.AnchoredPosition.Y);
            }

            PresentFeed();
            PresentInfoPanel();
        }

        private void PresentFeed()
        {
            m_Feed.Update(m_View.Notifications);
            for (int i = 0; i < FeedRows; ++i)
            {
                bool has = i < m_Feed.Visible.Count;
                m_Visibility.SetShown(m_FeedRows[i], has);
                if (!has)
                    continue;
                ResortNotification notification = m_Feed.Visible[i];
                StatusBadge badge = HudFormat.NotificationBadge(notification.Kind);
                SetText(m_FeedText[i], HudFormat.NotificationLine(notification));
                SetText(m_FeedGlyph[i], badge.Glyph);
                KestrelStyle.Panel(m_FeedBadge[i], KestrelStyle.Tone(badge.Tone));
            }
        }

        private void PresentInfoPanel()
        {
            ILiftView lift = m_SelectedLift >= 0 ? m_View.FindLift(m_SelectedLift) : null;
            IBuildingView building = lift == null && m_SelectedBuilding != 0 ? m_View.FindBuilding(m_SelectedBuilding) : null;
            if (lift == null && building == null && (m_SelectedLift >= 0 || m_SelectedBuilding != 0))
                Select(-1, 0); // the selected thing is gone (an undone building): do not reopen on redo
            m_Visibility.SetShown(m_LiftPanel, lift != null || building != null);
            if (lift == null && building == null)
                return;

            InfoPanelContent content = lift != null ? InfoPanel.ForLift(lift) : InfoPanel.ForBuilding(building);
            SetText(m_LiftTitle, content.Title);
            SetText(m_LiftSubtitle, content.Subtitle);
            SetText(m_LiftSummary, content.Summary);
            SetText(m_LiftGlyph, content.Badge.Glyph);
            KestrelStyle.Panel(m_LiftBadge, KestrelStyle.Tone(content.Badge.Tone));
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

        private void ApplyStyle()
        {
            KestrelStyle.Panel(m_Bar?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_Speed?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_LiftPanel?.GetComponent<UIPanelComponent>(), KestrelStyle.Surface);
            KestrelStyle.Panel(m_SpeedMarker?.GetComponent<UIPanelComponent>(), KestrelStyle.Accent);
            KestrelStyle.Label(m_Indicators);
            KestrelStyle.Label(m_Clock);
            KestrelStyle.Label(m_LiftTitle);
            KestrelStyle.Label(m_LiftSubtitle, muted: true);
            KestrelStyle.Label(m_LiftSummary);
            KestrelStyle.Label(m_LiftDetailText, muted: true);
            KestrelStyle.Label(m_LiftGlyph);
            KestrelStyle.Label(m_LiftDetailsLabel);
            KestrelStyle.Label(Text("HUD Keys"), muted: true);
            for (int i = 0; i < SpeedButtons; ++i)
            {
                KestrelStyle.Button(m_SpeedButtons[i]?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(Text($"Speed Label {i}"));
            }
            for (int i = 0; i < FeedRows; ++i)
            {
                KestrelStyle.Button(m_FeedRows[i]?.GetComponent<UIButtonComponent>());
                KestrelStyle.Label(m_FeedText[i]);
                KestrelStyle.Label(m_FeedGlyph[i]);
            }
            KestrelStyle.Button(FindEntityByName("Lift Close")?.GetComponent<UIButtonComponent>());
            KestrelStyle.Button(FindEntityByName("Lift Details Button")?.GetComponent<UIButtonComponent>());
            KestrelStyle.Label(Text("Lift Close Label"));
        }

        private void SpawnPlaceholderLifts()
        {
            // Placeholder geometry so there is a lift to click until real lifts exist:
            // a valley station, pylons and a mountain station per lift, on the terrain.
            SpawnLift(PlaceholderResort.TBarId, new Vector2(-150, 120), new Vector2(-40, -150), new Vector3(9, 5, 7), 6);
            SpawnLift(PlaceholderResort.ChairId, new Vector2(90, 150), new Vector2(230, -170), new Vector3(12, 7, 9), 7);
        }

        private void SpawnLift(int liftId, Vector2 valley, Vector2 summit, Vector3 stationSize, int pylons)
        {
            var geometry = new LiftGeometry { LiftId = liftId };
            var stationColor = new Vector4(0.42f, 0.28f, 0.17f, 1);
            var pylonColor = new Vector4(0.35f, 0.37f, 0.4f, 1);
            AddBox(geometry, "Lift station", valley, stationSize, stationColor);
            for (int i = 1; i <= pylons; ++i)
            {
                float t = i / (float)(pylons + 1);
                var at = new Vector2(valley.X + (summit.X - valley.X) * t, valley.Y + (summit.Y - valley.Y) * t);
                AddBox(geometry, "Lift pylon", at, new Vector3(1.2f, 11, 1.2f), pylonColor);
            }
            AddBox(geometry, "Lift station", summit, stationSize * 0.8f, stationColor);
            m_LiftGeometry.Add(geometry);
        }

        private void AddBox(LiftGeometry geometry, string name, Vector2 xz, Vector3 size, Vector4 color)
        {
            float ground = Physics.Raycast(new Vector3(xz.X, 2000, xz.Y), s_Down, 2100, out RaycastHit hit) ? hit.Position.Y : 350;
            var center = new Vector3(xz.X, ground + size.Y * 0.5f - 0.5f, xz.Y);
            Scene.CreateBuildBox(name, center, size, color, runtimeOwned: true);
            geometry.Centers.Add(center);
            geometry.Sizes.Add(size);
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
