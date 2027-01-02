using System.Collections.Generic;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    public sealed class StrategyBuildMode : Entity
    {
        private const float GroundBottom = -100;
        private const float GroundTop = 2000;
        private static readonly Vector3 s_Down = new Vector3(0, -1, 0);
        // The control bits after the nine building keys (BuildToolCatalog.ToolKeys).
        private const int EscapeBit = 1 << 16;
        private const int UndoBit = 1 << 17;
        private const int RedoBit = 1 << 18;
        private const int TestBit = 1 << 19;
        private const int OpenBit = 1 << 20;
        private const int CloseBit = 1 << 21;
        private const int ModifyBit = 1 << 22;
        private const int DemolishBit = 1 << 23;
        // The lift tool (#1741): L picks a lift type, Backspace steps back, ] and [ raise and
        // lower every tower (Page Up and Page Down zoom the camera).
        private const int LiftBit = 1 << 24;
        private const int BackBit = 1 << 25;
        private const int RaiseBit = 1 << 26;
        private const int LowerBit = 1 << 27;
        private const int RotateBit = 1 << 28;
        private const float BuildingStepRadians = (float)(System.Math.PI / 12.0); // 15 degrees
        private const float RotateHoldDelay = 0.30f;
        private const float RotateRepeatSeconds = 0.15f;
        private float m_BuildingHeading;
        private readonly HoldRepeat m_Turning = new HoldRepeat(RotateHoldDelay, RotateRepeatSeconds);

        // The buildings, from the content definitions, and the rules that keep what
        // the build mode charges on the content the fingerprint names. Checked about
        // once a second so an edited definition reaches the tools as it reaches the
        // fingerprint, and before every click or redo that pays.
        private const float ContentCheckSeconds = 1.0f;
        // Research (#1752) decides which buildings are offered, through the build menu's
        // IBuildAvailability seam; an unlock reaches the tools on the next frame, not the
        // next content check.
        private readonly ResearchAvailability m_Availability = new ResearchAvailability();
        private readonly BuildToolCatalog m_Catalog;
        private readonly LiftTool m_Lifts;
        private ulong m_SeenUnlocks;
        private float m_SinceContentCheck;
        private string m_LoggedProblem;

        private readonly ConstructionView m_Construction = new ConstructionView();
        // The construction command in flight; its outcome is the status line's message.
        private readonly BuildRequest m_Request = new BuildRequest();
        private readonly TrailTool m_Trail = new TrailTool();
        private readonly SignTool m_Signs = new SignTool();
        // A hint from the build mode itself ("Select a building ..."), shown instead of the outcome.
        private string m_Hint;
        // The placed building the request in flight concerns, or 0.
        private ulong m_RequestSubject;
        private StrategyCamera m_Camera;

        private Entity m_Terrain;
        private readonly PadOutline m_Pad = new PadOutline();
        private readonly SchoolMeadow m_Meadow = new SchoolMeadow();
        private UIPanelComponent m_Readout;
        private UITextComponent m_Status;
        private int m_StyledVersion = -1;
        private Vector2 m_Base;
        private Vector2 m_Stop;
        private bool m_Valley;
        private readonly ArrivalMarker m_Arrival = new ArrivalMarker();
        private readonly TrailBuildSign m_TrailSign = new TrailBuildSign();
        private float? m_StopHeight;
        private int m_PreviousControls;
        private bool m_LeftWasDown, m_LeftCapturedByUi;
        private bool m_RightWasDown, m_RightPressOverWorld, m_RightDragged;
        private Vector2 m_RightPressCursor;
        // The tool would do nothing at the pointer; the pointer says so.
        private bool m_ClickRefused;
        // The active tool's line (what to do next), and what else it knows, for the line's tooltip.
        private string m_Line = "", m_LineInfo = "";
        private KestrelHud m_Hud;

        /// <summary>True when a map click places a building, lift or trail point.</summary>
        private bool m_PointerOnGround;

        // What a playtest's report says was open while the game was slow (#2281). Called by the module
        // (Playtest/FrameTrace.cpp), by this name.
        public string WhatIsOpen()
        {
            string tool = m_Trail.Active ? "piste" : m_Lifts.IsActive ? "lift" : m_Signs.Active ? "signs" :
                          m_Catalog.SelectedBuilding?.Name ?? (m_Catalog.Selected >= 0 ? "other" : "none");
            return $"tool={tool} pointer-on-ground={m_PointerOnGround} {m_Hud?.OpenPanels()}";
        }

        public bool IsToolActive => m_Catalog.Selected >= 0 || m_Trail.Active || m_Lifts.IsActive || m_Signs.Active;
        private bool m_NameInputAtStart;
        // The HUD may poll either side of our update. Keep ownership on
        // the closing tick even after Enter or Escape clears the field.
        internal bool NamingOwnsTick(int tick) => !InterfaceState.Hidden && NamingOwnsKeys(tick);
        private bool NamingOwnsKeys(int tick) => HudKeyboard.IsTaken || (UpdateCount == tick ? m_NameInputAtStart || m_Trail.Naming : m_Trail.WantsKeyboard);
        internal ulong TrailRating => m_Trail.Rating;
        internal bool DrawingTrail => m_Trail.Active;
        /// <summary>The numbers of the piste being drawn and what is wrong with it, for the card on the map, and the
        /// place it belongs to: null for the pointer.</summary>
        internal string TrailCard => m_Trail.Active && !m_Trail.Naming ? m_Trail.Card : null;
        internal Vector3? TrailCardPlace => m_Trail.CardPlace;
        internal bool MovingSigns => m_Signs.Active;

        internal bool SelectBuiltRoute(ulong id)
        {
            if (m_Request.IsPending || m_Hud == null || !m_Construction.HasActions(id))
                return false;
            m_Catalog.Cancel();
            m_Trail.Cancel();
            HideGhost();
            m_Lifts.Cancel();
            m_Signs.Cancel();
            m_Hud.SelectConstruction(id);
            return true;
        }

        private bool m_TestRequest;

        internal void RouteAction(string action, ulong id)
        {
            if (m_Request.IsPending || id == 0)
                return;
            switch (action)
            {
                case "LessonPrice":
                    if (m_Construction.SkiSchool.Has(id))
                        Track(m_Construction.SkiSchool.StepPrice(), "Lesson price changed", id);
                    break;
                case "Instructors":
                    if (m_Construction.SkiSchool.Has(id))
                        Track(m_Construction.SkiSchool.StepInstructors(id), "Instructors changed", id);
                    break;
                case "Test":
                    m_TestRequest = m_Construction.IsLift(id);
                    Track(ConstructionCommands.Test(id), "Test run started", id);
                    break;
                case "Open":
                    Track(ConstructionCommands.Open(id), "Construction opened", id);
                    break;
                case "Close":
                    Track(ConstructionCommands.Close(id), "Construction closed", id);
                    break;
                case "Extend":
                    Track(ConstructionCommands.Extend(id), "Hut extended", id);
                    break;
                case "Undo":
                case "Demolish":
                    TakeAway(action == "Undo", id);
                    break;
                case "Edit":
                    if (!m_Trail.Edit(id))
                    {
                        m_Hud?.Notice("Piste unavailable. Select it again in Built.");
                        return;
                    }
                    m_Catalog.Cancel();
                    m_Lifts.Cancel();
                    m_Signs.Cancel();
                    HideGhost();
                    m_Hint = null;
                    m_RequestSubject = id;
                    m_Hud?.SelectConstruction(0);
                    m_Hud?.Notice("Drag a point to move it, or click the piste to add one. Click Change to keep it.");
                    break;
            }
        }

        private ulong m_AskedAway;
        private ulong m_AskedAwayVersion;

        // Nothing that only touches a building, a lift or a piste stops it from being taken away. The player
        // is asked once, and only where more goes with it: open pistes that lose their last way up.
        // Undo without an ID takes the newest step back, as Ctrl+Z does.
        private void TakeAway(bool undo, ulong id)
        {
            ulong target = InternalCalls.Construction_GetDeparture(id, undo ? 1u : 0u, out uint closing, out uint waits);
            InternalCalls.Construction_GetOperation(target, out _, out _, out uint state, out _);
            if (closing > 0 && (m_AskedAway != target || m_AskedAwayVersion != m_Construction.BuiltVersion))
            {
                m_AskedAway = target;
                m_AskedAwayVersion = m_Construction.BuiltVersion;
                m_Hud?.Notice((closing == 1 ? "One open piste has no other way up. It stays and closes." : $"{closing} open pistes have no other way up. They stay and close.")
                              + (undo ? " Undo it again to go on." : " Click Demolish again to go on."));
                return;
            }
            m_AskedAway = 0;
            if (undo)
                Track(ConstructionCommands.Undo(id), state == InfoPanel.Leaving ? "The piste stays" : "Construction undone", id);
            else
                Track(ConstructionCommands.Demolish(id), waits != 0 ? "The piste is closed. It goes when the last people on it are down." : "Construction demolished", id);
            if (waits != 0 && m_Request.State != BuildRequestState.Refused)
                m_Hud?.Notice("The piste closes now. It goes by itself when the last people on it are down.");
        }

        internal void SelectTrail()
        {
            if (m_Request.IsPending)
                return;
            m_Catalog.Cancel();
            HideGhost();
            m_Hud?.SelectConstruction(0);
            m_Lifts.Cancel();
            m_Signs.Cancel();
            m_Trail.Start();
            m_Hint = null;
            m_RequestSubject = 0;
        }

        // The build menu's row for moving and removing the slopes' signs.
        internal void SelectSigns()
        {
            if (m_Request.IsPending)
                return;
            m_Catalog.Cancel();
            HideGhost();
            m_Hud?.SelectConstruction(0);
            m_Trail.Cancel();
            m_Lifts.Cancel();
            m_Signs.Start();
            m_Hint = null;
            m_RequestSubject = 0;
        }

        internal LiftTool Lifts => m_Lifts;

        // What the build menu (KestrelBuildDock) reads: the offered buildings, the
        // availability they were filtered by, the construction register, and the outcome
        // of the last construction command in words.
        internal BuildToolCatalog Catalog => m_Catalog;
        internal IBuildAvailability Availability => m_Availability;
        internal ConstructionView Construction => m_Construction;
        public string LastCommandMessage => m_Hint ?? m_Request.Message;

        /// <summary>Each placed building's last refused command, by building ID: the module's
        /// reason, for that building's row in the menu's Built tab.</summary>
        internal IReadOnlyDictionary<ulong, string> Refusals => m_Refusals;

        /// <summary>Changes whenever a refusal is recorded or cleared.</summary>
        internal int RefusalsVersion { get; private set; }

        private readonly Dictionary<ulong, string> m_Refusals = new Dictionary<ulong, string>();

        /// <summary>Select the building tool for this content ID, as the build menu does. A click on
        /// the map then submits the placement. False when the building is not offered.</summary>
        public bool SelectBuilding(string definitionId)
        {
            RefreshBuildingsIfStale();
            if (!m_Catalog.Select(definitionId))
                return false;
            m_Trail.Cancel();
            m_Lifts.Cancel();
            m_Signs.Cancel();
            // A hint about choosing a tool no longer applies once one is chosen.
            m_Hint = null;
            return true;
        }

        /// <summary>Select the lift tool for this lift type's content ID. Clicks on the map then place
        /// the bottom station and the top station. False when the lift type is not offered.</summary>
        public bool SelectLift(string definitionId)
        {
            if (!m_Lifts.Select(definitionId))
                return false;
            m_Trail.Cancel();
            m_Signs.Cancel();
            m_Catalog.Cancel();
            m_Hint = null;
            return true;
        }

        /// <summary>Counts this script's ticks, so another script can tell whether
        /// this one has already run in the current tick.</summary>
        public int UpdateCount { get; private set; }

        /// <summary>Whether a tool was active when this tick's input arrived.</summary>
        public bool ToolActiveBeforeInput { get; private set; }

        internal const float OpeningDistance = 620;

        // The detailed ground ends 5,000 m from the middle in a hard line, with neither trees nor the simulation's snow
        // beyond (#2173). The view stops 500 m before it, until the far ground is as good as the near.
        private const float FarthestFocus = 4500;

        // The valley opens over the base with the mountains behind it, not on the slope at its feet.
        private const float OpeningYaw = (float)System.Math.PI, OpeningPitch = 0.45f;
        private Vector3 m_Focus;

        /// <summary>Turns the camera to a place on the mountain, at the opening view's distance. A look, not
        /// a command: nothing the simulation reads changes.</summary>
        internal void LookAt(Vector3 absolute, float distance = OpeningDistance)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            ViewFrom(distance, new Vector3(absolute.X - origin.X, absolute.Y - origin.Y, absolute.Z - origin.Z));
        }

        // Where a visual evidence stage points, absolute, as no pointer is in a test's picture.
        private Vector3? m_PointAt;

        /// <summary>For a visual evidence stage: the first lift being planned, its bottom station so many metres from
        /// the place it is best started at, and the top station's place once that is given too.</summary>
        internal void PlanLift(string type, Vector2 bottom, Vector2? top)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            Vector3 Ground(Vector2 from)
            {
                var above = new Vector3(m_Base.X + from.X - origin.X, GroundTop, m_Base.Y + from.Y - origin.Z);
                float height = TryTerrainRay(above, s_Down, GroundTop - GroundBottom, out RaycastHit hit) ? hit.Position.Y : 0;
                return new Vector3(above.X + origin.X, height + origin.Y, above.Z + origin.Z);
            }
            if (!SelectLift(type))
                return;
            m_PointAt = Ground(bottom);
            if (top is Vector2 end)
            {
                m_Lifts.Update(m_PointAt, origin, true, false, false, out _, out _);
                m_PointAt = Ground(end);
            }
        }

        /// <summary>For a visual evidence stage: a building being planned so many metres from where guests arrive.</summary>
        internal void PlanBuildingFromBase(string type, Vector2 from)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            var above = new Vector3(m_Base.X + from.X - origin.X, GroundTop, m_Base.Y + from.Y - origin.Z);
            float height = TryTerrainRay(above, s_Down, GroundTop - GroundBottom, out RaycastHit hit) ? hit.Position.Y : 0;
            if (SelectBuilding(type))
                m_PointAt = new Vector3(above.X + origin.X, height + origin.Y, above.Z + origin.Z);
        }

        /// <summary>For a visual evidence stage: a building being planned at an absolute place.</summary>
        internal void PlanBuilding(string type, Vector3 at, float distance)
        {
            if (SelectBuilding(type))
                m_PointAt = at;
            LookAt(at, distance);
        }

        /// <summary>The same between two absolute places, seen from above.</summary>
        internal void PlanLiftBetween(string type, Vector2 bottom, Vector2 top)
        {
            PlanLift(type, new Vector2(bottom.X - m_Base.X, bottom.Y - m_Base.Y), new Vector2(top.X - m_Base.X, top.Y - m_Base.Y));
            if (m_PointAt is Vector3 end)
                LookAt(end, 1500);
        }

        /// <summary>Looks at the opening view's place from <paramref name="distance"/> metres.</summary>
        internal void ViewFrom(float distance) => ViewFrom(distance, m_Focus, m_Valley ? OpeningYaw : 0, m_Valley ? OpeningPitch : 1.0f);

        /// <summary>Looks at the slope so many metres to the side of the opening view's place, from close by.</summary>
        internal void LookBeside(float metres) => ViewFrom(OpeningDistance * 0.5f, new Vector3(m_Focus.X + metres, m_Focus.Y, m_Focus.Z), OpeningYaw, OpeningPitch);

        /// <summary>Looks at a place, in metres from the scene's origin, from <paramref name="distance"/> metres.</summary>
        private void ViewFrom(float distance, Vector3 place, float yaw = 0, float pitch = 1.0f)
        {
            m_Camera ??= new StrategyCamera(this, new StrategyCameraSettings
            {
                MinFocus = new Vector2(-FarthestFocus),
                MaxFocus = new Vector2(FarthestFocus),
                MinDistance = 20,
                MaxDistance = 17000,
                GroundBottom = GroundBottom,
                GroundTop = GroundTop
            });
            m_Camera.LookFrom(place, yaw, pitch, distance);
        }

        private void OnCreate()
        {
            m_Terrain = FindEntityByName("Prototype Massif");
            m_Valley = InternalCalls.Construction_GetBase(out m_Base, out m_Stop);
            var focus = m_Valley ? new Vector2(m_Base.X, m_Base.Y + 60) : Vector2.Zero;
            float height = TryTerrainRay(new Vector3(focus.X, GroundTop, focus.Y), s_Down, GroundTop - GroundBottom,
                                         out RaycastHit start) ? start.Position.Y : 150;
            m_Focus = new Vector3(focus.X, height, focus.Y);
            ViewFrom(m_Valley ? OpeningDistance : 600);
            m_Readout = FindEntityByName("Build Readout")?.GetComponent<UIPanelComponent>();
            m_Status = FindEntityByName("Build Status")?.GetComponent<UITextComponent>();
            m_Card = new BuildCard(FindEntityByName, m_Visibility);
            m_Card.HideAtStart();
            m_Arrival.Find(FindEntityByName);
            m_TrailSign.Find(FindEntityByName);
            ApplyStyle();
            m_Catalog.Load();
            LogCatalogProblem();
        }

        // Refused or absent content is an error once per distinct reason, not once a frame.
        private void LogCatalogProblem()
        {
            if (m_Catalog.Problem != null && m_Catalog.Problem != m_LoggedProblem)
            {
                // Everything locked by research is how a game can start, not a fault.
                if (m_Catalog.AllLocked)
                    Debug.Log($"[Kestrel] The build mode has nothing unlocked to place yet: {m_Catalog.Problem}");
                else
                    Debug.LogError($"[Kestrel] The build mode has no buildings to place: {m_Catalog.Problem}");
            }
            m_LoggedProblem = m_Catalog.Problem;
        }

        private void RefreshBuildingsIfStale()
        {
            if (m_Catalog.RefreshIfStale())
                LogCatalogProblem();
        }

        public StrategyBuildMode()
        {
            m_Catalog = ResearchAvailability.CreateBuildTools(m_Availability);
            m_Lifts = new LiftTool(m_Availability);
        }

        private void RefreshBuildingsWhenContentChanges(float dt)
        {
            // An unlock reaches the tools and the menu on the next frame: the
            // availability's revision is one cheap read.
            if (m_Availability.Revision != m_SeenUnlocks)
            {
                m_SeenUnlocks = m_Availability.Revision;
                RefreshBuildingsIfStale();
            }
            m_SinceContentCheck += dt;
            if (m_SinceContentCheck < ContentCheckSeconds)
                return;
            m_SinceContentCheck = 0;
            RefreshBuildingsIfStale();
        }

        private void ApplyStyle()
        {
            m_StyledVersion = KestrelStyle.Version;
            // A compact card in the mockups' type scale (#2071).
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(m_Readout, UiPart.Station, UiPaint.Title);
            else
                KestrelChrome.Card(m_Readout);
            KestrelChrome.Strong(m_Status);
            if (KestrelChrome.HasForm && m_Status != null)
                m_Status.Color = KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink;
            m_Card.ApplyStyle();
            m_LaidReadout = default;
            LayReadout();
            m_TrailSign.ApplyStyle();
        }

        private (string Line, float Growth, int Layout) m_LaidReadout;
        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();

        private BuildCard m_Card;
        // What is known of the building under the pointer in this frame, or null while there is only something to say.
        private BuildFacts m_Facts;

        // A tool's last line says what to do next; what stands before it is for the tooltip.
        private void ShowLine(string detail)
        {
            if (m_Facts != null)
            {
                m_Line = "";
                m_LineInfo = "";
                m_Visibility.SetShown(m_Readout?.Entity, false);
                m_Visibility.SetShown(m_Status?.Entity, false);
                m_Card.Show(m_Facts);
                m_LaidReadout = default;
                return;
            }
            m_Card.Hide();
            int cut = detail.LastIndexOf('\n');
            m_LineInfo = cut < 0 ? "" : detail.Substring(0, cut);
            string line = cut < 0 ? detail : detail.Substring(cut + 1);
            if (line != m_Line)
            {
                m_Line = line;
                if (m_Status != null)
                    m_Status.Text = line;
            }
            LayReadout();
        }

        // The active tool's one line (#2207), at the lower left between the tools and what is open at the right
        // edge, as wide as its words; it wraps only where they do not fit. Without a tool it is not there.
        private void LayReadout()
        {
            var now = (m_Line, UiText.Growth, HudLayout.Revision);
            if (now.Equals(m_LaidReadout))
                return;
            bool shown = m_Line.Length > 0;
            m_Visibility.SetShown(m_Readout?.Entity, shown);
            m_Visibility.SetShown(m_Status?.Entity, shown);
            float top = HudLayout.StripTop, right = HudLayout.StripRight;
            if (shown)
            {
                float pad = KestrelChrome.HasForm ? 18 : 12, rim = KestrelChrome.HasForm ? KestrelChrome.Px(8) : 0, bottom = HudLayout.CornerBand;
                float left = System.Math.Max(HudLayout.StripRight, HudLayout.RailRight) + KestrelStyle.PanelGap;
                float width = System.Math.Max(120, System.Math.Min(UiText.Width(m_Status) + 2 * pad, HudLayout.FreeRight - left));
                float words = UiText.Wrap(m_Status, width - 2 * pad), height = System.Math.Max(KestrelStyle.UndoButton * UiText.Growth, words + 8 + rim);
                m_Visibility.Place(m_Readout?.Entity, new Vector2(left, -bottom), new Vector2(width, height));
                m_Visibility.Place(m_Status?.Entity, new Vector2(left + pad, -bottom - 4), new Vector2(width - 2 * pad, height - 8));
                top = System.Math.Min(top, HudLayout.Canvas.Y - bottom - height);
                right = left + width;
            }
            HudLayout.Set(readoutTop: top, readoutRight: right);
            m_LaidReadout = (m_Line, UiText.Growth, HudLayout.Revision);
        }

        internal bool IsPointerOverLine(Vector2 cursor, Vector2 viewport) =>
            IsPointerOverReadout(cursor, viewport) || m_TrailSign.Contains(cursor, viewport);

        private bool IsPointerOverReadout(Vector2 cursor, Vector2 viewport) =>
            m_Card?.IsShown == true ? CanvasRect.Contains(m_Card.Panel, cursor, viewport, KestrelStyle.CanvasSize)
                                    : m_Line.Length > 0 && CanvasRect.Contains(m_Readout?.Entity, cursor, viewport, KestrelStyle.CanvasSize);

        /// <summary>What the line leaves out while the pointer is on it: the numbers and the tool's keys.</summary>
        internal string LineTooltip(Vector2 cursor, Vector2 viewport)
        {
            if (!IsPointerOverReadout(cursor, viewport))
                return null;
            string keys = (m_Trail.Active ? HudTooltips.Piste : m_Lifts.IsActive ? HudTooltips.Lift : m_Signs.Active ? HudTooltips.Signs : HudTooltips.Building).Text;
            return m_LineInfo.Length > 0 ? $"{m_LineInfo}\n{keys}" : keys;
        }

        /// <summary>Puts every tool away, as Esc does.</summary>
        internal void CancelTools()
        {
            m_PointAt = null;
            m_Arrival.Hide();
            m_TrailSign.Hide();
            m_Trail.Cancel();
            m_Catalog.Cancel();
            m_Lifts.Cancel();
            m_Signs.Cancel();
            HideGhost();
        }

        internal void UndoStep()
        {
            if (m_Request.IsPending)
                return;
            ulong selected = IsToolActive ? 0 : m_Hud?.SelectedBuildingId ?? 0;
            // A name given since the last thing was built is the newer step.
            if (InternalCalls.Names_GetUndo(selected) is ulong renamed && renamed != 0)
                Track(GivenNames.Undo(renamed), "Old name restored", renamed);
            else
                TakeAway(true, selected);
        }

        internal void RedoStep()
        {
            if (m_Request.IsPending)
                return;
            if (InternalCalls.Names_GetRedo() is ulong renamed && renamed != 0)
                Track(GivenNames.Redo(renamed), "New name restored", renamed);
            else
                Track(ConstructionCommands.Redo(), "Construction redone at current price");
        }

        private void OnUpdate(float dt)
        {
            ++UpdateCount;
            if (m_StyledVersion != KestrelStyle.Version)
                ApplyStyle();
            if (m_Request.Poll())
            {
                m_Trail.Outcome(m_Request);
                m_Signs.Outcome(m_Request);
                m_Hint = null;
                NoteOutcome();
            }
            RefreshBuildingsWhenContentChanges(dt);
            m_Construction.Refresh(m_Catalog);
            ToolActiveBeforeInput = IsToolActive;
            if (InterfaceState.Hidden)
            {
                RunHidden();
                return;
            }
            m_NameInputAtStart = m_Trail.WantsKeyboard || HudKeyboard.IsTaken;
            // An Escape a tool or the piste name field takes is not the pause menu's (#1759).
            if ((ToolActiveBeforeInput || m_NameInputAtStart) && Input.IsKeyJustPressed(KeyCode.Escape))
                Input.ConsumeKeyPress(KeyCode.Escape);
            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();
            // Without a window (a minimised game, a headless run) nothing is pointed at; the tool's line still stands.
            bool onScreen = viewport.X > 0 && viewport.Y > 0;
            if (m_Hud == null)
                m_Hud = FindEntityByName("Kestrel HUD")?.As<KestrelHud>();
            bool overViewport = onScreen && StrategyCamera.IsOverViewport(cursor, viewport);
            // A click on a HUD widget belongs to the HUD, never to the world.
            bool overWorld = overViewport && !(m_Hud?.IsPointerOverHud(cursor, viewport) ?? false) && !m_TrailSign.Contains(cursor, viewport);
            bool left = Input.IsMouseButtonDown(0);
            bool confirm = TrailBuildSign.PollWorldConfirm(left, ref m_LeftWasDown, ref m_LeftCapturedByUi, overWorld) &&
                           !Input.IsMouseButtonDown(1) && !Input.IsMouseButtonDown(2);
            if (m_LeftCapturedByUi)
                overWorld = false;
            bool rightClick = TrailTool.PollRightClick(ref m_RightWasDown, ref m_RightPressOverWorld, ref m_RightDragged, ref m_RightPressCursor,
                                                       Input.IsMouseButtonDown(1), overWorld, cursor, viewport.Y, StrategyCamera.HoldsPointer);
            bool naming = m_NameInputAtStart;
            // Still sample the controls while renaming. Holding Escape into
            // the next tick should cancel the rename only, not the sketch.
            UpdateToolAndHistory(overViewport && !naming, dt);

            m_ClickRefused = false;
            m_Facts = null;
            string detail = "";
            // A field of the HUD takes the keys; the name of the piste being drawn is the tool's own.
            bool toolKeys = overViewport && !HudKeyboard.IsTaken;
            if (m_Trail.Active)
            {
                m_TrailSign.Poll(out bool buildClicked, out bool cancelClicked);
                if (cancelClicked && !m_Trail.IsWaiting)
                {
                    CancelTools();
                }
                else
                {
                    Vector3? hitPoint = null;
                    var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
                    if (overWorld && Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                    {
                        m_Trail.Eye = origin + ConstructionCommands.WorldOrigin;
                        if (TryTerrainRay(origin, direction, 40000, out RaycastHit hit))
                            hitPoint = hit.Position + ConstructionCommands.WorldOrigin;
                    }
                    // A sketch may be impossible as it is and still take the next point.
                    m_ClickRefused = !hitPoint.HasValue;
                    if (rightClick && !left && !Input.IsMouseButtonDown(2) && !m_Trail.Naming)
                        m_Trail.DeleteAt(hitPoint);
                    detail = m_Trail.Update(hitPoint, confirm, toolKeys, m_Request, dt);
                    if (buildClicked && !m_Request.IsPending)
                        m_Trail.TryBuild(m_Request);
                    // Undo or redo can change the subject while a sketch stays active.
                    if (m_Trail.SubmittedSubject is ulong subject)
                        TrackSubject(subject, inLine: true);
                }
            }
            else if (m_Signs.Active)
            {
                HideGhost();
                Vector3? ground = null;
                var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
                if (overWorld && Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) &&
                    TryTerrainRay(origin, direction, 40000, out RaycastHit terrain))
                    ground = terrain.Position + ConstructionCommands.WorldOrigin;
                m_ClickRefused = !ground.HasValue;
                detail = m_Signs.Update(ground, confirm, toolKeys, m_Request);
                if (m_Signs.Submitted)
                    TrackSubject(0);
            }
            else if (m_Lifts.IsActive)
            {
                HideGhost();
                detail = PreviewLift(cursor, viewport, overWorld, confirm);
            }
            else if (m_Catalog.Selected >= 0)
                detail = PreviewAndConfirm(cursor, viewport, overWorld, confirm);
            else
            {
                ulong selected = m_Hud?.SelectedBuildingId ?? 0;
                bool school = selected != 0 && m_Construction.SkiSchool.Has(selected);
                HideGhost(meadow: !school);
                if (school)
                    m_Meadow.ShowOf(selected, m_Construction.BuildingVersion, ConstructionCommands.WorldOrigin);
            }

            ShowTrailSign();
            if (m_Trail.Active && !m_Trail.Naming && m_Trail.EditRefusal == null && m_Trail.Count >= 2 && !m_Trail.CanBuild)
                detail = TrailTool.ReadoutWithFallback(detail, m_Trail.BuildBlockedReason, m_TrailSign.IsReasonShown);
            ShowLine(IsToolActive ? detail : "");
            m_PointerOnGround = overWorld;
            ShowArrival();

            // The engine moves the camera once per displayed frame; here it learns what belongs to it.
            m_Camera.Allow(keyboard: onScreen && !naming && !m_Trail.Naming, pointerOnWorld: overWorld,
                           wheel: onScreen && m_Hud?.TakesWheel(cursor, viewport) != true, zoomKeys: m_Hud?.TakesPageKeys != true);
            Input.ShowPointer((int)PointerChoice.For(m_Camera.Gesture, IsToolActive, overWorld, m_ClickRefused));
        }

        private void ShowTrailSign()
        {
            if (!m_Trail.Active || m_Trail.Naming || !(m_Trail.LastPoint is Vector3 last))
            {
                m_TrailSign.Hide();
                return;
            }
            Vector3 origin = ConstructionCommands.WorldOrigin;
            var local = new Vector3(last.X - origin.X, last.Y - origin.Y, last.Z - origin.Z);
            m_TrailSign.Show(local, m_Trail.IsEditing, m_Trail.QuotedCost, m_Trail.HasCost, m_Trail.CanBuild, !m_Trail.IsWaiting,
                             m_Trail.BuildBlockedReason, m_Hud?.SafeMapRoom);
            if (m_Trail.TryGetWidthGrips(out Vector3 gripA, out Vector3 gripB))
            {
                var localA = new Vector3(gripA.X - origin.X, gripA.Y - origin.Y, gripA.Z - origin.Z);
                var localB = new Vector3(gripB.X - origin.X, gripB.Y - origin.Y, gripB.Z - origin.Z);
                m_TrailSign.ShowWidth(localA, localB, m_Trail.SelectedWidthCm, m_Hud?.SafeMapRoom);
            }
            else
            {
                m_TrailSign.HideWidth();
            }
        }

        // Nothing over the mountain is shown (#2347): the camera has the pointer and the keys to itself, and the
        // tool in hand waits as it is.
        private void RunHidden()
        {
            // Whatever is held down when the interface is back was pressed before and means nothing.
            m_NameInputAtStart = false;
            m_LeftWasDown = true;
            m_RightWasDown = true;
            m_RightPressOverWorld = false;
            m_RightDragged = false;
            m_PreviousControls = -1;
            m_Turning.Release();
            m_TrailSign.Hide();
            m_Trail.LetGo();
            Vector2 viewport = Input.GetWindowSize();
            bool onScreen = viewport.X > 0 && viewport.Y > 0;
            m_Camera.Allow(keyboard: onScreen, pointerOnWorld: onScreen && StrategyCamera.IsOverViewport(Input.GetMousePosition(), viewport),
                           wheel: onScreen, zoomKeys: true);
        }

        private void UpdateToolAndHistory(bool active, float dt)
        {
            int controls = 0;
            for (int i = 0; i < BuildToolCatalog.ToolKeys && i < m_Catalog.Buildings.Length; ++i)
            {
                if (Input.IsKeyDown((KeyCode)((int)KeyCode.D1 + i)))
                    controls |= 1 << i;
            }
            bool control = Input.IsKeyDown(KeyCode.LeftControl) || Input.IsKeyDown(KeyCode.RightControl);
            if (active && !control && !m_Trail.Active && Input.IsKeyJustPressed(KeyCode.T))
                SelectTrail();
            if (Input.IsKeyDown(KeyCode.Escape) || Input.IsKeyJustPressed(KeyCode.Escape))
                controls |= EscapeBit;
            if (control && Input.IsKeyDown(KeyCode.Z))
                controls |= UndoBit;
            if (control && Input.IsKeyDown(KeyCode.Y))
                controls |= RedoBit;
            if (control && Input.IsKeyDown(KeyCode.T))
                controls |= TestBit;
            if (control && Input.IsKeyDown(KeyCode.G))
                controls |= OpenBit;
            if (control && Input.IsKeyDown(KeyCode.L))
                controls |= CloseBit;
            if (control && Input.IsKeyDown(KeyCode.M))
                controls |= ModifyBit;
            if (control && Input.IsKeyDown(KeyCode.Delete))
                controls |= DemolishBit;
            if (!control && Input.IsKeyDown(KeyCode.L))
                controls |= LiftBit;
            if (Input.IsKeyDown(KeyCode.Backspace))
                controls |= BackBit;
            if (Input.IsKeyDown(KeyCode.RightBracket))
                controls |= RaiseBit;
            if (Input.IsKeyDown(KeyCode.LeftBracket))
                controls |= LowerBit;
            if (!control && Input.IsKeyDown(KeyCode.R))
                controls |= RotateBit;

            int pressed = controls & ~m_PreviousControls;
            m_PreviousControls = controls;
            if (!active && !m_NameInputAtStart)
                pressed &= EscapeBit;
            bool turns = active && !m_NameInputAtStart && m_Catalog.Selected >= 0 && !m_Lifts.IsActive;
            if (m_Turning.Step((pressed & RotateBit) != 0, turns && (controls & RotateBit) != 0, dt))
            {
                bool shift = Input.IsKeyDown(KeyCode.LeftShift) || Input.IsKeyDown(KeyCode.RightShift);
                TurnBuilding(shift ? BuildingStepRadians : -BuildingStepRadians);
            }
            if (m_NameInputAtStart || pressed == 0)
                return;

            for (int key = 0; key < BuildToolCatalog.ToolKeys; ++key)
            {
                if ((pressed & (1 << key)) != 0)
                {
                    m_Trail.Cancel();
                    m_Catalog.PressKey(key);
                    m_Lifts.Cancel();
                    m_Signs.Cancel();
                }
            }
            if ((pressed & LiftBit) != 0)
            {
                m_Trail.Cancel();
                m_Catalog.Cancel();
                m_Signs.Cancel();
                Hint(m_Lifts.Cycle());
            }
            // The same bracket keys edit a piste's width. Keep that edit
            // from changing the height of the next lift.
            if (m_Lifts.IsActive)
            {
                if ((pressed & BackBit) != 0)
                    m_Lifts.StepBack();
                if ((pressed & RaiseBit) != 0)
                    m_Lifts.RaiseClearance(1);
                if ((pressed & LowerBit) != 0)
                    m_Lifts.RaiseClearance(-1);
            }
            if ((pressed & EscapeBit) != 0)
            {
                // The sign in hand goes back first.
                if (m_Signs.Active)
                    m_Signs.StepBack();
                else
                    CancelTools();
            }
            if (m_Request.IsPending)
                return;
            ulong selected = m_Hud?.SelectedBuildingId ?? 0;
            if ((pressed & UndoBit) != 0)
                UndoStep();
            else if ((pressed & RedoBit) != 0)
                RedoStep();
            else if ((pressed & TestBit) != 0)
                RouteAction("Test", selected);
            else if ((pressed & OpenBit) != 0)
                RouteAction("Open", selected);
            else if ((pressed & CloseBit) != 0)
                RouteAction("Close", selected);
            else if ((pressed & DemolishBit) != 0)
                RouteAction("Demolish", selected);
            else if ((pressed & ModifyBit) != 0)
                ModifySelected(selected);
        }

        private void ModifySelected(ulong selected)
        {
            RefreshBuildingsIfStale();
            if (m_Catalog.SelectedBuilding == null || selected == 0)
            {
                Hint("Select a building and a replacement tool");
                return;
            }
            foreach (BuildingRecord record in m_Construction.Records())
            {
                if (record.Id != selected)
                    continue;
                // The new building looks where the old one did.
                float heading = m_Construction.HeadingOf(selected);
                ConstructionCommands.BuildingQuote quote = ConstructionCommands.QuoteBuilding(m_Catalog.SelectedBuilding, record.Center, selected, heading);
                Track(ConstructionCommands.Place(m_Catalog.SelectedBuilding, record.Center, quote, selected, heading), "Building modified", selected);
                return;
            }
            Hint("Select a building to modify");
        }

        private void Hint(string text)
        {
            m_Hint = text;
            if (text != null)
                m_Hud?.Notice(text);
        }

        private void Track(CommandReceipt receipt, string completion, ulong subject = 0)
        {
            if (!m_Request.Track(receipt, completion))
                return;
            TrackSubject(subject);
        }

        // The piste being drawn sent the request in flight, and its own line says why it is refused.
        private bool m_RefusalInLine;

        private void TrackSubject(ulong subject, bool inLine = false)
        {
            m_RequestSubject = subject;
            m_RefusalInLine = inLine;
            m_Hint = null;
            // A refusal at submission is an outcome already.
            if (m_Request.State == BuildRequestState.Refused)
                NoteOutcome();
        }

        // The Built tab's refusal per building: a refused command about a building records
        // its reason there, and a later applied command about the same building clears it.
        private void NoteOutcome()
        {
            m_ArrivalAge = ArrivalFrames; // a lift may have come or gone
            if (m_TestRequest)
            {
                m_TestRequest = false;
                if (m_Request.State == BuildRequestState.Applied)
                    m_Hud?.TestStarted(m_RequestSubject);
                else
                    m_Hud?.Notice("Test failed. " + m_Request.Message);
            }
            else if (m_Request.State == BuildRequestState.Refused && !(m_RefusalInLine && m_Trail.Active))
                m_Hud?.Notice(m_Request.Message);
            if (m_RequestSubject == 0)
                return;
            if (m_Request.State == BuildRequestState.Refused)
            {
                m_Refusals[m_RequestSubject] = m_Request.Message;
                ++RefusalsVersion;
            }
            else if (m_Request.State == BuildRequestState.Applied && m_Refusals.Remove(m_RequestSubject))
            {
                ++RefusalsVersion;
            }
        }

        private string PreviewAndConfirm(Vector2 cursor, Vector2 viewport, bool overViewport, bool confirm)
        {
            BuildingDefinition definition = m_Catalog.SelectedBuilding;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            Vector3 worldOrigin = ConstructionCommands.WorldOrigin;
            Vector3 absoluteHit;
            if (m_PointAt is Vector3 pointed)
                absoluteHit = pointed;
            else if (overViewport && Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) &&
                     TryTerrainRay(origin, direction, 40000, out RaycastHit hit))
                absoluteHit = hit.Position + worldOrigin;
            else
            {
                HideGhost();
                m_ClickRefused = true;
                return $"{definition.Name}: point at the ground where it should stand";
            }

            if (confirm && !m_Request.IsPending)
            {
                RefreshBuildingsIfStale();
                definition = m_Catalog.SelectedBuilding;
                if (definition == null)
                {
                    HideGhost();
                    return m_Catalog.Problem ?? "";
                }
                // The quote carries the price with its earthworks and the grading and forest
                // clearing under the footprint; the placement sends them, and the module
                // refuses it if they no longer match.
                Track(ConstructionCommands.Place(definition, absoluteHit, ConstructionCommands.QuoteBuilding(definition, absoluteHit, 0, m_BuildingHeading), 0, m_BuildingHeading),
                      $"{definition.Name} placed");
            }

            ConstructionCommands.BuildingQuote quote = ConstructionCommands.QuoteBuilding(definition, absoluteHit, 0, m_BuildingHeading);
            string refusal = quote.Refusal;
            m_ClickRefused = refusal != null;
            float baseY = refusal == null ? quote.CenterY - definition.Size.Y * 0.5f : absoluteHit.Y;
            var absoluteBase = new Vector3(absoluteHit.X, baseY, absoluteHit.Z);
            bool shown = InternalCalls.BuildPreview_ShowBuilding(definition.Reference, ref absoluteBase, m_BuildingHeading, refusal == null);
            Vector4 outlineColor = refusal == null ? KestrelStyle.Preview : KestrelStyle.Invalid;
            m_Pad.Show(worldOrigin, outlineColor);
            if (!shown && m_Pad.Boxes == 0)
                m_Pad.ShowBox(new Vector3(absoluteBase.X - worldOrigin.X, absoluteBase.Y - worldOrigin.Y, absoluteBase.Z - worldOrigin.Z),
                              new Vector2(definition.Size.X, definition.Size.Z), m_BuildingHeading, outlineColor);
            var facts = new BuildFacts { Title = definition.Name, Refusal = refusal, Price = quote.Cost > 0 ? KestrelMoney.FormatMoney(quote.Cost) : "" };
            if (quote.Earthworks > 0)
                facts.Add("Levelling", $"{KestrelMoney.FormatMoney(quote.Earthworks)} of the price");
            bool servesFood = BuildingService.ServesFood(definition.Id);
            if (servesFood && refusal == null)
                SpotAt(absoluteBase, m_BuildingHeading).AddTo(facts);
            if (servesFood || definition.Id == SkiSchoolView.Building)
                facts.Add("Way here", BuildingService.SiteHint(FoodStop.At(absoluteHit)));
            if (definition.Id == SkiSchoolView.Building && refusal == null)
            {
                // Its pupils need open snow nearby (the owner, 1 January 2027).
                facts.Add("Lessons", m_Meadow.ShowFor(definition, absoluteBase, m_BuildingHeading, m_Construction.BuildingVersion, worldOrigin));
            }
            else
                m_Meadow.Hide();
            facts.Hint = refusal == null ? "Click to build it.   R or Shift+R turns it." : "R or Shift+R turns it.";
            m_Facts = facts;
            return refusal ?? facts.Hint;
        }

        // The spot under the pointer, looked at again every two metres and twice a second: the horizon and the trees
        // around it cost more than the rest of the preview.
        private FoodSpot SpotAt(Vector3 absolute, float heading)
        {
            if (++m_SpotAge > 30 || System.Math.Abs(heading - m_SpotHeading) > 1e-4f || System.Math.Abs(absolute.X - m_SpotPlace.X) > 2 || System.Math.Abs(absolute.Z - m_SpotPlace.Z) > 2)
            {
                m_SpotAge = 0;
                m_SpotPlace = absolute;
                m_SpotHeading = heading;
                m_Spot = FoodSpot.At(absolute, heading);
            }
            return m_Spot;
        }

        // The lift tool's frame: the cursor's terrain point (absolute), Shift for fine-tuning, and a
        // confirmed build tracked like any construction command.
        private string PreviewLift(Vector2 cursor, Vector2 viewport, bool overWorld, bool confirm)
        {
            Vector3 worldOrigin = ConstructionCommands.WorldOrigin;
            Vector3? hit = null;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (overWorld && Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) &&
                TryTerrainRay(origin, direction, 40000, out RaycastHit terrain))
                hit = terrain.Position + worldOrigin;
            hit = m_PointAt ?? hit;
            bool placing = m_Lifts.NeedsBottom;
            // Where guests do not come on foot, and no lift yet that brings any up.
            string note = (m_Lifts.Bottom ?? hit) is Vector3 start ? ValleyWalk.NoGuests(start.X, start.Z) : "";
            bool nobody = note.Length > 0 && !ALiftStartsWhereGuestsArrive();
            bool shift = Input.IsKeyDown(KeyCode.LeftShift) || Input.IsKeyDown(KeyCode.RightShift);
            string status = m_Lifts.Update(hit, worldOrigin, confirm, shift, m_Request.IsPending, out CommandReceipt? receipt, out string completion);
            m_ClickRefused = !hit.HasValue || m_Lifts.ClickRefused;
            m_Facts = m_Lifts.Facts;
            if (nobody)
                m_Facts?.Add("Guests", "Nobody walks here from the coach. Start the first lift where they can.");
            if (receipt.HasValue)
                Track(receipt.Value, nobody && !placing ? $"{completion}   ·   {note}" : completion);
            if (nobody && placing)
                return $"{note}. Start the first lift where they can walk to.";
            return nobody && !m_Lifts.ClickRefused && (hit.HasValue || m_Lifts.TopIsFixed) ? $"{status}   ·   {note}" : status;
        }

        // The bus over the coach stop while the first lift is planned: the tool's line only says how far away it is.
        private void ShowArrival()
        {
            if (!m_Lifts.IsActive)
                m_ArrivalAge = ArrivalFrames; // whatever was built or taken away until it is opened again
            if (!m_Valley || !m_Lifts.IsActive || ALiftStartsWhereGuestsArrive())
            {
                m_Arrival.Hide();
                return;
            }
            Vector3 origin = ConstructionCommands.WorldOrigin;
            var above = new Vector3(m_Stop.X - origin.X, GroundTop, m_Stop.Y - origin.Z);
            if (m_StopHeight == null && TryTerrainRay(above, s_Down, GroundTop - GroundBottom, out RaycastHit ground))
                m_StopHeight = ground.Position.Y + origin.Y;
            if (m_StopHeight is float height)
                m_Arrival.Show(new Vector3(above.X, height - origin.Y, above.Z));
            else
                m_Arrival.Hide();
        }

        // Asked again twice a second at most: the answer walks the whole network.
        private FoodSpot m_Spot;
        private Vector3 m_SpotPlace;
        private float m_SpotHeading;
        private int m_SpotAge = 30;
        private const int ArrivalFrames = 30;
        private int m_ArrivalAge = ArrivalFrames;
        private bool m_ArrivalServed;

        private bool ALiftStartsWhereGuestsArrive()
        {
            if (++m_ArrivalAge < ArrivalFrames)
                return m_ArrivalServed;
            m_ArrivalAge = 0;
            m_ArrivalServed = false;
            foreach (BuildingRecord record in m_Construction.Records())
            {
                if (!m_Construction.IsLift(record.Id) ||
                    InternalCalls.Construction_GetOperation(record.Id, out _, out _, out _, out _) == InfoPanel.TooFarForGuests)
                    continue;
                m_ArrivalServed = true;
                break;
            }
            return m_ArrivalServed;
        }

        private void TurnBuilding(float deltaRadians)
        {
            const float twoPi = (float)(2.0 * System.Math.PI);
            m_BuildingHeading = (m_BuildingHeading + deltaRadians) % twoPi;
            if (m_BuildingHeading < 0.0f)
                m_BuildingHeading += twoPi;
            if (m_BuildingHeading < 1e-4f || twoPi - m_BuildingHeading < 1e-4f)
                m_BuildingHeading = 0.0f;
        }

        private void HideGhost(bool meadow = true)
        {
            if (meadow)
                m_Meadow.Hide();
            InternalCalls.BuildPreview_HideBuilding();
            m_Pad.Hide();
        }

        private bool TryTerrainRay(Vector3 origin, Vector3 direction, float length, out RaycastHit hit) =>
            Physics.Raycast(origin, direction, length, out hit) && hit.EntityID == m_Terrain?.ID;

        private static void SetRect(Entity entity, Vector2 position, Vector2 size)
        {
            var rect = entity?.GetComponent<UIRectTransformComponent>();
            if (rect == null)
                return;
            rect.AnchoredPosition = position;
            rect.SizeDelta = size;
        }
    }
}
