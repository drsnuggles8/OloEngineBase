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

        // The buildings, from the content definitions, and the rules that keep what
        // the build mode charges on the content the fingerprint names. Checked about
        // once a second so an edited definition reaches the tools as it reaches the
        // fingerprint, and before every click or redo that pays.
        private const float ContentCheckSeconds = 1.0f;
        private readonly BuildToolCatalog m_Catalog = new BuildToolCatalog(
            () => GameContent.Revision,
            () => (BuildingCatalog.Load(out string problem), problem));
        private float m_SinceContentCheck;
        private string m_LoggedProblem;

        private readonly ConstructionView m_Construction = new ConstructionView();
        private ulong m_Pending;
        private string m_Completion;
        private string m_CommandMessage;
        private StrategyCamera m_Camera;

        private Entity m_Terrain, m_Ghost;
        private UITextComponent m_Status;
        private int m_PreviousControls;
        private bool m_LeftWasDown;
        private string m_LastStatus;
        private KestrelHud m_Hud;

        /// <summary>True while a building tool is selected: a click places, not selects.</summary>
        public bool IsToolActive => m_Catalog.Selected >= 0;

        /// <summary>Changes whenever a building is placed, undone or redone.</summary>
        public long PlacementVersion => m_Construction.Version;

        /// <summary>Counts this script's ticks, so another script can tell whether
        /// this one has already run in the current tick.</summary>
        public int UpdateCount { get; private set; }

        /// <summary>Whether a tool was active when this tick's input arrived.</summary>
        public bool ToolActiveBeforeInput { get; private set; }

        /// <summary>The buildings placed so far, as the HUD's state seam reads them.</summary>
        public IEnumerable<BuildingRecord> PlacedBuildings() => m_Construction.Records();

        private void OnCreate()
        {
            m_Terrain = FindEntityByName("Prototype Massif");
            float height = TryTerrainRay(new Vector3(0, GroundTop, 0), s_Down, GroundTop - GroundBottom,
                                         out RaycastHit start) ? start.Position.Y : 350;
            m_Camera = new StrategyCamera(new StrategyCameraSettings
            {
                MinFocus = new Vector2(-4990),
                MaxFocus = new Vector2(4990),
                MinDistance = 20,
                MaxDistance = 17000,
                GroundBottom = GroundBottom,
                GroundTop = GroundTop
            }, Vector2.Zero, height, 0, 1.0f, 600);
            m_Status = FindEntityByName("Build Status")?.GetComponent<UITextComponent>();
            m_Catalog.Load();
            LogCatalogProblem();
        }

        // Refused or absent content is an error once per distinct reason, not once a frame.
        private void LogCatalogProblem()
        {
            if (m_Catalog.Problem != null && m_Catalog.Problem != m_LoggedProblem)
                Debug.LogError($"[Kestrel] The build mode has no buildings to place: {m_Catalog.Problem}");
            m_LoggedProblem = m_Catalog.Problem;
        }

        private void RefreshBuildingsIfStale()
        {
            if (m_Catalog.RefreshIfStale())
                LogCatalogProblem();
        }

        private void RefreshBuildingsWhenContentChanges(float dt)
        {
            m_SinceContentCheck += dt;
            if (m_SinceContentCheck < ContentCheckSeconds)
                return;
            m_SinceContentCheck = 0;
            RefreshBuildingsIfStale();
        }

        private void OnUpdate(float dt)
        {
            ++UpdateCount;
            PollCommand();
            RefreshBuildingsWhenContentChanges(dt);
            m_Construction.Refresh(m_Catalog);
            ToolActiveBeforeInput = m_Catalog.Selected >= 0;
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
            UpdateToolAndHistory(overViewport);

            string detail = m_Catalog.ToolList;
            if (m_Catalog.Selected >= 0)
                detail = PreviewAndConfirm(cursor, viewport, overWorld, confirm);
            else
                HideGhost();

            string status = $"Undo {m_Construction.Undo}   Redo {m_Construction.Redo}   {m_CommandMessage}\n{detail}";
            if (m_Status != null && status != m_LastStatus)
            {
                m_Status.Text = status;
                m_LastStatus = status;
            }

            m_Camera.StepFromInput(this, dt, cursor, viewport);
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
            if (Input.IsKeyDown(KeyCode.Escape))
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

            int pressed = controls & ~m_PreviousControls;
            m_PreviousControls = controls;
            if (!active)
                return;

            for (int key = 0; key < BuildToolCatalog.ToolKeys; ++key)
            {
                if ((pressed & (1 << key)) != 0)
                    m_Catalog.PressKey(key);
            }
            if ((pressed & EscapeBit) != 0)
                m_Catalog.Cancel();
            if (m_Pending != 0)
                return;
            ulong selected = m_Hud?.SelectedBuildingId ?? 0;
            if ((pressed & UndoBit) != 0)
                Track(ConstructionCommands.Undo(), "Construction undone");
            else if ((pressed & RedoBit) != 0)
                Track(ConstructionCommands.Redo(), "Construction redone at current price");
            else if ((pressed & TestBit) != 0)
                Track(ConstructionCommands.Test(selected), "Test run started");
            else if ((pressed & OpenBit) != 0)
                Track(ConstructionCommands.Open(selected), "Building opened");
            else if ((pressed & CloseBit) != 0)
                Track(ConstructionCommands.Close(selected), "Building closed");
            else if ((pressed & DemolishBit) != 0)
                Track(ConstructionCommands.Demolish(selected), "Building demolished");
            else if ((pressed & ModifyBit) != 0)
                ModifySelected(selected);
        }

        private void ModifySelected(ulong selected)
        {
            RefreshBuildingsIfStale();
            if (m_Catalog.SelectedBuilding == null || selected == 0)
            {
                m_CommandMessage = "Select a building and a replacement tool";
                return;
            }
            foreach (BuildingRecord record in m_Construction.Records())
            {
                if (record.Id != selected)
                    continue;
                Track(ConstructionCommands.Place(m_Catalog.SelectedBuilding, m_Catalog.Revision, record.Center, selected), "Building modified");
                return;
            }
            m_CommandMessage = "Select a building to modify";
        }

        private void Track(CommandReceipt receipt, string completion)
        {
            m_Pending = receipt.Id;
            m_Completion = completion;
            m_CommandMessage = receipt.Reason ?? "Construction command queued";
        }

        private void PollCommand()
        {
            if (m_Pending == 0)
                return;
            CommandStatus outcome = GameCommands.GetStatus(m_Pending);
            if (outcome == CommandStatus.Queued)
                return;
            m_CommandMessage = outcome switch
            {
                CommandStatus.Applied => m_Completion,
                CommandStatus.Refused => GameCommands.GetRefusalReason(m_Pending),
                _ => "Construction command outcome is unavailable"
            };
            m_Pending = 0;
        }

        private string PreviewAndConfirm(Vector2 cursor, Vector2 viewport, bool overViewport, bool confirm)
        {
            BuildingDefinition definition = m_Catalog.SelectedBuilding;
            var uv = new Vector2(cursor.X / viewport.X, 1 - cursor.Y / viewport.Y);
            if (!overViewport || !Camera.RenderedScreenToWorldRay(uv, out Vector3 origin, out Vector3 direction) ||
                !TryTerrainRay(origin, direction, 40000, out RaycastHit hit))
            {
                HideGhost();
                return $"{definition.Name}   Cost {definition.Cost:N0}   |   Point at terrain";
            }

            if (confirm && m_Pending == 0)
            {
                RefreshBuildingsIfStale();
                definition = m_Catalog.SelectedBuilding;
                if (definition == null)
                {
                    HideGhost();
                    return m_Catalog.ToolList;
                }
                Track(ConstructionCommands.Place(definition, m_Catalog.Revision, hit.Position), $"{definition.Name} placed");
            }

            var footprint = new BuildFootprint(new Vector2(hit.Position.X, hit.Position.Z), new Vector2(definition.Size.X * 0.5f, definition.Size.Z * 0.5f));
            BuildValidity validityEstimate = footprint.CheckSlope(SampleNormal, 0.9510565f);
            if (validityEstimate == BuildValidity.Valid)
            {
                if (m_Construction.Overlaps(footprint))
                    validityEstimate = BuildValidity.Occupied;
                else if (definition.Cost > 0 && definition.Cost > m_Construction.Cash)
                    validityEstimate = BuildValidity.Unaffordable;
            }
            var preview = new BuildPreview(validityEstimate, definition.Cost);
            var center = new Vector3(hit.Position.X, hit.Position.Y + definition.Size.Y * 0.5f, hit.Position.Z);
            ShowGhost(center, definition.Size, preview.CanCommit);
            string validity = preview.Validity switch
            {
                BuildValidity.Valid => "Valid",
                BuildValidity.TooSteep => "Too steep",
                BuildValidity.Occupied => "Overlaps a building",
                BuildValidity.Unaffordable => "Insufficient balance",
                _ => "Footprint leaves terrain"
            };
            return $"{definition.Name}   Cost {preview.Cost:N0}   |   {validity}";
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
            var color = valid ? new Vector4(0.04f, 0.92f, 0.29f, 1) : new Vector4(0.95f, 0.02f, 0.06f, 1);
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

        private Vector3? SampleNormal(Vector2 point)
        {
            var origin = new Vector3(point.X, GroundTop, point.Y);
            return TryTerrainRay(origin, s_Down, GroundTop - GroundBottom, out RaycastHit hit) ? hit.Normal : (Vector3?)null;
        }

        private bool TryTerrainRay(Vector3 origin, Vector3 direction, float length, out RaycastHit hit) =>
            Physics.Raycast(origin, direction, length, out hit) && hit.EntityID == m_Terrain?.ID;
    }
}
