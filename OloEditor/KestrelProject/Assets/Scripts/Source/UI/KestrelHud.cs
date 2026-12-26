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
    public sealed partial class KestrelHud : Entity
    {
        // Configurable indicators (U-04), editable on the script component.
        public bool ShowDate = true;
        public bool ShowWeather = true;
        public bool ShowMoney = true;
        public bool ShowGuests = true;
        public bool ShowRating = true;

        private const int SpeedButtons = HudSpeed.Buttons;
        internal const int FeedRows = 4;
        private const int DateButtons = 6; // day, month, year: back and forward
        // "<" and ">", not "-" and "+": at the HUD's smallest scale a hyphen's one
        // thin stroke falls between pixels and the label reads "Day".
        private static readonly string[] s_DateButtonLabels = { "< Day", "Day >", "< Month", "Month >", "< Year", "Year >" };
        private const float ClickSlopPixels = 5;
        private static readonly Vector2 s_Reference = KestrelStyle.CanvasSize;

        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();
        private readonly NotificationFeed m_Feed = new NotificationFeed(FeedRows);
        private readonly ResortEvents m_Events = new ResortEvents(); // #2207
        private readonly Dictionary<ulong, string> m_LastText = new Dictionary<ulong, string>();
        private readonly ButtonClick[] m_SpeedClicks = new ButtonClick[SpeedButtons];
        private readonly ButtonClick[] m_FeedClicks = new ButtonClick[FeedRows];
        // By notification: a new one moves the rows down, also while the button is held on one.
        private readonly RowClicks<int> m_FeedPresses = new RowClicks<int>(FeedRows);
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
        private PanelFrame m_AdvanceFrame;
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
        private Entity m_Bar, m_FeedRoot, m_LiftPanel, m_LiftDetail;
        private ResearchPanel m_Research; // #1752
        private FinancePanel m_Finance; // #1866
        private ResortPanel m_ResortPanel; // #2207
        private GoalsCard m_Goals; // #2285
        // What an evidence stage shows instead of the game's own goals.
        private GoalsState? m_StagedGoals;
        private float? m_StagedLegendTop;
        private ProblemsPanel m_Problems; // #2095, #2177
        private ReputationPanel m_Reputation; // #1860
        // The player's theme setting as last seen: Settings can change it while the game is paused (#1759).
        private KestrelThemeId m_SettingsTheme;
        private uint m_SettingsRevision;
        private int m_StyledVersion = -1;
        private UITextComponent m_Indicators, m_LiftTitle, m_LiftSubtitle, m_LiftSummary, m_LiftDetailText,
                                m_LiftGlyph, m_LiftDetailsLabel;
        private UIPanelComponent m_LiftBadge;
        private ButtonClick m_LiftClose, m_LiftDetails;
        private Entity m_LiftCloseEntity, m_LiftDetailsButton;
        private Entity m_Notice, m_Hover;
        // The two buttons at the lower left (#2207).
        private Entity m_Undo, m_Redo;
        private UIImageComponent m_UndoIcon, m_RedoIcon;
        private ButtonClick m_UndoClick, m_RedoClick;
        private (bool Undo, bool Redo, int Style, int Layout, float Growth) m_PresentedUndo;
        private TooltipPointer m_Tooltips;
        private string m_Tooltip;
        private ulong m_HoverLift;
        private float m_LiftHoverAge, m_RunHoverAge;
        private UITextComponent m_NoticeText, m_HoverText;
        private float m_NoticeTime;
        private ulong m_Return, m_HoverId;
        private LiftQueueCard m_QueueCard; // #1861
        private string m_HoverGuests;
        private float m_HoverAge;
        private ulong m_ReturnLift;
        private long m_PresentedConstruction;
        private (bool Open, bool Finance) m_PresentedLeftPanel;
        private long m_ReturnVersion;
        private string m_ReturnLabel;
        private readonly Dictionary<ulong, ulong> m_Tests = new Dictionary<ulong, ulong>();
        private readonly List<ulong> m_Finished = new List<ulong>();
        private readonly Dictionary<string, (Entity Entity, ButtonClick Click, UIButtonComponent Button, UITextComponent Label)> m_Actions =
            new Dictionary<string, (Entity, ButtonClick, UIButtonComponent, UITextComponent)>();
        // The mockup panels (#2071): the segmented top bar, and the lift panel's header,
        // state tiles, status card, test progress and telemetry cards.
        private HudTopBar m_TopBar;
        private HudSpeed m_SpeedControls;
        private HudRail m_Rail;
        private readonly Dictionary<string, (UIImageComponent Lamp, UITextComponent Key)> m_ActionParts =
            new Dictionary<string, (UIImageComponent, UITextComponent)>();
        private const int LiftStats = 3;
        private readonly Entity[] m_LiftStat = new Entity[LiftStats];
        private readonly UITextComponent[] m_LiftStatTitle = new UITextComponent[LiftStats];
        private readonly UITextComponent[] m_LiftStatValue = new UITextComponent[LiftStats];
        private readonly UITextComponent[] m_LiftStatNote = new UITextComponent[LiftStats];
        private Entity m_LiftCard, m_LiftProgressEntity, m_LiftRule, m_LiftFooterRule, m_LiftBodyRule;
        private UIProgressBarComponent m_LiftProgress;
        private UITextComponent m_LiftEyebrow, m_LiftStateHeading;
        private BadgeTone m_LiftTone;

        internal void Notice(string text)
        {
            SetText(m_NoticeText, text);
            m_Visibility.SetShown(m_Notice, true);
            LayNotice();
            m_NoticeTime = 7;
        }

        internal void TestStarted(ulong id)
        {
            InternalCalls.Construction_GetOperation(id, out ulong remaining, out _, out _, out _);
            m_Tests[id] = m_View.Now + remaining;
        }

        /// <summary>How far a lift's test run has come, 0 to 1: the site's test duration (the span
        /// the run's end was set from) against the time left. Right after a load too.</summary>
        internal static float TestProgress(ulong remaining, uint duration)
        {
            if (duration == 0)
                return remaining == 0 ? 1 : 0;
            return Math.Max(0, Math.Min(1, 1 - (float)remaining / duration));
        }

        private void UpdateTests(float dt)
        {
            if (m_NoticeTime > 0 && !InterfaceState.Hidden && (m_NoticeTime -= dt) <= 0)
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
                bool passed = row?.Lifecycle == BuildingLifecycle.TestRun || row?.Lifecycle == BuildingLifecycle.Open;
                m_Events.Add(m_View.Date, passed ? NotificationKind.Info : NotificationKind.Warning,
                             passed ? $"Lift #{test.Key} passed its test{(row.Lifecycle == BuildingLifecycle.TestRun ? ": open it for guests" : "")}" : $"Lift #{test.Key}: the test stopped, start a new one", building: row?.Id ?? 0);
                m_PresentedRevision = -1;
            }
            foreach (var id in m_Finished)
                m_Tests.Remove(id);
        }

        private void BindActions()
        {
            m_Notice = FindEntityByName("Route Notice");
            m_NoticeText = Text("Route Notice Text");
            m_Undo = FindEntityByName("Undo Button");
            m_Redo = FindEntityByName("Redo Button");
            m_UndoIcon = FindEntityByName("Undo Button Icon")?.GetComponent<UIImageComponent>();
            m_RedoIcon = FindEntityByName("Redo Button Icon")?.GetComponent<UIImageComponent>();
            m_UndoClick = new ButtonClick(m_Undo);
            m_RedoClick = new ButtonClick(m_Redo);
            m_Tooltips = new TooltipPointer(FindEntityByName);
            m_Hover = FindEntityByName("Run Hover");
            m_HoverText = Text("Run Hover Text");
            KestrelStyle.ActionLabel(m_NoticeText);
            KestrelStyle.ActionLabel(m_HoverText);
            foreach (var panel in new[] { m_Notice, m_Hover })
            {
                KestrelStyle.Panel(panel?.GetComponent<UIPanelComponent>(), KestrelStyle.SurfaceRaised);
                m_Visibility.SetShown(panel, false);
            }
            foreach (string key in new[] { "Close", "Test", "Open", "Return", "Edit", "Remove" })
            {
                string name = "Route " + key;
                var entity = FindEntityByName(name);
                var button = entity?.GetComponent<UIButtonComponent>();
                KestrelStyle.Button(button);
                var label = Text(name + " Label");
                KestrelStyle.ActionLabel(label);
                var click = new ButtonClick(entity);
                m_Actions.Add(key, (entity, click, button, label));
                m_ActionParts[key] = (FindEntityByName(name + " Lamp")?.GetComponent<UIImageComponent>(), Text(name + " Key"));
                StyleRouteAction(key, null);
            }
        }

        private void ShowActions(IBuildingView row)
        {
            bool route = row != null && m_BuildMode?.Construction.HasActions(row.Id) == true;
            bool building = route && m_BuildMode.Construction.IsBuilding(row.Id);
            bool grooming = route && m_BuildMode.Construction.Snow.HasOrder(row.Id);
            bool lift = route && m_BuildMode.Construction.IsLift(row.Id);
            // A ski school's two spare buttons set its price and its instructors (#1859).
            bool school = building && m_BuildMode.Construction.SkiSchool.Has(row.Id);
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
                    "Test" => lift || building,
                    "Return" => grooming || school || (lift && m_Return != 0),
                    "Edit" => school || (!lift && !building),
                    _ => true
                });
                m_Visibility.SetShown(action.Entity, visible);
                if (!visible || action.Button == null)
                    continue;
                action.Button.Interactable = key switch
                {
                    "Test" => closed,
                    "Open" => lift || building ? row.Lifecycle == BuildingLifecycle.TestRun && remaining == 0 : closed,
                    "Close" => !closed,
                    "Edit" => school || closed,
                    _ => true
                };
                StyleRouteAction(key, row);
                string label = key switch
                {
                    "Remove" => opened == 0 ? "Undo build" : "Demolish",
                    "Return" when school => m_BuildMode.Construction.SkiSchool.PriceLabel(),
                    "Edit" when school => m_BuildMode.Construction.SkiSchool.InstructorsLabel(row.Id),
                    "Return" => grooming ? m_BuildMode.Construction.Snow.OrderLabel(row.Id) : m_ReturnLabel,
                    "Edit" => closed ? "Edit piste" : "Close to edit",
                    "Close" when closed => "Closed",
                    "Open" when row.Lifecycle == BuildingLifecycle.Open => "Open",
                    "Open" when (lift || building) && closed => "Test first",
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
                if ((key == "Return" || key == "Edit") && m_BuildMode?.Construction.SkiSchool.Has(id) == true)
                {
                    m_BuildMode.RouteAction(key == "Return" ? "LessonPrice" : "Instructors", id);
                    break;
                }
                if (key == "Return")
                {
                    if (m_BuildMode?.Construction.Snow.HasOrder(id) == true)
                    {
                        m_BuildMode.RouteAction("Groom", id);
                        break;
                    }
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

        // The point on the mountain under the cursor, absolute metres.
        private bool TryGetGround(Vector2 cursor, Vector2 viewport, out Vector3 absolute)
        {
            absolute = Vector3.Zero;
            if (!StrategyCamera.IsOverViewport(cursor, viewport) || IsPointerOverHud(cursor, viewport) || viewport.X <= 0 || viewport.Y <= 0)
                return false;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) ||
                !Physics.Raycast(origin, direction, 40000, out RaycastHit hit) || hit.EntityID != m_Terrain?.ID)
                return false;
            absolute = hit.Position + ConstructionCommands.WorldOrigin;
            return true;
        }

        // The Guests overlay's numbers at the pointer (#1861): read ten times a second, since
        // each reading counts every guest, and moved with the pointer every frame.
        private bool UpdateGuestsHover(float dt, Vector2 cursor, Vector2 viewport)
        {
            if (m_Dock?.ActiveOverlay != MapOverlay.Guests)
            {
                m_HoverAge = 1;
                if (m_HoverGuests != null)
                    m_Visibility.SetShown(m_Hover, false);
                m_HoverGuests = null;
                return false;
            }
            m_HoverAge += dt;
            if (m_HoverAge >= 0.1f)
            {
                m_HoverAge = 0;
                m_HoverGuests = TryGetGround(cursor, viewport, out Vector3 at) ? InternalCalls.Overlay_GetTextAt((uint)MapOverlay.Guests, ref at) : null;
                m_Visibility.SetShown(m_Hover, m_HoverGuests != null);
                if (m_HoverGuests != null)
                    SetText(m_HoverText, m_HoverGuests);
            }
            if (m_HoverGuests != null)
                PlaceHover(cursor, viewport, KestrelStyle.HoverHeightTwoLines);
            return true;
        }

        private void PlaceHover(Vector2 cursor, Vector2 viewport, float height)
        {
            // The label's own size, at least the authored one: measured only when the words change.
            float scale = CanvasRect.Scale(viewport, s_Reference), drawn = UiText.Drawn;
            string words = m_HoverText?.Text ?? "";
            if (words != m_HoverMeasured || Math.Abs(drawn - m_HoverDrawn) > 0.01f || m_HoverStyle != KestrelStyle.Version)
            {
                m_HoverMeasured = words;
                m_HoverDrawn = drawn;
                m_HoverStyle = KestrelStyle.Version;
                float room = HudLayout.Canvas.X * 0.45f, most = Math.Max(KestrelStyle.HoverWidth, Math.Min(UiText.Width(m_HoverText) + 20, room));
                // The words keep clear of a rim, too.
                PartShape? frame = KestrelChrome.HasForm ? KestrelForms.Shape(KestrelStyle.Form, UiPart.Station) : (PartShape?)null;
                float rim = frame is PartShape cut ? KestrelChrome.Px(2 * cut.Rim + cut.Depth) : 0;
                m_HoverSize = new Vector2(most, UiText.Wrap(m_HoverText, most - 16) + 10 + rim);
            }
            var size = new Vector2(m_HoverSize.X, Math.Max(height, m_HoverSize.Y));
            m_Visibility.Place(m_HoverText?.Entity, new Vector2(8, 0), new Vector2(size.X - 16, size.Y));
            m_Visibility.Place(m_Hover, KestrelStyle.HoverPosition(cursor, viewport, scale, m_Dock?.LegendInset ?? Vector2.Zero, size.Y, size.X), size);
        }

        private string m_HoverMeasured;
        private float m_HoverDrawn;
        private int m_HoverStyle;
        private Vector2 m_HoverSize;

        // Under the readouts in the middle, as wide as its words need.
        private void LayNotice()
        {
            float width = Math.Min(Math.Max(428, UiText.Width(m_NoticeText) + 24), HudLayout.Canvas.X * 0.7f);
            float height = Math.Max(32, UiText.Wrap(m_NoticeText, width - 20) + 12);
            m_Visibility.Place(m_NoticeText?.Entity, new Vector2(10, 0), new Vector2(width - 20, height));
            m_Visibility.Place(m_Notice, new Vector2((HudLayout.Canvas.X - width) * 0.5f, HudLayout.LeftTop + 2), new Vector2(width, height));
        }

        private bool m_HoverTrail;

        // The piste being drawn (#2206): its numbers beside the pointer, and what is wrong with it at the place
        // where it is wrong.
        private bool UpdateTrailCard(Vector2 cursor, Vector2 viewport)
        {
            string card = m_BuildMode?.TrailCard;
            bool shown = !string.IsNullOrEmpty(card) && StrategyCamera.IsOverViewport(cursor, viewport) && !IsPointerOverHud(cursor, viewport);
            if (shown != m_HoverTrail)
            {
                m_HoverTrail = shown;
                m_HoverId = 0;
                m_Visibility.SetShown(m_Hover, shown);
            }
            if (!shown)
                return false;
            if (m_HoverText != null && m_HoverText.Text != card)
                SetText(m_HoverText, card);
            Vector2 at = m_BuildMode.TrailCardPlace is Vector3 place && TryGetScreen(place, viewport, out Vector2 pixel) ? pixel : cursor;
            PlaceHover(at, viewport, KestrelStyle.HoverHeight);
            return true;
        }

        // Where a place on the mountain is on the screen, from the rays the picture was drawn with.
        private static bool TryGetScreen(Vector3 absolute, Vector2 viewport, out Vector2 pixel)
        {
            pixel = default;
            if (!Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 0.5f), out Vector3 eye, out Vector3 ahead) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(1, 0.5f), out _, out Vector3 right) ||
                !Camera.RenderedScreenToWorldRay(new Vector2(0.5f, 1), out _, out Vector3 up))
                return false;
            Vector3 to = absolute + ConstructionCommands.WorldOrigin * -1 + eye * -1;
            float depth = Dot(to, ahead), depthRight = Dot(right, ahead), depthUp = Dot(up, ahead);
            if (depth < 1 || depthRight < 0.01f || depthUp < 0.01f)
                return false;
            // The half width and half height of the picture, one metre ahead.
            Vector3 x = right * (1 / depthRight) + ahead * -1, y = up * (1 / depthUp) + ahead * -1, offset = to * (1 / depth) + ahead * -1;
            float u = 0.5f + 0.5f * Dot(offset, x) / Dot(x, x), v = 0.5f + 0.5f * Dot(offset, y) / Dot(y, y);
            if (u < 0.02f || u > 0.98f || v < 0.02f || v > 0.98f)
                return false;
            pixel = new Vector2(u * viewport.X, (1 - v) * viewport.Y);
            return true;
        }

        private static float Dot(Vector3 a, Vector3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;

        // The card at the pointer: what a control does, then what the map shows there, then a lift.
        private void UpdateHover(float dt, Vector2 cursor, Vector2 viewport)
        {
            if (m_StagedHover != 0)
            {
                SetText(m_HoverText, HoverOf(m_StagedHover) ?? HeadOf(m_StagedHover, null));
                m_Visibility.SetShown(m_Hover, true);
                PlaceHover(HudLayout.Canvas * 0.5f, HudLayout.Canvas, KestrelStyle.HoverHeightTwoLines);
                return;
            }
            string tooltip = m_Tooltips.Update(dt, m_BuildMode?.LineTooltip(cursor, viewport), cursor, viewport);
            if (tooltip != null || m_Tooltip != null)
            {
                if (tooltip != m_Tooltip)
                {
                    m_Visibility.SetShown(m_Hover, tooltip != null);
                    if (tooltip != null)
                        SetText(m_HoverText, tooltip);
                    // Whatever else was there starts again once the pointer is back on the mountain.
                    m_HoverGuests = null;
                    m_HoverTrail = false;
                    m_HoverAge = 1;
                    m_HoverId = m_HoverLift = 0;
                }
                m_Tooltip = tooltip;
                if (tooltip != null)
                    PlaceHover(cursor, viewport, KestrelStyle.HoverHeight);
                return;
            }
            UpdateMapHover(dt, cursor, viewport);
            UpdateLiftHover(dt, cursor, viewport);
        }

        // The thing an evidence stage points at, as if the pointer were over it in the middle of the picture.
        private ulong m_StagedHover;

        // Who somebody is and what they are doing (#2284); else a lift's name, queue and state, and why anything else
        // does not work (#2177), where no overlay speaks for the place. Ten times a second: the pointer's ray is tried
        // against everybody and everything built.
        private void UpdateLiftHover(float dt, Vector2 cursor, Vector2 viewport)
        {
            m_LiftHoverAge += dt;
            // The Guests overlay names the lifts itself.
            bool taken = m_HoverId != 0 || m_HoverGuests != null || m_HoverTrail;
            bool free = !taken && m_Dock?.ActiveOverlay != MapOverlay.Guests && m_BuildMode?.IsToolActive != true;
            if (!free || m_LiftHoverAge >= 0.1f)
            {
                m_LiftHoverAge = 0;
                ulong lift = 0;
                bool onMountain = free && viewport.X > 0 && viewport.Y > 0 && StrategyCamera.IsOverViewport(cursor, viewport) && !IsPointerOverHud(cursor, viewport);
                if (onMountain && PersonAt(cursor, viewport) is string person)
                {
                    lift = PersonHover;
                    if (m_HoverText?.Text != person)
                        SetText(m_HoverText, person);
                }
                else if (onMountain && ThingAt(cursor, viewport) is ulong picked && HoverOf(picked) is string words)
                {
                    lift = picked;
                    if (m_HoverText?.Text != words)
                        SetText(m_HoverText, words);
                }
                if ((lift != 0) != (m_HoverLift != 0) && !taken)
                    m_Visibility.SetShown(m_Hover, lift != 0);
                m_HoverLift = lift;
            }
            if (m_HoverLift != 0)
                PlaceHover(cursor, viewport, KestrelStyle.HoverHeightTwoLines);
        }

        // In m_HoverLift's place while the card is about a person: no record has this number.
        private const ulong PersonHover = ulong.MaxValue;

        // Who is under the cursor, in front of the terrain and of every house, or null. A lift's symbol is drawn over
        // everybody.
        private string PersonAt(Vector2 cursor, Vector2 viewport)
        {
            if (InternalCalls.Lift_GetSymbolAt(cursor.X / viewport.X, cursor.Y / viewport.Y) != 0)
                return null;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                return null;
            // The ray may meet the snow at their feet a little before it passes them.
            float farthest = Physics.Raycast(origin, direction, 40000, out RaycastHit hit) ? hit.Distance + 1 : float.MaxValue;
            Vector3 absoluteOrigin = origin + ConstructionCommands.WorldOrigin;
            HouseAlong(absoluteOrigin, direction, ref farthest, out _);
            return InternalCalls.People_GetTextAlong(ref absoluteOrigin, ref direction, farthest);
        }

        // What a click would select, or null: a placed thing, else the piste on the ground there.
        private ulong? ThingAt(Vector2 cursor, Vector2 viewport)
        {
            if (PickBuilding(cursor, viewport, out RaycastHit hit, out bool onTerrain) is ulong placed)
                return placed;
            if (!onTerrain)
                return null;
            Vector3 absolute = hit.Position + ConstructionCommands.WorldOrigin;
            ulong piste = InternalCalls.Trail_GetAt(ref absolute);
            return piste != 0 ? piste : (ulong?)null;
        }

        // Null for a thing without a queue that works.
        private string HoverOf(ulong id)
        {
            IReadOnlyList<ResortProblem> about = m_Resort.About(id);
            return LineFor(m_View, id) is ILiftView line ? HudFormat.LiftHover(line, ProblemList.PanelCause(about)) : ProblemList.Hover(HeadOf(id, about), about);
        }

        // The first line of the card: its name and its state, as a lift's (HudFormat.LiftHover).
        private string HeadOf(ulong id, IReadOnlyList<ResortProblem> about) => m_View.FindBuilding(id) is IBuildingView row
            ? HudFormat.ThingHead(row, about, m_BuildMode?.Construction.Snow.IsClosedForSnow(row) == true, m_BuildMode?.Construction.IsLift(id) == true)
            : $"Piste #{id}";

        private void UpdateMapHover(float dt, Vector2 cursor, Vector2 viewport)
        {
            if (UpdateGuestsHover(dt, cursor, viewport))
            {
                m_HoverId = 0;
                m_HoverTrail = false;
                return;
            }
            if (UpdateTrailCard(cursor, viewport))
                return;
            ulong id = 0;
            if (m_Dock?.ActiveOverlay == MapOverlay.RunDifficulty && TryGetGround(cursor, viewport, out Vector3 absolute))
                id = InternalCalls.Trail_GetAt(ref absolute);
            if (id == 0)
            {
                if (m_HoverId != 0)
                    m_Visibility.SetShown(m_Hover, false);
            }
            else
            {
                m_RunHoverAge += dt;
                if (id != m_HoverId || m_RunHoverAge >= 0.1f)
                {
                    m_RunHoverAge = 0;
                    m_Visibility.SetShown(m_Hover, true);
                    IReadOnlyList<ResortProblem> about = m_Resort.About(id);
                    string head = HeadOf(id, about), words = ProblemList.Hover(head, about) ?? head;
                    if (id != m_HoverId || m_HoverText?.Text != words)
                        SetText(m_HoverText, words);
                }
                PlaceHover(cursor, viewport, KestrelStyle.HoverHeight);
            }
            m_HoverId = id;
        }
        private int m_SelectedLift = -1;
        private ulong m_SelectedBuilding;
        private bool m_ShowDetail;
        private bool m_LiftShortcutDown;
        private int m_UpdateCount;
        private long m_PresentedRevision = -1, m_EventsAt = -1;
        private (int Lift, ulong Building, bool Detail, int Shown, int Dismissed, int TextScale, int Layout) m_PresentedUiState = (int.MinValue, 0, false, -1, -1, -1, -1);
        private bool m_LeftWasDown;
        private Vector2 m_PressPosition;
        private bool m_PressStartedOverWorld;
        private int m_ShownFeedRows;
        private float m_FeedHeight;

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
            KestrelMaterials.Bind(FindEntityByName);
            m_TopBar = new HudTopBar(FindEntityByName, m_Visibility);
            // The segmented bar replaces the one-line readout; the line stays filled for tools and tests.
            if (m_TopBar.IsBound)
                m_Visibility.SetShown(m_Indicators?.Entity, false);
            m_SpeedControls = new HudSpeed(FindEntityByName, m_Visibility);
            m_Rail = new HudRail(FindEntityByName, m_Visibility);
            for (int i = 0; i < SpeedButtons; ++i)
            {
                m_SpeedClicks[i] = new ButtonClick(FindEntityByName($"Speed Button {i}"));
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
            m_LiftFrame = new PanelFrame(FindEntityByName, m_Visibility, "Lift Panel");
            m_LiftTitle = Text("Lift Title");
            m_LiftSubtitle = Text("Lift Subtitle");
            m_LiftSummary = Text("Lift Summary");
            m_LiftGlyph = Text("Lift Badge Glyph");
            m_LiftBadge = FindEntityByName("Lift Badge")?.GetComponent<UIPanelComponent>();
            m_LiftDetail = FindEntityByName("Lift Detail");
            m_LiftDetailText = m_LiftDetail?.GetComponent<UITextComponent>();
            m_LiftDetailsLabel = Text("Lift Details Label");
            m_LiftEyebrow = Text("Lift Eyebrow");
            m_LiftStateHeading = Text("Lift State Heading");
            m_LiftCard = FindEntityByName("Lift Status Card");
            m_LiftProgressEntity = FindEntityByName("Lift Progress");
            m_LiftProgress = m_LiftProgressEntity?.GetComponent<UIProgressBarComponent>();
            m_LiftRule = FindEntityByName("Lift Rule");
            m_LiftFooterRule = FindEntityByName("Lift Footer Rule");
            m_LiftBodyRule = FindEntityByName("Lift Body Rule");
            for (int i = 0; i < LiftStats; ++i)
            {
                m_LiftStat[i] = FindEntityByName($"Lift Stat {i}");
                m_LiftStatTitle[i] = Text($"Lift Stat Title {i}");
                m_LiftStatValue[i] = Text($"Lift Stat Value {i}");
                m_LiftStatNote[i] = Text($"Lift Stat Note {i}");
            }
            m_QueueCard = new LiftQueueCard(FindEntityByName, m_Visibility);
            m_LiftCloseEntity = FindEntityByName("Lift Close");
            m_LiftClose = new ButtonClick(m_LiftCloseEntity);
            m_LiftCloseIcon = FindEntityByName("Lift Close Icon")?.GetComponent<UIImageComponent>();
            m_LiftDetailsButton = FindEntityByName("Lift Details Button");
            m_LiftDetails = new ButtonClick(m_LiftDetailsButton);

            m_AdvanceButton = FindEntityByName("Advance Button");
            m_AdvanceOpen = new ButtonClick(m_AdvanceButton);
            m_AdvanceDialog = FindEntityByName("Advance Dialog");
            m_AdvanceFrame = new PanelFrame(FindEntityByName, m_Visibility, "Advance Dialog");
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

            m_SettingsRevision = KestrelThemePreferences.Revision;
            m_SettingsTheme = KestrelStyle.LoadSavedTheme();

            m_Research = new ResearchPanel(FindEntityByName, () => m_View.ClockAvailable ? m_View.Date.Year : (int?)null, () => m_View.Money);
            m_Finance = new FinancePanel(FindEntityByName, () => m_View, () => m_Resort.Book);
            m_ResortPanel = new ResortPanel(FindEntityByName, () => ResortPanel.Read(m_View, m_Resort.Today, m_Resort.Patrol.StateLine(), m_Resort.Lessons));
            m_Problems = new ProblemsPanel(FindEntityByName, ShowProblem);
            m_Reputation = new ReputationPanel(FindEntityByName, m_Resort.Reputation, () => m_Dock?.ActiveOverlay ?? MapOverlay.None,
                                               map => m_Dock?.SetOverlay(map));

            m_Goals = new GoalsCard(FindEntityByName, m_Visibility);

            BindActions();
            ApplyStyle();
            m_Visibility.SetShown(m_LiftPanel, false);
            m_Visibility.SetShown(m_AdvanceDialog, false);
        }

        /// <summary>Puts the HUD in one of the visual evidence stages (#2071), closing everything else:
        /// 0 the mockup view (Build menu on Lifts and a selected lift), 1 Research with an overlay legend,
        /// 2 the resort's panel (#2207), 3 the Advance dialog, 4 a piste's night shift, 5 to 7 the finance panel's
        /// results, prices and loans, 8 the selected building's card, 9 the Guests overlay with a selected lift (#1861), 10 the same
        /// from strategy distance, 11 and 12 those two views without the overlay (their controls), 13 the
        /// list of problems (#2095), 14 the normal view with nothing open, 15 the feed with an event of each
        /// kind and 16 the same while a piste is drawn (#2207), 17 the snow depth map with its legend,
        /// 18 the rating panel (#1860), 19 the selected building's card with the camera close to the base area (#1859), 20 the same
        /// from its opening distance, 21 a first lift being planned away from where guests arrive
        /// (#2209), 22 its top station and price, 23 the same place out of the picture, 24 a busy, frosty first day in the feed,
        /// 25 the card at the pointer over the selected building (#2177),
        /// 30 to 33 the goals of a new game step by step (#2285), 34 the same folded up, 35 beside events and a tool, 36 beside the build menu,
        /// 37 over the selected lift's panel, 38 over the list of problems, 39 the last goal,
        /// 40 two goals where an overlay's legend leaves them no room.
        /// The pause menu is the app shell's (#1759). Presentation only.</summary>
        internal void SetVisualStage(int stage, ulong liftConstruction)
        {
            FindDock();
            m_Dock?.SetMenuOpen(false);
            m_Dock?.SetOverlay(MapOverlay.None);
            m_Research.Close();
            m_Finance.Close();
            m_ResortPanel.Close();
            m_Problems.Close();
            m_Reputation.Close();
            m_Advance.Close();
            // A paused HUD skips Present, which would park the dialog: park it now.
            m_Visibility.SetShown(m_AdvanceDialog, false);
            Select(-1, 0);
            m_BuildMode?.CancelTools();
            m_Events.Clear();
            m_StagedGoals = null;
            m_StagedLegendTop = null;
            if (m_StagedHover != 0)
                m_Visibility.SetShown(m_Hover, false);
            m_StagedHover = stage == 25 ? liftConstruction : 0;
            switch (stage)
            {
                case 0:
                    m_Dock?.SelectTab(BuildMenuTab.Lifts);
                    m_Dock?.SetMenuOpen(true);
                    if (liftConstruction != 0)
                        Select(-1, liftConstruction);
                    break;
                case 1:
                    m_Research.Open();
                    m_Dock?.SetOverlay(MapOverlay.Slope);
                    break;
                case 2:
                    m_ResortPanel.SetOpen(true);
                    break;
                case 15:
                case 16:
                    m_Events.Add(m_View.Date, NotificationKind.Info, $"Lift #{liftConstruction} passed its test", building: liftConstruction);
                    m_Events.Add(m_View.Date, NotificationKind.Warning, $"Lift #{liftConstruction}: 48 waiting, 14 min", building: liftConstruction);
                    m_Events.Add(m_View.Date, NotificationKind.Problem, $"Lift #{liftConstruction} has stopped", building: liftConstruction);
                    if (stage == 16)
                        m_BuildMode?.SelectTrail();
                    break;
                case 17:
                    m_Dock?.SetOverlay(MapOverlay.SnowDepth);
                    break;
                case 4:
                    Select(-1, liftConstruction);
                    m_ShowDetail = true;
                    break;
                case 3:
                    if (m_View.ClockAvailable)
                        m_Advance.Open(m_View);
                    break;
                case 5:
                case 6:
                case 7:
                    m_Finance.Open((FinancePanel.Tab)(stage - 5));
                    break;
                case 8:
                    Select(-1, liftConstruction);
                    break;
                case 13:
                    m_Problems.SetOpen(true);
                    break;
                case 18:
                    m_Reputation.Open();
                    break;
                case 9:
                case 10:
                case 11:
                case 12:
                    m_BuildMode?.ViewFrom(stage == 9 || stage == 11 ? StrategyBuildMode.OpeningDistance : 1200);
                    m_Dock?.SetOverlay(stage <= 10 ? MapOverlay.Guests : MapOverlay.None);
                    if (liftConstruction != 0)
                        Select(-1, liftConstruction);
                    break;
                case 19:
                case 20:
                    m_BuildMode?.ViewFrom(stage == 19 ? 110 : StrategyBuildMode.OpeningDistance);
                    Select(-1, liftConstruction);
                    m_ShowDetail = stage == 19;
                    break;
                case 24:
                    // A busy, frosty first day without a restaurant: all of it at once.
                    m_Events.Add(m_View.Date, NotificationKind.Warning, $"Lift #{liftConstruction}: 317 waiting, 38 min", building: liftConstruction);
                    m_Events.Add(m_View.Date, NotificationKind.Warning, ProblemList.Describe(ProblemText.DailyEvent, (uint)ReputationCause.Hunger), passes: true);
                    m_Events.Add(m_View.Date, NotificationKind.Warning, ProblemList.Describe(ProblemText.DailyEvent, (uint)ReputationCause.Cold), passes: true);
                    break;
                case 21:
                case 22:
                case 23:
                    m_BuildMode?.ViewFrom(StrategyBuildMode.OpeningDistance);
                    m_BuildMode?.PlanLift("kestrel.lift.rope_tow", new Vector2(0, -560), stage == 22 ? new Vector2(0, -740) : (Vector2?)null);
                    m_StagedGoals = new GoalsState(GoalStep.BuildLift);
                    if (stage == 23)
                        m_BuildMode?.LookBeside(900);
                    break;
                case 30:
                case 31:
                case 32:
                case 33:
                    m_StagedGoals = new GoalsState((GoalStep)(stage - 30), pisteOpen: true);
                    break;
                case 34:
                    m_StagedGoals = new GoalsState(GoalStep.OpenLiftAndPiste, pisteOpen: true, folded: true);
                    break;
                case 35:
                    m_StagedGoals = new GoalsState(GoalStep.OpenLiftAndPiste);
                    m_Events.Add(m_View.Date, NotificationKind.Info, $"Lift #{liftConstruction} passed its test", building: liftConstruction);
                    m_Events.Add(m_View.Date, NotificationKind.Warning, $"Lift #{liftConstruction}: 48 waiting, 14 min", building: liftConstruction);
                    m_BuildMode?.SelectTrail();
                    break;
                case 36:
                    m_StagedGoals = new GoalsState(GoalStep.OpenLiftAndPiste);
                    m_Dock?.SelectTab(BuildMenuTab.Lifts);
                    m_Dock?.SetMenuOpen(true);
                    break;
                case 40:
                    m_StagedGoals = new GoalsState(GoalStep.OpenLiftAndPiste);
                    m_StagedLegendTop = 0;
                    break;
                case 39:
                    m_StagedGoals = new GoalsState(GoalStep.FeedGuests);
                    break;
                case 37:
                case 38:
                    m_StagedGoals = new GoalsState(GoalStep.OpenLiftAndPiste, pisteOpen: true);
                    if (stage == 37)
                        Select(-1, liftConstruction);
                    else
                        m_Problems.SetOpen(true);
                    break;
            }
            // The panels were opened here, not by a click: do not let the next tick treat them as new.
            m_MenuWasOpen = m_Dock?.IsMenuOpen ?? false;
            m_PanelIsNewer = true;
            m_PresentedRevision = -1;
        }

        /// <summary>Points the camera at a place, for a visual evidence test.</summary>
        internal void LookAt(Vector3 place, float distance) => m_BuildMode?.LookAt(place, distance);

        /// <summary>Which panels are open, for the visual evidence test to check a stage before capturing it.</summary>
        internal bool ShowsGroomingOrder() =>
            m_BuildMode?.Construction.Snow.HasOrder(SelectedBuildingId) == true &&
            m_Actions.TryGetValue("Return", out var action) && m_Visibility.IsShown(action.Entity) &&
            action.Button?.Interactable == true && m_ShowDetail;

        internal string OpenPanels() =>
            $"menu={m_Dock?.IsMenuOpen} lift={m_Visibility.IsShown(m_LiftPanel)} research={m_Research.IsOpen} finance={(m_Finance.IsOpen ? m_Finance.ActiveTab.ToString() : "False")} resort={m_ResortPanel.IsOpen} " + (m_Problems.IsOpen ? "problems=True " : "") +
            $"advance={m_Advance.IsOpen && m_Visibility.IsShown(m_AdvanceDialog)} " +
            $"overlay={m_Dock?.ActiveOverlay}" + (m_Reputation.IsOpen ? " rating" : "") + (!m_Advance.IsOpen && m_Visibility.IsShown(m_AdvanceDialog) ? " advance-widget-left-shown" : "");

        private void OnUpdate(float dt)
        {
            if (m_BuildMode == null)
                m_BuildMode = FindEntityByName("Strategy Camera")?.As<StrategyBuildMode>();

            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();
            // What nobody sees takes no click and no key but the clock's, and no message runs out (#2347).
            bool hidden = InterfaceState.Hidden;

            ++m_UpdateCount;
            // A theme chosen in Settings (or anywhere else that changed the player's setting)
            // restyles the HUD; a theme set without the setting (the evidence stages) stays. One
            // number a frame; the theme is read only when it moved.
            uint revision = KestrelThemePreferences.Revision;
            if (revision != m_SettingsRevision)
            {
                m_SettingsRevision = revision;
                KestrelThemeId setting = KestrelThemePreferences.Load();
                if (setting != m_SettingsTheme)
                {
                    m_SettingsTheme = setting;
                    KestrelStyle.SetTheme(setting);
                }
            }
            m_Resort.Refresh();
            m_Resort.RefreshProblems(dt);
            UpdateTests(dt);
            FindDock();
            // Esc closes one thing at a time: the build menu, research, finance, the resort's panel, the rating, the advance dialog,
            // the problems, then the selection. A build tool cancels first (StrategyBuildMode), read from
            // before this tick so the answer does not depend on which script ran first. An
            // Esc that closes something here is consumed; one that closes nothing reaches
            // the app shell, which opens the pause menu (#1759, #2068).
            if (!hidden && Input.IsKeyJustPressed(KeyCode.Escape) && !BuildToolWasActiveAtTickStart())
            {
                bool closed = true;
                if (m_Dock?.IsMenuOpen == true)
                    m_Dock.SetMenuOpen(false);
                else if (m_Research.IsOpen)
                    m_Research.Close();
                else if (m_Finance.IsOpen)
                    m_Finance.Close();
                else if (m_ResortPanel.IsOpen)
                    m_ResortPanel.Close();
                else if (m_Reputation.IsOpen)
                    m_Reputation.Close();
                else if (m_Advance.IsOpen)
                    m_Advance.Close();
                else if (m_Problems.IsOpen)
                    m_Problems.Close();
                else if (m_SelectedLift >= 0 || m_SelectedBuilding != 0)
                    Select(-1, 0);
                else
                    closed = false;
                if (closed)
                    Input.ConsumeKeyPress(KeyCode.Escape);
            }
            if (!hidden)
                UpdateHover(dt, cursor, viewport);
            // One contextual panel at a time: opening research, finance, the resort's panel, the rating,
            // the advance dialog or the build menu (KestrelBuildDock) closes the others.
            bool advanceWasOpen = m_Advance.IsOpen;
            HandleAdvanceInput();
            bool advanceOpened = !advanceWasOpen && m_Advance.IsOpen;
            if (advanceOpened)
            {
                m_Problems.Close();
                m_Research.Close();
                m_Finance.Close();
                m_ResortPanel.Close();
                m_Reputation.Close();
            }
            bool researchOpened = m_Research.Update();
            if (researchOpened)
            {
                m_Problems.Close();
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Finance.Close();
                m_ResortPanel.Close();
                m_Reputation.Close();
            }
            bool financeOpened = m_Finance.Update();
            if (financeOpened)
            {
                m_Problems.Close();
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Research.Close();
                m_ResortPanel.Close();
                m_Reputation.Close();
            }
            bool ratingOpened = m_Reputation.Update();
            if (ratingOpened)
            {
                m_Problems.Close();
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Research.Close();
                m_Finance.Close();
                m_ResortPanel.Close();
            }
            bool resortOpened = m_ResortPanel.Update(m_View.Revision);
            if (resortOpened)
            {
                m_Problems.Close();
                if (m_Advance.IsOpen)
                    m_Advance.Close();
                m_Research.Close();
                m_Finance.Close();
                m_Reputation.Close();
            }
            // The list stands where the selection's panel does, so opening it lets go of the selection.
            bool problemsOpened = m_Problems.Update(m_View);
            if (problemsOpened)
            {
                m_Reputation.Close();
                Select(-1, 0);
                m_Research.Close();
                m_Finance.Close();
                m_ResortPanel.Close();
                m_Advance.Close();
            }
            else if (m_Problems.IsOpen && (m_SelectedLift >= 0 || m_SelectedBuilding != 0))
            {
                m_Problems.Close();
            }
            FindDock();
            if (m_Dock != null)
            {
                bool menuOpened = m_Dock.IsMenuOpen && !m_MenuWasOpen;
                if (menuOpened)
                {
                    Select(-1, 0);
                    m_Research.Close();
                    m_Finance.Close();
                    m_ResortPanel.Close();
                    m_Reputation.Close();
                    m_Advance.Close();
                    m_Problems.Close();
                }
                else if ((advanceOpened || researchOpened || financeOpened || resortOpened || ratingOpened || problemsOpened) && m_Dock.IsMenuOpen)
                {
                    m_Dock.SetMenuOpen(false);
                }
                m_PanelIsNewer |= menuOpened;
                m_MenuWasOpen = m_Dock.IsMenuOpen;
            }
            m_PanelIsNewer |= advanceOpened || researchOpened || financeOpened || resortOpened || ratingOpened;
            if (m_StyledVersion != KestrelStyle.Version)
            {
                ApplyStyle();
                m_PresentedRevision = -1;
            }
            HandleSpeedInput();
            HandleUndo();
            if (m_Goals.Clicked())
                m_Resort.FoldGoals(!m_Resort.Goals.Folded);
            HandleWorldClick(cursor, viewport);
            HandlePanelInput(PollLiftShortcut(cursor, viewport));
            m_LiftFrame.Update();
            m_AdvanceFrame.Update();
            HudLayout.Set(canvas: HudLayout.CanvasOf(viewport), text: UiText.Drawn);

            LayGoals();

            // Rebuild the strings only when the view or the UI's own state changed:
            // formatting every tick allocated a dozen strings per tick for nothing.
            int shown = (ShowDate ? 1 : 0) | (ShowWeather ? 2 : 0) | (ShowMoney ? 4 : 0) | (ShowGuests ? 8 : 0) | (ShowRating ? 16 : 0);
            // The player's UI text scale re-lays the top bar out, even while the clock is paused.
            int textScale = (int)Math.Round(KestrelChrome.RenderedFontSize(100.0f));
            // What happened since: from the views and the list of problems, each only when it changed.
            if (!hidden)
                m_Feed.Tick(dt);
            if (m_View.Revision != m_EventsAt)
            {
                m_EventsAt = m_View.Revision;
                m_Events.Update(m_View, m_Problems.Problems);
            }
            var uiState = (m_SelectedLift, m_SelectedBuilding, m_ShowDetail, shown, m_Feed.DismissedCount, textScale, HudLayout.Revision);
            // The build mode reads the grooming orders and the ski schools for itself, later in the frame than
            // the resort does: a click while the clock is paused shows only when this is watched too.
            long construction = m_BuildMode?.Construction.Version ?? 0;
            var leftPanel = (LeftPanelOpen(), m_Finance.IsOpen);
            if (!leftPanel.Equals(m_PresentedLeftPanel) || construction != m_PresentedConstruction || m_View.Revision != m_PresentedRevision || !uiState.Equals(m_PresentedUiState) || m_Advance.Revision != m_PresentedAdvance)
            {
                m_PresentedConstruction = construction;
                m_PresentedLeftPanel = leftPanel;
                m_PresentedRevision = m_View.Revision;
                m_PresentedUiState = uiState;
                m_PresentedAdvance = m_Advance.Revision;
                Present();
                // Presenting can move the edges the panels start from; what it settled on is what was shown.
                m_PresentedUiState = (uiState.m_SelectedLift, uiState.m_SelectedBuilding, uiState.m_ShowDetail, shown, m_Feed.DismissedCount, textScale, HudLayout.Revision);
            }
            LayEdges();
            ShareRoom();
        }

        // The tools, maps and the problems sign follow what is open and where the readouts end.
        private void LayEdges()
        {
            HudLayout.Set(barRight: m_TopBar.Right, barBottom: m_TopBar.Bottom);
            m_Rail.Update(new RailState(m_Dock?.IsMenuOpen == true, m_Finance.IsOpen, m_Research.IsOpen, m_ResortPanel.IsOpen, m_Problems.IsOpen,
                                        m_Dock?.ActiveOverlay ?? MapOverlay.None, m_Problems.Problems.Count, ProblemList.WorstOf(m_Problems.Problems)),
                          m_TopBar.Right, m_TopBar.Bottom, m_SpeedControls.Left, m_SpeedControls.Bottom, m_SpeedControls.SignTop);
        }

        /// <summary>Whether the wheel turns a panel under the pointer rather than the camera (#2097).</summary>
        internal bool TakesWheel(Vector2 cursor, Vector2 viewport) =>
            m_LiftFrame.TakesWheel(cursor, viewport) || m_AdvanceFrame.TakesWheel(cursor, viewport) || m_Problems.Frame.TakesWheel(cursor, viewport) ||
            m_Research.Frame.TakesWheel(cursor, viewport) || m_Finance.Frame.TakesWheel(cursor, viewport) || m_ResortPanel.Frame.TakesWheel(cursor, viewport) ||
            m_Dock?.TakesWheel(cursor, viewport) == true;

        /// <summary>Selects what a problem is about and turns the camera to it.</summary>
        private void ShowProblem(ResortProblem problem) => ShowPlace(problem.Lift, problem.Building);

        private void ShowPlace(int lift, ulong building)
        {
            Select(lift, building);
            IBuildingView place = m_View.FindBuilding(building != 0 ? building : m_SelectedBuilding);
            if (place != null)
                m_BuildMode?.LookAt(place.Center);
        }

        /// <summary>True when the pointer is over a HUD widget, so a world click
        /// there neither places a building nor selects a lift.</summary>
        public bool IsPointerOverHud(Vector2 cursor, Vector2 viewport)
        {
            FindDock();
            if (m_Dock != null && m_Dock.IsPointerOver(cursor, viewport))
                return true;
            if (CanvasRect.Contains(m_Bar, cursor, viewport, s_Reference) ||
                CanvasRect.Contains(m_SpeedControls.Panel, cursor, viewport, s_Reference))
                return true;
            if (m_Problems != null && m_Problems.Contains(cursor, viewport))
                return true;
            if (m_AdvanceDialog != null && m_Advance.IsOpen && CanvasRect.Contains(m_AdvanceDialog, cursor, viewport, s_Reference))
                return true;
            if (m_Research != null && m_Research.Contains(cursor, viewport))
                return true;
            if (m_Finance != null && m_Finance.Contains(cursor, viewport))
                return true;
            if (m_Reputation != null && m_Reputation.Contains(cursor, viewport))
                return true;
            if (m_ResortPanel != null && m_ResortPanel.Contains(cursor, viewport))
                return true;
            if (CanvasRect.Contains(m_Undo, cursor, viewport, s_Reference) || CanvasRect.Contains(m_Redo, cursor, viewport, s_Reference) ||
                m_BuildMode?.IsPointerOverLine(cursor, viewport) == true)
                return true;
            if (m_LiftPanel != null && m_Visibility.IsShown(m_LiftPanel) &&
                CanvasRect.Contains(m_LiftPanel, cursor, viewport, s_Reference))
                return true;
            if (m_Goals != null && m_Goals.Contains(cursor, viewport))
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
            float rowsBottom = feedRect.AnchoredPosition.Y + m_FeedHeight;
            return cursor.Y / scale < rowsBottom;
        }

        // Undo and redo, as Ctrl+Z and Ctrl+Y do them, in the lower left corner over the frame rate.
        private void HandleUndo()
        {
            int undo = (int)(m_BuildMode?.Construction.Undoable ?? 0), redo = (int)(m_BuildMode?.Construction.Redo ?? 0);
            if (m_UndoClick.Poll(undo > 0))
                m_BuildMode.UndoStep();
            if (m_RedoClick.Poll(redo > 0))
                m_BuildMode.RedoStep();
            var now = (undo > 0, redo > 0, KestrelStyle.Version, HudLayout.Revision, UiText.Growth);
            if (now.Equals(m_PresentedUndo))
                return;
            m_PresentedUndo = now;
            float side = KestrelStyle.UndoButton * UiText.Growth, icon = side * 0.62f, y = HudLayout.Canvas.Y - HudLayout.CornerBand - side;
            foreach (var (entity, image, name, on, x) in new[] { (m_Undo, m_UndoIcon, "undo", undo > 0, HudLayout.Margin), (m_Redo, m_RedoIcon, "redo", redo > 0, HudLayout.Margin + side + 4) })
            {
                var button = entity?.GetComponent<UIButtonComponent>();
                if (button == null)
                    continue;
                button.Interactable = on;
                KestrelChrome.IconButton(button);
                if (!KestrelChrome.HasForm)
                    button.NormalColor = button.DisabledColor = KestrelStyle.Surface;
                Vector4 ink = KestrelChrome.KnobInk;
                KestrelChrome.Icon(image, name, on ? ink : new Vector4(ink.X, ink.Y, ink.Z, 0.35f));
                m_Visibility.Place(entity, new Vector2(x, y), new Vector2(side, side));
                m_Visibility.Place(image?.Entity, new Vector2((side - icon) * 0.5f, (side - icon) * 0.5f), new Vector2(icon, icon));
            }
            HudLayout.Set(stripRight: HudLayout.Margin + 2 * side + 4, stripTop: y);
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
                SubmitAdvance();
            else if (open && cancel)
                m_Advance.Close();
            if (m_Advance.IsUnderWay && m_Advance.Follow(m_View, m_Commands, m_Resort.Runs.Snow) == AdvanceTarget.FirstRun)
                m_Events.Add(m_View.Date, NotificationKind.Info, AdvanceDialog.FirstRunNews(m_Resort.BestRun));
        }

        private void SubmitAdvance()
        {
            (bool opened, bool snow) = m_Resort.Runs;
            m_Advance.Submit(m_View, m_Commands, opened, snow);
        }

        /// <summary>The dialog opened, a target chosen and Go pressed, for a test that plays.</summary>
        internal void AdvanceTo(AdvanceTarget target)
        {
            m_Advance.Open(m_View);
            m_Advance.Select(target);
            SubmitAdvance();
        }

        // On the way to a target that takes several commands the clock stops for a frame between them.
        private string ClockState() => m_Advance.IsUnderWay ? "Advancing at maximum rate" : HudFormat.ClockState(m_View);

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

        // A lift's staffing controls are open.
        private bool OperatorKeysOpen =>
            !InterfaceState.Hidden && m_ShowDetail && !m_Advance.IsOpen && !m_Research.IsOpen && !m_Finance.IsOpen && !m_ResortPanel.IsOpen && !m_Reputation.IsOpen && !m_Problems.IsOpen &&
            m_Dock?.IsMenuOpen != true && m_BuildMode?.IsToolActive != true;

        /// <summary>Page Up and Page Down change the shown lift's operators, or the ski patrol from a piste's details, so the
        /// camera leaves them alone.</summary>
        internal bool TakesPageKeys => OperatorKeysOpen && (PatrolKeys ? m_Resort.Patrol.Available : SelectedLift() is IOperatorCoverage staff && !staff.FixtureStaffing);

        // A piste's details set its sweep and the ski patrol (#1857), a lift's the operators.
        private bool PatrolKeys => m_BuildMode?.Construction.IsNamedTrail(m_SelectedBuilding) == true;

        private void HandleOperatorInput()
        {
            if (!OperatorKeysOpen || m_BuildMode?.NamingOwnsTick(m_UpdateCount) == true || BuildToolWasActiveAtTickStart())
                return;

            KeyCode key;
            if (Input.IsKeyJustPressed(KeyCode.Home))
                key = KeyCode.Home;
            else if (Input.IsKeyJustPressed(KeyCode.PageDown))
                key = KeyCode.PageDown;
            else if (Input.IsKeyJustPressed(KeyCode.PageUp))
                key = KeyCode.PageUp;
            else if (Input.IsKeyJustPressed(KeyCode.O))
                key = KeyCode.O;
            else
                return;

            if (m_BuildMode != null && ToolShortcutPressed())
                return;
            if (PatrolKeys)
                m_Resort.Patrol.ApplyKey(m_SelectedBuilding, key);
            else if (key != KeyCode.O)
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
            bool keyed = !InterfaceState.Hidden && !(m_BuildMode?.NamingOwnsTick(m_UpdateCount) ?? false) && Input.IsKeyJustPressed(KeyCode.N);
            for (int i = 0; i < FeedRows; ++i)
            {
                int? shown = i < m_Feed.Visible.Count ? m_Feed.Visible[i].Id : (int?)null;
                int? opened = m_FeedPresses.Poll(i, m_FeedClicks[i], shown) ?? (keyed && i == 0 ? shown : null);
                if (opened is int id)
                    OpenNotification(id);
            }
        }

        // A row about several things stays until each of them was shown.
        private void OpenNotification(int id)
        {
            bool last = true;
            foreach (ResortNotification notification in m_Events.All)
            {
                if (notification.Id != id)
                    continue;
                if (notification.HasPlace)
                {
                    (int lift, ulong building) = notification.Visit(out last);
                    ShowPlace(lift, building);
                }
                break;
            }
            if (last)
                m_Feed.Dismiss(id);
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
            if (InterfaceState.Hidden)
            {
                m_PressStartedOverWorld = false;
                m_LeftWasDown = left;
                return;
            }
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

        // A lift by its native ID, as the Guests overlay names it.
        private void SelectLine(ulong line)
        {
            foreach (ILiftView row in m_View.Lifts ?? Array.Empty<ILiftView>())
            {
                if (row is ILiftQueueView queue && queue.LineId == line)
                {
                    Select(row.Id, 0);
                    return;
                }
            }
        }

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
            {
                m_ShowDetail = false;
                m_PanelIsNewer = false;
            }
            m_SelectedLift = liftId;
            m_SelectedBuilding = buildingId;
        }

        // Selects what is under the cursor. A click on empty ground clears the selection.
        private void Pick(Vector2 cursor, Vector2 viewport)
        {
            if (PickBuilding(cursor, viewport, out RaycastHit hit, out bool onTerrain) is ulong picked)
            {
                Select(-1, picked);
                return;
            }
            ulong bestBuilding = 0;
            if (onTerrain)
            {
                var absolute = hit.Position + ConstructionCommands.WorldOrigin;
                // With the Guests overlay on, a queue's mark opens its lift: from strategy
                // distance the station itself is a few pixels wide.
                ulong queue = m_Dock?.ActiveOverlay == MapOverlay.Guests ? InternalCalls.Overlay_GetLiftAt((uint)MapOverlay.Guests, ref absolute) : 0;
                if (queue != 0)
                {
                    SelectLine(queue);
                    return;
                }
                bestBuilding = InternalCalls.Trail_GetAt(ref absolute);
            }
            Select(-1, bestBuilding);
        }

        // The placed thing under the cursor, in front of the terrain: a lift's symbol first, which stands
        // over it. Null: none, and where the terrain was hit.
        private ulong? PickBuilding(Vector2 cursor, Vector2 viewport, out RaycastHit hit, out bool onTerrain)
        {
            hit = default;
            onTerrain = false;
            ulong symbol = InternalCalls.Lift_GetSymbolAt(cursor.X / viewport.X, cursor.Y / viewport.Y);
            if (symbol != 0)
                return symbol;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                return null;
            onTerrain = Physics.Raycast(origin, direction, 40000, out hit) && hit.EntityID == m_Terrain?.ID;
            float terrainDistance = onTerrain ? hit.Distance : float.MaxValue;
            // What hides something comes first, the nearest of it: houses, stations and towers. Then a rope, which
            // one sees through, then what lies on the ground.
            float solidAt = terrainDistance;
            Vector3 absoluteOrigin = origin + ConstructionCommands.WorldOrigin;
            ulong solid = HouseAlong(absoluteOrigin, direction, ref solidAt, out ulong ground);
            ulong lift = InternalCalls.Lift_GetAlong(ref absoluteOrigin, ref direction, solidAt, 0, out _);
            if (lift == 0 && solid == 0)
                lift = InternalCalls.Lift_GetAlong(ref absoluteOrigin, ref direction, terrainDistance, 1, out _);
            ulong best = lift != 0 ? lift : solid != 0 ? solid : ground;
            return best != 0 ? best : (ulong?)null;
        }

        // The nearest house the ray meets before `solidAt`, which becomes where, or 0; and the nearest earthworks
        // before it. Absolute metres.
        private ulong HouseAlong(Vector3 absoluteOrigin, Vector3 direction, ref float solidAt, out ulong ground)
        {
            ulong solid = 0;
            ground = 0;
            float groundAt = solidAt;
            foreach (IBuildingView building in m_View.Buildings)
            {
                // The published extents of a lift or a trail go round its whole line, across everything beside it.
                if (m_BuildMode?.Construction.IsLift(building.Id) == true || m_BuildMode?.Construction.IsNamedTrail(building.Id) == true)
                    continue;
                if (!RayBox(absoluteOrigin, direction, building.Center, building.Size, out float distance))
                    continue;
                if (m_BuildMode?.Construction.IsGroundWork(building.Id) == true)
                {
                    if (distance < groundAt)
                        (ground, groundAt) = (building.Id, distance);
                }
                else if (distance < solidAt)
                    (solid, solidAt) = (building.Id, distance);
            }
            return solid;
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
            m_SpeedControls.Present(m_View, ClockState(), m_Rail.SignWidth);
            m_TopBar.Present(m_View, shown, m_SpeedControls.Left - HudLayout.Margin - TopBarGap());
            // Words far past 300 % (a large minimum font size) can need more than their share of the row: the
            // readouts then take all of it, and the speeds the next one. In Alpine Enamel they do so above
            // 250 % as well, where the readouts beside the speeds would push the tools a third down the canvas.
            bool signs = KestrelStyle.Form == KestrelForm.Signs && UiText.Growth > 2.5f;
            if (m_TopBar.IsBound && (m_TopBar.Right > m_SpeedControls.Left || (signs && m_TopBar.Bottom > 0.3f * HudLayout.Canvas.Y)))
            {
                m_TopBar.Present(m_View, shown, HudLayout.Canvas.X - 2 * HudLayout.Margin);
                m_SpeedControls.Present(m_View, ClockState(), m_Rail.SignWidth, m_TopBar.Bottom + KestrelStyle.PanelGap);
            }
            m_Reputation?.FollowReadout(m_TopBar.RatingPosition, m_TopBar.RatingSize, ShowRating);
            LayEdges();
            PresentFeed();
            PresentAdvance();
            PresentInfoPanel();
        }

        // In Glacier Instrument Finance, Research and Resort stand between the readouts and the speeds
        // while the text is small enough for one row (the authored 745 of 1280 canvas units).
        private static float TopBarGap() => KestrelChrome.HasForm ? KestrelChrome.Px(16) : UiText.Growth < 1.35f ? 230 : 12;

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
            LayAdvance();
        }

        // In a form, or with large text, the dialog stands at the right edge, where the selection's panel does.
        private static bool AdvanceAtRight => KestrelChrome.HasForm || UiText.Growth >= 1.5f;

        // Targets and stop conditions in two columns, one where they do not fit; Go and Cancel in the foot.
        private void LayAdvance()
        {
            const float gap = 8;
            bool form = KestrelChrome.HasForm;
            float pad = form ? PanelFrame.Pad : 10, width = HudLayout.Grow(form ? 340 : 300, 0.5f), inner = width - 2 * pad;
            float head = m_AdvanceFrame.Head(width, null, Text("Advance Title"), null, null, Vector2.Zero);
            if (!form)
            {
                float title = UiText.Line(Text("Advance Title"), 18);
                m_Visibility.Place(Text("Advance Title")?.Entity, new Vector2(pad, 6), new Vector2(inner, title));
                head = title + 10;
            }
            float y = 0;
            float Grid(string button, string label, int count, float least, int columns)
            {
                float need = 0, line = 0;
                for (int i = 0; i < count; ++i)
                {
                    need = Math.Max(need, UiText.Width(Text($"{label} {i}")) + 12);
                    line = Math.Max(line, UiText.Line(Text($"{label} {i}")));
                }
                int fit = Math.Max(1, Math.Min(columns, (int)((inner + gap * 0.5f) / (need + gap * 0.5f))));
                float cell = (inner - gap * 0.5f * (fit - 1)) / fit, height = Math.Max(least, line + (form ? KestrelChrome.Px(12) : 4));
                for (int i = 0; i < count; ++i)
                {
                    m_Visibility.Place(FindEntityByName($"{button} {i}"), new Vector2(pad + i % fit * (cell + gap * 0.5f), y + i / fit * (height + 3)), new Vector2(cell, height));
                    SetRect(Text($"{label} {i}")?.Entity, columns > 2 ? 0 : 6, 0, columns > 2 ? cell : cell - 8, height);
                }
                return (count + fit - 1) / fit * (height + 3);
            }
            float Line(string name, float least)
            {
                float height = UiText.Wrap(Text(name), inner, least);
                m_Visibility.Place(FindEntityByName(name), new Vector2(pad, y), new Vector2(inner, height));
                return height;
            }
            y += Grid("Advance Target", "Advance Target Label", m_AdvanceTargetClicks.Length, 24, 2) + 2;
            y += Line("Advance Date", 18) + 2;
            y += Grid("Advance Date Button", "Advance Date Label", DateButtons, 22, 6) + 4;
            y += Line("Advance Stops Title", 16) + 2;
            y += Grid("Advance Stop", "Advance Stop Label", m_AdvanceStopClicks.Length, 20, 2);
            // The plan or its obstacle, and the two buttons, stay in view.
            var status = Text("Advance Status");
            float words = UiText.Wrap(status, inner, 16), act = Math.Max(24, UiText.Line(Text("Advance Go Label")) + (form ? KestrelChrome.Px(15) : 8));
            float foot = 4 + words + 5 + act + (form ? KestrelChrome.Px(22) : 8);
            // Else left of the status column, as authored; further left as the panel grows.
            bool atRight = AdvanceAtRight;
            float right = atRight ? HudLayout.Margin : Math.Min(444, Math.Max(HudLayout.Margin, HudLayout.Canvas.X - HudLayout.RailRight - HudLayout.Margin - width));
            float left = HudLayout.Canvas.X - right - width, upper = atRight ? HudLayout.TopAtRight(width) : HudLayout.RightTop, top = form ? upper : Math.Max(48, upper - 4);
            float at = atRight ? m_AdvanceFrame.FitAtRight(head, y, foot, top) : m_AdvanceFrame.Fit(head, y, foot, HudLayout.RoomAt(top, left, left + width));
            m_Visibility.Place(status?.Entity, new Vector2(pad, at + 4), new Vector2(inner, words));
            float half = (inner - gap) * 0.5f;
            foreach (var (name, x) in new[] { ("Advance Go", pad), ("Advance Cancel", pad + half + gap) })
            {
                m_Visibility.Place(FindEntityByName(name), new Vector2(x, at + 4 + words + 5), new Vector2(half, act));
                SetRect(Text(name + " Label")?.Entity, 0, 0, half, act);
            }
            m_AdvanceFrame.MoveTo(-right, top);
        }

        // Events only: what is so, and not what happened, stands in the resort's panel and the list of problems.
        private void PresentFeed()
        {
            m_Feed.Update(m_Events.All);
            m_ShownFeedRows = m_Feed.Visible.Count;
            for (int i = 0; i < FeedRows; ++i)
            {
                m_Visibility.SetShown(m_FeedRows[i], i < m_ShownFeedRows);
                if (i >= m_ShownFeedRows)
                    continue;
                ResortNotification notification = m_Feed.Visible[i];
                StatusBadge badge = HudFormat.NotificationBadge(notification.Kind);
                SetText(m_FeedText[i], HudFormat.NotificationLine(notification));
                SetText(m_FeedGlyph[i], badge.Glyph);
                KestrelStyle.Panel(m_FeedBadge[i], KestrelStyle.Tone(badge.Tone));
                KestrelStyle.BadgeGlyphColor(m_FeedGlyph[i], badge.Tone);
            }
            LayFeed();
        }

        // At the lower left, over the undo buttons and a tool's line, beside the tools; to the right of a panel
        // that stands there. Each row as tall as its words need, the newest on top. The rows that fit two fifths
        // of the canvas are shown; the others wait, all of them while the finance panel takes the whole height.
        private void LayFeed()
        {
            const float gap = 4;
            float g = UiText.Growth, most = HudLayout.Grow(KestrelChrome.HasForm ? 400 : 360, 0.6f), badge = 14 * g, textX = 5 + badge + 7;
            // As wide as the longest row, up to its limit.
            float want = 150 * g;
            for (int i = 0; i < m_ShownFeedRows; ++i)
                want = Math.Max(want, Math.Min(most, UiText.Width(m_FeedText[i]) + textX + 8));
            bool placed = HudLayout.PlaceFeed(want, Math.Min(want, 130 * g), LeftPanelOpen(), out float left, out float width, out float bottom) && !m_Finance.IsOpen;
            // What the menu needs at its least height stays the menu's; the messages that then do not fit wait.
            float ceiling = m_Dock?.IsMenuOpen == true ? Math.Max(HudLayout.LeftTop, m_Dock.MenuLeastBottom + KestrelStyle.PanelGap) : HudLayout.LeftTop;
            float tall = placed ? Math.Min(HudLayout.Canvas.Y * 0.4f, bottom - ceiling) : 0, y = 0;
            int rows = 0;
            for (; placed && rows < m_ShownFeedRows; ++rows)
            {
                int i = rows;
                float text = UiText.Wrap(m_FeedText[i], width - textX - 6), height = Math.Max(24, text + 6);
                if (y + height > tall)
                    break;
                m_Visibility.Place(m_FeedRows[i], new Vector2(0, y), new Vector2(width, height));
                SetRect(m_FeedBadge[i]?.Entity, 5, (height - badge) * 0.5f, badge, badge);
                SetRect(m_FeedGlyph[i]?.Entity, 0, 0, badge, badge);
                SetRect(m_FeedText[i]?.Entity, textX, 0, width - textX - 6, height);
                y += height + gap;
            }
            for (int i = rows; i < m_ShownFeedRows; ++i)
                m_Visibility.SetShown(m_FeedRows[i], false);
            m_ShownFeedRows = rows;
            m_FeedHeight = y;
            if (rows == 0)
            {
                HudLayout.Set(feedTop: HudLayout.Canvas.Y, feedLeft: HudLayout.Canvas.X, feedRight: HudLayout.Canvas.X);
                return;
            }
            float top = bottom - (y - gap);
            var rect = m_FeedRoot?.GetComponent<UIRectTransformComponent>();
            if (rect != null)
            {
                rect.AnchoredPosition = new Vector2(left + width - HudLayout.Canvas.X, top);
                rect.SizeDelta = new Vector2(width, Math.Max(24, y));
            }
            HudLayout.Set(feedTop: top, feedLeft: left, feedRight: left + width);
        }

        // The one place that says where the goals stand (#2285): at the right edge, under the speeds and the
        // problems sign. A panel that opens there starts below their title, and they fold up to it meanwhile.
        private void LayGoals()
        {
            GoalsState goals = m_StagedGoals ?? m_Resort.Goals;
            bool panel = m_SelectedLift >= 0 || m_SelectedBuilding != 0 || m_Problems.IsOpen || (m_Advance.IsOpen && AdvanceAtRight);
            float legend = m_StagedLegendTop ?? (m_Dock?.LegendFrame?.Box is Vector4 box && box.Z > 0 ? box.Y - KestrelStyle.PanelGap : HudLayout.Canvas.Y - HudLayout.Margin);
            var key = (goals, panel, legend, KestrelStyle.Version, HudLayout.Revision);
            if (key.Equals(m_LaidGoals))
                return;
            m_Goals.Set(goals, panel);
            float top = HudLayout.UnderSpeeds(m_Goals.Want), bottom = m_Goals.Lay(HudLayout.Canvas.X - HudLayout.Margin, top, legend - top);
            HudLayout.Set(goalsLine: goals.Goals.Count > 0 ? m_Goals.LineHeight + KestrelStyle.PanelGap : 0, goalsBottom: m_Goals.IsShown ? bottom : 0);
            m_LaidGoals = (goals, panel, legend, KestrelStyle.Version, HudLayout.Revision);
        }

        private (GoalsState Goals, bool Panel, float Legend, int Style, int Layout) m_LaidGoals;

        private bool LeftPanelOpen() => m_Dock?.IsMenuOpen == true || m_Research.IsOpen || m_Finance.IsOpen || m_ResortPanel.IsOpen || m_Reputation.IsOpen;

        // Whether the selection's panel or the one beside it was opened last.
        private bool m_PanelIsNewer;
        // What was open when the legend was last found covered, and for how many ticks since that changed.
        private (int Open, float Growth, float Width, float Height, MapOverlay Overlay) m_LegendKey;
        private int m_LegendTicks;
        private bool m_LegendCovered;

        // What is open shares the canvas (#2097). A panel that would cover the selection's closes, or the
        // selection's does when it was there first; the readout and the feed keep left of what stands at the
        // right edge; and the overlay legend stands under it, or waits where there is no room.
        private void ShareRoom()
        {
            Vector4 selection = m_LiftFrame.Box;
            bool Covers(PanelFrame frame) => selection.Z > 0 && frame != null && PanelFrame.Overlap(selection, frame.Box);
            bool menu = Covers(m_Dock?.MenuFrame), research = Covers(m_Research.Frame), finance = Covers(m_Finance.Frame), resort = Covers(m_ResortPanel.Frame), rating = Covers(m_Reputation.Frame), advance = Covers(m_AdvanceFrame);
            bool any = menu || research || finance || resort || rating || advance;
            if (m_PanelIsNewer && any)
            {
                Select(-1, 0);
            }
            else
            {
                if (menu)
                    m_Dock.SetMenuOpen(false);
                if (research)
                    m_Research.Close();
                if (finance)
                    m_Finance.Close();
                if (resort)
                    m_ResortPanel.Close();
                if (rating)
                    m_Reputation.Close();
                if (advance)
                    m_Advance.Close();
            }
            // Before this frame is drawn: neither is ever seen over the other.
            if (any)
            {
                PresentInfoPanel();
                PresentAdvance();
            }

            float edge = HudLayout.Canvas.X - HudLayout.Margin + KestrelStyle.PanelGap, above = 0;
            bool covered = false;
            int open = 0, bit = 1;
            float free = HudLayout.Canvas.Y - HudLayout.Margin - HudLayout.LegendLeast - KestrelStyle.PanelGap;
            void Weigh(PanelFrame frame, bool atRight)
            {
                Vector4 box = frame?.Box ?? Vector4.Zero;
                if (box.Z > 0)
                {
                    open |= bit;
                    if (atRight)
                        edge = Math.Min(edge, box.X);
                    if (HudLayout.LegendLeast > 0 && box.Z > HudLayout.LegendLeft)
                    {
                        above = Math.Max(above, box.W);
                        covered |= !atRight && box.W > free + 0.5f;
                    }
                }
                bit <<= 1;
            }
            Weigh(m_LiftFrame, true);
            Weigh(m_Problems.Frame, true);
            Weigh(m_AdvanceFrame, AdvanceAtRight);
            Weigh(m_Dock?.MenuFrame, false);
            Weigh(m_Research.Frame, false);
            Weigh(m_Finance.Frame, false);
            Weigh(m_ResortPanel.Frame, false);
            Weigh(m_Reputation.Frame, false);
            // A panel on the left can be shorter while the legend is away, so once it was in the way the
            // legend stays away until something opens, closes or changes its size, or it would blink.
            var key = (open, UiText.Growth, HudLayout.Canvas.X, HudLayout.Canvas.Y, m_Dock?.ActiveOverlay ?? MapOverlay.None);
            if (!key.Equals(m_LegendKey))
            {
                m_LegendKey = key;
                m_LegendTicks = 0;
            }
            m_LegendCovered = covered || (m_LegendCovered && m_LegendTicks > 4);
            m_LegendTicks = Math.Min(m_LegendTicks + 1, 1000);
            m_Dock?.LeaveRoomBelow(above, m_LegendCovered);
            Vector4 legend = m_Dock?.LegendFrame?.Box ?? Vector4.Zero;
            if (legend.Z > 0)
                edge = Math.Min(edge, legend.X);
            HudLayout.Set(freeRight: edge - KestrelStyle.PanelGap);
        }

        // The same tow has a construction record and an operating line. Keep the
        // record selected for commands while the expanded panel shows the line.
        internal static InfoPanelContent RoutePanel(IResortStateView view, IBuildingView row, bool isLift, bool expanded)
        {
            ILiftView line = expanded && isLift ? LineFor(view, row.Id) : null;
            InternalCalls.Construction_GetOperation(row.Id, out ulong remaining, out _, out uint committed, out long testCost);
            return InfoPanel.ForRoute(row, isLift, (view as IResortProblems)?.About(row.Id), remaining, committed != 0, testCost, line);
        }

        internal static string PanelEyebrow(bool route, bool isLift, bool line) =>
            route ? isLift ? "LIFT  ·  CONTROL" : "PISTE  ·  ROUTE" : line ? "LIFT  ·  TELEMETRY" : "BUILDING";

        /// <summary>The telemetry cards under a lift's status: riders, queue and the line itself.</summary>
        internal static (string Title, string Value, string Note) LiftStat(ILiftView line, int index) => index switch
        {
            0 => ("RIDERS", $"{HudFormat.Number(line.RidersPerHour)} / {HudFormat.Number(line.CapacityPerHour)}", "per hour"),
            1 => ("QUEUE", $"{HudFormat.Number(line.QueueLength)} skiers", $"wait {line.WaitMinutes} min"),
            _ => ("LINE", $"{HudFormat.Number(line.LengthM)} m", $"{HudFormat.Number(line.VerticalM)} m rise")
        };

        private static void SetRect(Entity entity, float x, float y, float width, float height)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            if (Math.Abs(rect.AnchoredPosition.X - x) > 0.01f || Math.Abs(rect.AnchoredPosition.Y - y) > 0.01f)
                rect.AnchoredPosition = new Vector2(x, y);
            if (Math.Abs(rect.SizeDelta.X - width) > 0.01f || Math.Abs(rect.SizeDelta.Y - height) > 0.01f)
                rect.SizeDelta = new Vector2(width, height);
        }

        /// <summary>Open or close the resort's panel (for tests and tools).</summary>
        internal void SetResortPanelOpen(bool open)
        {
            m_ResortPanel?.SetOpen(open);
            LayEdges();
        }

        private void ApplyStyle()
        {
            m_StyledVersion = KestrelStyle.Version;
            if (m_TopBar.IsBound)
                m_TopBar.ApplyStyle();
            else
                KestrelChrome.Card(m_Bar?.GetComponent<UIPanelComponent>());
            KestrelStyle.NumericLabel(m_Indicators);
            StyleInfoPanel();
            m_Goals.ApplyStyle();
            for (int i = 0; i < FeedRows; ++i)
            {
                KestrelChrome.Control(m_FeedRows[i]?.GetComponent<UIButtonComponent>());
                var row = m_FeedRows[i]?.GetComponent<UIButtonComponent>();
                if (row != null && KestrelChrome.HasForm)
                {
                    // A row that cannot be pressed is still read, so it keeps the plate's own colours.
                    PartPaint plate = KestrelChrome.Paint(UiPart.Station, UiPaint.Plain);
                    KestrelChrome.Dress(row, UiPart.Station, plate);
                    row.DisabledColor = plate.Fill;
                    row.BorderColor = plate.Rim;
                }
                else if (row != null)
                {
                    // Over snow the feed needs the panel's opacity, and its own shadow.
                    row.NormalColor = KestrelStyle.Surface;
                    row.DisabledColor = KestrelStyle.Surface;
                    row.ShadowBlur = KestrelChrome.Px(14);
                    row.ShadowOffset = new Vector2(0, KestrelChrome.Px(4));
                    row.ShadowColor = KestrelChrome.ShadowColor;
                    row.DisabledDashed = false;
                }
                KestrelChrome.Small(m_FeedText[i], muted: false);
                KestrelStyle.BadgeGlyph(m_FeedGlyph[i]);
                if (m_FeedGlyph[i] != null)
                    m_FeedGlyph[i].FontSize = KestrelChrome.MicroType;
                if (m_FeedBadge[i] != null)
                    m_FeedBadge[i].Pill = true;
            }
            KestrelStyle.Label(Text("Lift Close Label"));

            m_AdvanceFrame.ApplyStyle(UiPart.Title);
            foreach (string name in new[] { "Advance Go", "Advance Cancel" })
                KestrelChrome.Control(FindEntityByName(name)?.GetComponent<UIButtonComponent>());
            KestrelChrome.PlateTitle(Text("Advance Title"));
            foreach (string name in new[] { "Advance Date", "Advance Go Label", "Advance Cancel Label" })
                KestrelChrome.Body(Text(name));
            KestrelChrome.Caps(Text("Advance Stops Title"), accent: true);
            KestrelChrome.Small(Text("Advance Status"));
            for (int i = 0; i < m_AdvanceTargetClicks.Length; ++i)
            {
                KestrelChrome.Control(FindEntityByName($"Advance Target {i}")?.GetComponent<UIButtonComponent>());
                KestrelChrome.Body(Text($"Advance Target Label {i}"));
            }
            for (int i = 0; i < m_AdvanceStopClicks.Length; ++i)
            {
                KestrelChrome.Control(FindEntityByName($"Advance Stop {i}")?.GetComponent<UIButtonComponent>());
                KestrelChrome.Small(Text($"Advance Stop Label {i}"), muted: false);
            }
            for (int i = 0; i < DateButtons; ++i)
            {
                KestrelChrome.Control(FindEntityByName($"Advance Date Button {i}")?.GetComponent<UIButtonComponent>());
                KestrelChrome.Small(Text($"Advance Date Label {i}"), muted: false);
            }

            foreach (var panel in new[] { m_Notice, m_Hover })
            {
                if (KestrelChrome.HasForm)
                    KestrelChrome.Dress(panel?.GetComponent<UIPanelComponent>(), UiPart.Station, UiPaint.Plain);
                else
                    KestrelChrome.Card(panel?.GetComponent<UIPanelComponent>());
            }
            KestrelChrome.Body(m_NoticeText);
            KestrelChrome.Body(m_HoverText);
            foreach (var pair in m_Actions)
                StyleRouteAction(pair.Key, SelectedBuildingId != 0 ? m_View?.FindBuilding(SelectedBuildingId) : null);

            m_Research?.ApplyStyle();
            m_Finance?.ApplyStyle();
            m_ResortPanel?.ApplyStyle();
            m_Problems?.ApplyStyle();
            m_Reputation?.ApplyStyle();
        }

        // A Closed/Test/Open tile, a Return/Edit action or the Demolish button, for the
        // selected route's lifecycle (null when nothing is selected).
        private void StyleRouteAction(string key, IBuildingView row)
        {
            if (!m_Actions.TryGetValue(key, out var action))
                return;
            if (TryRouteActionTone(key, out BadgeTone tone))
            {
                bool current = IsCurrent(key, row);
                m_ActionParts.TryGetValue(key, out var parts);
                string icon = key == "Close" ? "stop" : key == "Test" ? "test" : "open";
                KestrelChrome.StateTile(action.Button, action.Label, parts.Lamp, parts.Key, icon, tone, current);
                return;
            }
            if (key == "Return")
            {
                KestrelChrome.Toggle(action.Button, action.Label, true);
                if (action.Label != null)
                    action.Label.FontSize = KestrelChrome.BodyType;
                return;
            }
            KestrelChrome.Control(action.Button);
            KestrelChrome.Strong(action.Label);
            if (key == "Remove" && action.Button != null && KestrelChrome.HasForm)
            {
                // Red paint on the plain plate: it takes something away for good.
                action.Button.BorderColor = KestrelStyle.StateClosed;
                if (action.Label != null)
                    action.Label.Color = KestrelStyle.StateClosedText;
            }
            else if (key == "Remove" && action.Button != null)
            {
                action.Button.NormalColor = KestrelStyle.CompositeOver(KestrelStyle.StateClosedSoft, KestrelChrome.PanelOnSnow);
                action.Button.BorderColor = KestrelStyle.StateClosedBorder;
                // The alert ink only where it reads at rest, hovered and pressed alike.
                if (action.Label != null)
                    action.Label.Color = KestrelChrome.InkOver(KestrelStyle.StateClosedText, action.Button.NormalColor,
                                                               action.Button.HoveredColor, action.Button.PressedColor);
            }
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
