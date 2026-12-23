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
        private readonly RunTool m_Run = new RunTool();
        // A hint from the build mode itself ("Select a building ..."), shown instead of the outcome.
        private string m_Hint;
        // The placed building the request in flight concerns, or 0.
        private ulong m_RequestSubject;
        private StrategyCamera m_Camera;

        private Entity m_Terrain, m_Ghost;
        private UIPanelComponent m_Readout;
        private UITextComponent m_Status;
        private UITextComponent m_Controls;
        private int m_StyledVersion = -1;
        private string m_OrdinaryControls;
        private bool m_TrailControls, m_RunControls;
        private Vector2 m_Base;
        private float m_AccessRadius;
        private bool m_Valley;
        private uint[] m_Staffing;
        private ulong[] m_ClockNow;
        private int m_PreviousControls;
        private bool m_LeftWasDown;
        private string m_LastStatus;
        private KestrelHud m_Hud;

        /// <summary>True when a map click places a building, lift or trail point.</summary>
        public bool IsToolActive => m_Catalog.Selected >= 0 || m_Trail.Active || m_Run.Active || m_Lifts.IsActive;
        private bool m_NameInputAtStart;
        // The HUD may poll either side of our update. Keep ownership on
        // the closing tick even after Enter or Escape clears the field.
        internal bool NamingOwnsTick(int tick) => UpdateCount == tick ? m_NameInputAtStart || m_Trail.Naming || m_Run.Naming : m_Trail.WantsKeyboard || m_Run.WantsKeyboard;
        internal ulong TrailRating => m_Trail.Rating;
        internal bool DrawingTrail => m_Trail.Active;
        /// <summary>The kind of toboggan run being drawn, or null.</summary>
        internal string DrawingRun => m_Run.DefinitionId;
        /// <summary>The numbers of the piste being drawn and what is wrong with it, for the card on the map, and the
        /// place it belongs to: null for the pointer.</summary>
        internal string TrailCard => m_Trail.Active && !m_Trail.Naming ? m_Trail.Card : m_Run.Card;
        internal Vector3? TrailCardPlace => m_Run.Active ? m_Run.CardPlace : m_Trail.CardPlace;

        internal bool SelectBuiltRoute(ulong id)
        {
            if (m_Request.IsPending || m_Hud == null || !m_Construction.HasActions(id))
                return false;
            m_Catalog.Cancel();
            m_Trail.Cancel();
            m_Run.Cancel();
            HideGhost();
            m_Lifts.Cancel();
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
                case "Groom":
                    if (m_Construction.Snow.HasOrder(id))
                        Track(m_Construction.Snow.Cycle(id), "Grooming priority changed", id);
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
                case "Undo":
                    Track(ConstructionCommands.Undo(id), "Construction undone", id);
                    break;
                case "Demolish":
                    Track(ConstructionCommands.Demolish(id), "Construction demolished", id);
                    break;
                case "Edit":
                    if (m_Construction.IsRun(id))
                    {
                        EditRun(id);
                        return;
                    }
                    if (!m_Trail.Edit(id))
                    {
                        m_Hud?.Notice("Piste unavailable. Select it again in Built.");
                        return;
                    }
                    m_Catalog.Cancel();
                    m_Lifts.Cancel();
                    HideGhost();
                    m_Hint = null;
                    m_RequestSubject = id;
                    m_Hud?.SelectConstruction(0);
                    m_Hud?.Notice("Drag a point to move it, or click the piste to add one. Enter changes it.");
                    break;
            }
        }

        private void EditRun(ulong id)
        {
            if (!m_Run.Edit(id))
            {
                m_Hud?.Notice("This run is gone. Select it again in Built.");
                return;
            }
            m_Catalog.Cancel();
            m_Lifts.Cancel();
            m_Trail.Cancel();
            HideGhost();
            m_Hint = null;
            m_RequestSubject = id;
            m_Hud?.SelectConstruction(0);
            m_Hud?.Notice("Drag a point, or click the run to add one. Enter changes it.");
        }

        /// <summary>Draw a toboggan run of this kind (#2185).</summary>
        internal void SelectRun(string definitionId)
        {
            if (m_Request.IsPending)
                return;
            m_Catalog.Cancel();
            HideGhost();
            m_Hud?.SelectConstruction(0);
            m_Lifts.Cancel();
            m_Trail.Cancel();
            m_Run.Start(definitionId);
            m_Hint = null;
            m_RequestSubject = 0;
        }

        internal void SelectTrail()
        {
            if (m_Request.IsPending)
                return;
            m_Catalog.Cancel();
            HideGhost();
            m_Hud?.SelectConstruction(0);
            m_Lifts.Cancel();
            m_Run.Cancel();
            m_Trail.Start();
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
            m_Run.Cancel();
            m_Lifts.Cancel();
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
            m_Run.Cancel();
            m_Catalog.Cancel();
            m_Hint = null;
            return true;
        }

        /// <summary>Counts this script's ticks, so another script can tell whether
        /// this one has already run in the current tick.</summary>
        public int UpdateCount { get; private set; }

        /// <summary>Whether a tool was active when this tick's input arrived.</summary>
        public bool ToolActiveBeforeInput { get; private set; }

        internal const float OpeningDistance = 500;
        private Vector3 m_Focus;

        /// <summary>Turns the camera to a place on the mountain, at the opening view's distance. A look, not
        /// a command: nothing the simulation reads changes.</summary>
        internal void LookAt(Vector3 absolute)
        {
            Vector3 origin = ConstructionCommands.WorldOrigin;
            Vector3 focus = m_Focus;
            m_Focus = new Vector3(absolute.X - origin.X, absolute.Y - origin.Y, absolute.Z - origin.Z);
            ViewFrom(OpeningDistance);
            m_Focus = focus;
        }

        /// <summary>Looks at the opening view's place from <paramref name="distance"/> metres.</summary>
        internal void ViewFrom(float distance)
        {
            m_Camera = new StrategyCamera(new StrategyCameraSettings
            {
                MinFocus = new Vector2(-4990),
                MaxFocus = new Vector2(4990),
                MinDistance = 20,
                MaxDistance = 17000,
                GroundBottom = GroundBottom,
                GroundTop = GroundTop
            }, new Vector2(m_Focus.X, m_Focus.Z), m_Focus.Y, 0, 1.0f, distance);
        }

        private void OnCreate()
        {
            m_Terrain = FindEntityByName("Prototype Massif");
            m_Valley = InternalCalls.Construction_GetBase(out m_Base, out m_AccessRadius);
            var focus = m_Valley ? new Vector2(m_Base.X + 20, m_Base.Y - 120) : Vector2.Zero;
            float height = TryTerrainRay(new Vector3(focus.X, GroundTop, focus.Y), s_Down, GroundTop - GroundBottom,
                                         out RaycastHit start) ? start.Position.Y : 150;
            m_Focus = new Vector3(focus.X, height, focus.Y);
            ViewFrom(m_Valley ? OpeningDistance : 600);
            m_Readout = FindEntityByName("Build Readout")?.GetComponent<UIPanelComponent>();
            m_Status = FindEntityByName("Build Status")?.GetComponent<UITextComponent>();
            m_Controls = FindEntityByName("Build Controls")?.GetComponent<UITextComponent>();
            m_OrdinaryControls = m_Controls?.Text;
            ApplyStyle();
            m_Catalog.Load();
            LogCatalogProblem();
        }

        // Loose editor Play has no package launcher. F6 explicitly opts an empty
        // valley into the same lab before the first morning.
        private string ValleyStatus(bool active)
        {
            bool lab = GameState.ReadColumn("Kestrel.LiftPolicy", "Staffing", ref m_Staffing) == 1 && m_Staffing[0] == 1;
            if (lab)
                return "First Descent lab   ·   Test operators   ·   Guests arrive 08:30 to 11:30";
            if (GameState.GetRowCount("Kestrel.ConstructionRecords") != 0 ||
                GameState.ReadColumn("Kestrel.Clock", "Now", ref m_ClockNow) != 1 || m_ClockNow[0] >= 30300)
                return "Sandbox   ·   Lift details show operator coverage";
            if (active && Input.IsKeyJustPressed(KeyCode.F6) && !m_Request.IsPending)
            {
                // SatisfyStaffingCommand is two u32s, enabled followed by reserved.
                var staff = GameCommands.Submit("Kestrel.Test.SatisfyLiftStaffing", 1UL);
                Track(staff, "First Descent lab");
                if (staff.Accepted)
                    GameCommands.Submit("Kestrel.AdvanceTo", new AdvanceRequest(30300, 0));
            }
            return "Sandbox   ·   F6 start First Descent lab with test operators";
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
            // A compact card in the mockups' type scale (#2071): the status over the key help.
            if (KestrelChrome.HasForm)
                KestrelChrome.Dress(m_Readout, UiPart.Station, UiPaint.Title);
            else
                KestrelChrome.Card(m_Readout);
            KestrelChrome.Strong(m_Status);
            KestrelChrome.Small(m_Controls);
            if (KestrelChrome.HasForm)
                foreach (var line in new[] { m_Status, m_Controls })
                    if (line != null)
                        line.Color = KestrelChrome.Paint(UiPart.Station, UiPaint.Title).Ink;
            m_LaidReadout = default;
            LayReadout();
        }

        private (string Status, string Controls, float Growth, int Layout) m_LaidReadout;
        private readonly WidgetVisibility m_Visibility = new WidgetVisibility();

        // Bottom left, growing upwards with its words and the player's text size (#2097). Where a panel at
        // the right edge needs part of its width it is narrower; the key help then goes while it would make
        // the readout taller than it was (Settings > Controls has every key).
        private void LayReadout()
        {
            var now = (m_LastStatus, m_Controls?.Text, UiText.Growth, HudLayout.Revision);
            if (now.Equals(m_LaidReadout))
                return;
            float pad = KestrelChrome.HasForm ? 14 : 12, full = HudLayout.Grow(520, 0.62f), width = System.Math.Min(full, HudLayout.FreeRight - 12);
            (float Status, float Controls, float Height) Size(float inner, bool help)
            {
                float status = UiText.Wrap(m_Status, inner, 28), controls = help ? UiText.Wrap(m_Controls, inner, 30) + 4 : 0;
                return (status, controls, System.Math.Max(80, 10 + status + controls + 8));
            }
            var rest = Size(full - 2 * pad, true);
            var laid = width < full - 0.5f ? Size(width - 2 * pad, true) : rest;
            bool withHelp = laid.Height <= rest.Height + 0.5f;
            if (!withHelp)
                laid = Size(width - 2 * pad, false);
            SetRect(m_Readout?.Entity, new Vector2(12, -12), new Vector2(width, laid.Height));
            m_Visibility.SetShown(m_Controls?.Entity, withHelp);
            if (withHelp)
                m_Visibility.Place(m_Controls?.Entity, new Vector2(12 + pad, -20), new Vector2(width - 2 * pad, laid.Controls - 4));
            SetRect(m_Status?.Entity, new Vector2(12 + pad, -20 - laid.Controls), new Vector2(width - 2 * pad, laid.Status));
            HudLayout.Set(readoutTop: HudLayout.Canvas.Y - 12 - laid.Height, readoutRight: 12 + width, toolsBottom: HudLayout.Canvas.Y - 12 - rest.Height);
            m_LaidReadout = (m_LastStatus, m_Controls?.Text, UiText.Growth, HudLayout.Revision);
        }

        private void OnUpdate(float dt)
        {
            ++UpdateCount;
            if (m_StyledVersion != KestrelStyle.Version)
                ApplyStyle();
            if (m_Request.Poll())
            {
                m_Trail.Outcome(m_Request);
                m_Run.Outcome(m_Request);
                m_Hint = null;
                NoteOutcome();
            }
            RefreshBuildingsWhenContentChanges(dt);
            m_Construction.Refresh(m_Catalog);
            ToolActiveBeforeInput = IsToolActive;
            m_NameInputAtStart = m_Trail.WantsKeyboard || m_Run.WantsKeyboard;
            // An Escape a tool or the piste name field takes is not the pause menu's (#1759).
            if ((ToolActiveBeforeInput || m_NameInputAtStart) && Input.IsKeyJustPressed(KeyCode.Escape))
                Input.ConsumeKeyPress(KeyCode.Escape);
            Vector2 cursor = Input.GetMousePosition();
            Vector2 viewport = Input.GetWindowSize();
            if (viewport.X <= 0 || viewport.Y <= 0)
                return;

            if (m_Hud == null)
                m_Hud = FindEntityByName("Kestrel HUD")?.As<KestrelHud>();
            bool overViewport = StrategyCamera.IsOverViewport(cursor, viewport);
            // A click on a HUD widget belongs to the HUD, never to the world.
            bool overWorld = overViewport && !(m_Hud?.IsPointerOverHud(cursor, viewport) ?? false);
            bool left = Input.IsMouseButtonDown(0);
            bool confirm = overWorld && left && !m_LeftWasDown &&
                           !Input.IsMouseButtonDown(1) && !Input.IsMouseButtonDown(2);
            m_LeftWasDown = left;
            bool naming = m_NameInputAtStart;
            // Still sample the controls while renaming. Holding Escape into
            // the next tick should cancel the rename only, not the sketch.
            UpdateToolAndHistory(overViewport && !naming);

            string detail = m_Valley && !IsToolActive ? ValleyStatus(overViewport && !naming) : m_Catalog.ToolList + "   L Lift";
            if (m_Trail.Active || m_Run.Active)
            {
                Vector3? hitPoint = null;
                var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
                if (overWorld && Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction))
                {
                    m_Trail.Eye = m_Run.Eye = origin + ConstructionCommands.WorldOrigin;
                    if (TryTerrainRay(origin, direction, 40000, out RaycastHit hit))
                        hitPoint = hit.Position + ConstructionCommands.WorldOrigin;
                }
                detail = m_Run.Active ? m_Run.Update(hitPoint, confirm, overViewport, m_Request) : m_Trail.Update(hitPoint, confirm, overViewport, m_Request);
                // Undo or redo can change the subject while a sketch stays active.
                if ((m_Trail.SubmittedSubject ?? m_Run.SubmittedSubject) is ulong subject)
                    TrackSubject(subject);
            }
            else if (m_Lifts.IsActive)
            {
                HideGhost();
                detail = PreviewLift(cursor, viewport, overWorld, confirm);
            }
            else if (m_Catalog.Selected >= 0)
                detail = PreviewAndConfirm(cursor, viewport, overWorld, confirm);
            else
                HideGhost();

            // The undo count is what an undo can still reverse, not the stack's depth:
            // opened steps and steps something relies on are passed over.
            string status = m_Trail.Active || m_Run.Active || (m_Lifts.IsActive && detail.Contains("\n")) ? detail :
                $"Undo {m_Construction.Undoable}   Redo {m_Construction.Redo}   {m_Hint ?? m_Request.Message}\n{detail}";
            if (m_Status != null && status != m_LastStatus)
            {
                m_Status.Text = status;
                m_LastStatus = status;
            }
            if (m_Controls != null && (m_TrailControls != m_Trail.Active || m_RunControls != m_Run.Active))
            {
                m_TrailControls = m_Trail.Active;
                m_RunControls = m_Run.Active;
                m_Controls.Text = m_RunControls
                    ? "Click adds a point   ·   Backspace takes back   ·   Enter build   ·   Drag a point: wider curve\n" +
                      "Drag its outer handle or [ ]: height of the wall   ·   V waves after the point\n" +
                      "X next point   ·   Del remove   ·   F2 name   ·   Esc cancel"
                    : m_TrailControls
                    ? "Click adds a point   ·   F finish at the bottom station   ·   Backspace takes back   ·   Enter build\n" +
                      "Drag a point or a side   ·   X next point   ·   Del remove   ·   [ ] width\n" +
                      "R difficulty   ·   F2 name   ·   Esc cancel"
                    : m_OrdinaryControls;
            }
            LayReadout();

            if (!naming && !m_Trail.Naming && !m_Run.Naming)
                m_Camera.StepFromInput(this, dt, cursor, viewport, m_Hud?.TakesWheel(cursor, viewport) == true);
        }

        private void UpdateToolAndHistory(bool active)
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
            // B for toboggans; again for the next kind the content offers.
            if (active && !control && Input.IsKeyJustPressed(KeyCode.B))
            {
                string[] kinds = RunTool.Kinds();
                if (kinds.Length > (m_Run.Active ? 1 : 0))
                    SelectRun(kinds[(System.Array.IndexOf(kinds, m_Run.DefinitionId) + 1) % kinds.Length]);
            }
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

            int pressed = controls & ~m_PreviousControls;
            m_PreviousControls = controls;
            if (!active && !m_NameInputAtStart)
                pressed &= EscapeBit;
            if (m_NameInputAtStart || pressed == 0)
                return;

            for (int key = 0; key < BuildToolCatalog.ToolKeys; ++key)
            {
                if ((pressed & (1 << key)) != 0)
                {
                    m_Trail.Cancel();
                    m_Run.Cancel();
                    m_Catalog.PressKey(key);
                    m_Lifts.Cancel();
                }
            }
            if ((pressed & LiftBit) != 0)
            {
                m_Trail.Cancel();
                m_Run.Cancel();
                m_Catalog.Cancel();
                m_Hint = m_Lifts.Cycle();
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
                m_Trail.Cancel();
                m_Run.Cancel();
                m_Catalog.Cancel();
                m_Lifts.Cancel();
            }
            if (m_Request.IsPending)
                return;
            ulong selected = m_Hud?.SelectedBuildingId ?? 0;
            if ((pressed & UndoBit) != 0)
                Track(ConstructionCommands.Undo(IsToolActive ? 0 : selected), "Construction undone", IsToolActive ? 0 : selected);
            else if ((pressed & RedoBit) != 0)
                Track(ConstructionCommands.Redo(), "Construction redone at current price");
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
                m_Hint = "Select a building and a replacement tool";
                return;
            }
            foreach (BuildingRecord record in m_Construction.Records())
            {
                if (record.Id != selected)
                    continue;
                ConstructionCommands.PlacementRefusal(m_Catalog.SelectedBuilding, record.Center, out _, out ConstructionCommands.Uses uses);
                Track(ConstructionCommands.Place(m_Catalog.SelectedBuilding, record.Center, uses, selected), "Building modified", selected);
                return;
            }
            m_Hint = "Select a building to modify";
        }

        private void Track(CommandReceipt receipt, string completion, ulong subject = 0)
        {
            if (!m_Request.Track(receipt, completion))
                return;
            TrackSubject(subject);
        }

        private void TrackSubject(ulong subject)
        {
            m_RequestSubject = subject;
            m_Hint = null;
            // A refusal at submission is an outcome already.
            if (m_Request.State == BuildRequestState.Refused)
                NoteOutcome();
        }

        // The Built tab's refusal per building: a refused command about a building records
        // its reason there, and a later applied command about the same building clears it.
        private void NoteOutcome()
        {
            if (m_TestRequest)
            {
                m_TestRequest = false;
                if (m_Request.State == BuildRequestState.Applied)
                    m_Hud?.TestStarted(m_RequestSubject);
                else
                    m_Hud?.Notice("Test failed. " + m_Request.Message);
            }
            else if (m_Request.State == BuildRequestState.Refused && m_RequestSubject != 0)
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
            if (!overViewport || !Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) ||
                !TryTerrainRay(origin, direction, 40000, out RaycastHit hit))
            {
                HideGhost();
                return $"{definition.Name}   Cost {KestrelMoney.FormatMoney(definition.Cost)}   |   Point at terrain";
            }

            Vector3 worldOrigin = ConstructionCommands.WorldOrigin;
            Vector3 absoluteHit = hit.Position + worldOrigin;
            if (confirm && !m_Request.IsPending)
            {
                RefreshBuildingsIfStale();
                definition = m_Catalog.SelectedBuilding;
                if (definition == null)
                {
                    HideGhost();
                    return m_Catalog.ToolList;
                }
                // The quote names the grading and forest clearing under the footprint; the
                // placement sends them, and the module refuses it if they no longer match.
                ConstructionCommands.PlacementRefusal(definition, absoluteHit, out _, out ConstructionCommands.Uses uses);
                Track(ConstructionCommands.Place(definition, absoluteHit, uses), $"{definition.Name} placed");
            }

            string refusal = ConstructionCommands.PlacementRefusal(definition, absoluteHit, out float centerY, out _);
            centerY = refusal == null ? centerY - worldOrigin.Y : hit.Position.Y + definition.Size.Y * 0.5f;
            ShowGhost(new Vector3(hit.Position.X, centerY, hit.Position.Z), definition.Size, refusal == null);
            string verdict = refusal ??
                             (BuildingService.ServesFood(definition.Id) ? BuildingService.SiteHint(FoodStop.At(absoluteHit)) : "Valid");
            return $"{definition.Name}   Cost {KestrelMoney.FormatMoney(definition.Cost)}   |   {verdict}";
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
            bool outside = false;
            if (m_Valley && m_Lifts.NeedsBottom && hit.HasValue)
            {
                float dx = hit.Value.X - m_Base.X, dz = hit.Value.Z - m_Base.Y;
                outside = dx * dx + dz * dz > m_AccessRadius * m_AccessRadius;
            }
            bool shift = Input.IsKeyDown(KeyCode.LeftShift) || Input.IsKeyDown(KeyCode.RightShift);
            string status = m_Lifts.Update(hit, worldOrigin, confirm, shift, m_Request.IsPending, out CommandReceipt? receipt, out string completion);
            if (receipt.HasValue)
                Track(receipt.Value, completion);
            // A line outside the base can still be a transfer lift.
            return outside ? "Guests on foot do not come this far. A piste or another lift can bring them." : status;
        }

        private void ShowGhost(Vector3 center, Vector3 buildingSize, bool valid)
        {
            // A rejected footprint is raised so an existing building cannot
            // hide the feedback at the exact same site.
            var position = center;
            var size = buildingSize;
            if (!valid)
            {
                position.Y += 9.0f - buildingSize.Y * 0.5f;
                size.Y = 0.7f;
            }
            var color = valid ? KestrelStyle.Preview : KestrelStyle.Invalid;
            if (m_Ghost == null)
            {
                m_Ghost = Scene.CreateBuildBox("Placement preview", position, size, color, runtimeOwned: true);
                return;
            }

            m_Ghost.Translation = position;
            m_Ghost.GetComponent<TransformComponent>().Scale = size;
            m_Ghost.GetComponent<MaterialComponent>().AlbedoColor = color;
        }

        private void HideGhost()
        {
            Entity.Destroy(m_Ghost);
            m_Ghost = null;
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
