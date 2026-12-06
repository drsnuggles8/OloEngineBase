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

        private readonly BuildHistory m_History = new BuildHistory();
        private StrategyCamera m_Camera;
        private BuildingSite m_Site;
        private Entity m_Terrain, m_Ghost;
        private UITextComponent m_Status;
        private int m_PreviousControls;
        private bool m_LeftWasDown;
        private string m_LastStatus;
        private KestrelHud m_Hud;

        /// <summary>The build balance; the HUD shows it as the resort's funds.</summary>
        public long Balance => m_Site?.Balance ?? 0;

        /// <summary>True while a building tool is selected: a click places, not selects.</summary>
        public bool IsToolActive => m_Catalog.Selected >= 0;

        /// <summary>Changes whenever a building is placed, undone or redone.</summary>
        public long PlacementVersion => m_Site?.Version ?? 0;

        /// <summary>Counts this script's ticks, so another script can tell whether
        /// this one has already run in the current tick.</summary>
        public int UpdateCount { get; private set; }

        /// <summary>Whether a tool was active when this tick's input arrived.</summary>
        public bool ToolActiveBeforeInput { get; private set; }

        /// <summary>The buildings placed so far, as the HUD's state seam reads them.</summary>
        public IEnumerable<BuildingRecord> PlacedBuildings()
        {
            if (m_Site == null)
                yield break;
            foreach (BuildingPlacement placement in m_Site.Placements)
                yield return new BuildingRecord(placement.EntityId, placement.Name, placement.Cost, placement.Center, placement.Size);
        }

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
            m_Site = new BuildingSite(10000, SampleNormal);
            m_Catalog.Load(m_History);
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
            if (m_Catalog.RefreshIfStale(m_History))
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
            RefreshBuildingsWhenContentChanges(dt);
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

            string status = $"Undo {m_History.UndoCount}   Redo {m_History.RedoCount}\n{detail}";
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
            if ((pressed & UndoBit) != 0)
                m_History.TryUndo();
            else if ((pressed & RedoBit) != 0)
            {
                m_Catalog.TryRedo(m_History);
                LogCatalogProblem();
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
                return $"{definition.Name}   Cost {definition.Cost:N0}   |   Point at terrain";
            }

            if (confirm)
            {
                // A click pays, through the catalog: it checks the content first, so
                // the charge never uses a definition the fingerprint no longer names,
                // and refused content places nothing (BuildModeChecks drives this path).
                var placed = m_Catalog.TryPlace(m_History, (building, revision) =>
                    new BuildingPlacement(m_Site, building, hit.Position, ShowGhost, revision));
                LogCatalogProblem();
                if (placed == null)
                {
                    HideGhost();
                    return m_Catalog.ToolList;
                }
                if (placed.Value.Placed)
                {
                    HideGhost();
                    BuildingDefinition paid = m_Catalog.SelectedBuilding ?? definition;
                    return $"{paid.Name} placed   |   Paid {placed.Value.Command.Preview().Cost:N0}";
                }
                definition = m_Catalog.SelectedBuilding;
            }

            var placement = new BuildingPlacement(m_Site, definition, hit.Position, ShowGhost, m_Catalog.Revision);

            BuildPreview preview = placement.Preview();
            placement.ShowGhost(preview);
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
