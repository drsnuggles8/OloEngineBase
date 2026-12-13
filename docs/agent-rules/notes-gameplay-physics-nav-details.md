# Subsystem notes — gameplay, physics, navigation, terrain

> The rules from this guide, without the stories: [notes-gameplay-physics-nav.md](notes-gameplay-physics-nav.md).

Accumulated gotchas from dialogue/quest, inventory, Jolt joints and ragdolls, Detour navigation,
and terrain/foliage work. Reference notes, not failure postmortems — see [README.md](README.md).

Salvaged from worktree-scoped memory (see `docs/process/task-loop.md` Phase 7 for why that is now
the wrong destination).

---

## 1. Two `JPH::PhysicsSystem` instances exist; only one is ever stepped

`Physics3DSystem` (`Physics3D/Physics3DSystem.{h,cpp}`) owns an `m_PhysicsSystem` that **nothing
ever calls `Update()` on**. The system actually simulated is `JoltScene::m_JoltSystem`, stepped
from `JoltScene::Simulate()`.

Before #540 this meant a project's `PhysicsSettings` — gravity, solver iterations, Baumgarte, sleep
thresholds, fixed timestep — reached the dead system and had **zero effect** on the simulation,
while `SetSettings()` logged "Physics settings applied successfully". Only
`MaxBodies`/`MaxBodyPairs`/`MaxContactConstraints` reached the live sim, because
`JoltScene::InitializeJolt()` read them directly at init.

**Before wiring any new `PhysicsSettings` field, confirm it reaches
`JoltScene::InitializeJolt()`** — not just `Physics3DSystem::UpdatePhysicsSystemSettings()`, where
the plausible-looking helper lives. There is no live-update path for either; settings are read once
at init.

## 2. The physics lifecycle path is `Scene::`, not `JoltScene::`

`Scene::OnPhysics3DStart()` / `OnPhysics3DStop()` are canonical — they iterate the registry
directly. `JoltScene::OnRuntimeStart()` / `OnRuntimeStop()` are **dead code** with no caller in
`src/`, `OloRuntime` or `OloEditor`. `FunctionalTest::EnablePhysics3D()` calls the `Scene::` pair.

Any new physics-lifecycle hook goes in `Scene::OnPhysics3DStart/Stop`. Two related rules:

- `OnComponentAdded<Rigidbody3DComponent>` / `<PhysicsJoint3DComponent>` create the Jolt body or
  constraint **immediately** once `m_JoltScene->IsInitialized()`. To author bodies/colliders/joints
  at start without redundant creation and "already exists" warnings, run the authoring pass
  **before** `m_JoltScene->Initialize()` — the hooks then no-op and the normal loops build
  everything once.
- **Add the collider component before the `Rigidbody3DComponent`**, so the body resolves its shape.
  A body with no collider silently falls back to a 1×1×1 box (with a warning) via
  `JoltShapes::CreateShapeForEntity`.

## 3. Adding a `JointType3D` value or a joint field — three footguns the checklist misses

1. **Two hardcoded upper-bound guards must be bumped**, or the new enum value silently fails to
   deserialize and to set from Lua. There is no `Count` sentinel; both reference the literal last
   enumerator:
   - `Scene/SceneSerializer.cpp` — `jointTypeInt <= static_cast<i32>(JointType3D::<last>)`
   - `Scripting/Lua/LuaScriptGlue.cpp` — `v <= static_cast<int>(JointType3D::<last>)`
2. **SaveGame fields append as a new tail.** `SaveGameComponentSerializer::Serialize` for this
   component is a chain of `if (ar.AtEnd())` back-compat tails. A new field goes *after* the last
   one: an `ar <<` in the save branch **and** a matching `if (ar.AtEnd()) {defaults} else {ar << …}`
   probe plus sanitize in the load branch. Miss the probe and old save-games crash or misread.
3. **Pulley fixed points are authored in WORLD space** (`m_PulleyFixedPointA/B`), unlike every other
   anchor on the component, which is body-local — they are level-fixed hooks. Jolt's
   `mMaxLength = -1` is an "auto = current length" sentinel (a rope that contracts but cannot
   extend); **preserve negatives through sanitize**.

> **Gear / RackAndPinion are body-to-body v1, without drift correction.** Each entity has exactly
> one `PhysicsJoint3DComponent`, so there is no way to reference the companion Hinge/Slider entities
> that Jolt's `SetConstraints` wants for numerical-drift cancellation. Referencing two other joint
> entities is its own design. **Testing trick:** the coupling constraint alone demonstrates the
> velocity/position relationship without companions — disable gravity, start the driving body
> purely on-axis (pure-Z spin for gear, pure-X slide for rack), then read the driven body's rotation
> from the `TransformComponent` quaternion (`2*atan2(q.z, q.w)` for a pure-Z spin).

`PathConstraint` is deferred — it needs a variable-length spline serialized as a point list, a
heavier authoring problem.

## 4. Ragdolls are expanded into ordinary ECS physics, not `JPH::Ragdoll`

`JoltScene::CreateRagdoll` expands `RagdollComponent` into components the existing Rigidbody3D /
collider / PhysicsJoint3D infrastructure already realises:

- The skeleton comes from `m_Skeleton` (runtime `Ref`, not serialized) or the `SkeletonComponent`
  on `m_SkeletonEntity` (`0` = self). Bone entities are found by tag == bone name via
  `BoneEntityUtils::FindBoneEntityIds`.
- **Pass A** — bones without a `Rigidbody3DComponent` get a generated Dynamic body plus a
  `SphereCollider3DComponent`. A pre-authored body is kept, so **authoring the root bone Static
  anchors the ragdoll to the world**.
- **Pass B** — each parent→child link gets a `SwingTwist` joint on the **child**,
  `CollideConnected=false`, **pivoting at the parent bone's origin**
  (`localAnchorA = invChildRot*(parentPos−childPos)`, `localAnchorB = 0`, twist along the bone).
  A single COM-centred bone with pivot == COM would not swing under gravity.
- `DestroyAllRagdolls` (called first in `Scene::OnPhysics3DStop`) removes exactly the generated
  entities, restoring the authored scene.

Body and joint creation compose the ancestor transforms so both sides of the joint
start at the same world-space pivot. Physics-to-animation writeback, blend modes,
mid-game toggles, per-bone capsule fitting and anatomical joint placement remain deferred.

## 5. Detour returns a partial path as *success*

`dtNavMeshQuery::findPath` returns a path to the **nearest reachable** poly and sets
`DT_PARTIAL_RESULT` when the target is off-navmesh or in a disconnected region. It is not a
failure. `NavMeshQuery::FindPath` used to check only `dtStatusFailed || npolys == 0`, so an agent
walked to the closest point while `BTMoveTo` — checking arrival against the raw, never-reached
target — re-issued the same target and returned `Running` **forever**.

The shape of the fix, and the contract for any future nav consumer:

- `FindPath` returns `enum class FindPathResult { Failed, Partial, Complete }`, with Partial
  detected via `dtStatusDetail(status, DT_PARTIAL_RESULT)`.
- `NavAgentComponent` carries a runtime `m_TargetUnreachable` flag (`OLO_SERIALIZE(Skip)`).
- `NavigationSystem` latches it on Failed/Partial, **keeps `m_HasTarget` set** so the terminal state
  is observable, and stops recomputing — otherwise it re-runs `FindPath` every frame.
- `BTMoveTo` checks `m_HasTarget && m_TargetUnreachable` first and returns `Failure`.
- Exposed as C# `NavAgentComponent.IsTargetUnreachable` and Lua `targetUnreachable`.

**A nav "target set" flow must have a terminal path for "cannot reach".** Checking only `HasPath`
or arrival distance is the bug. Equally, "did the agent reach the goal?" must be tested by the last
corner's distance to the goal, never by the `FindPath` bool.

`NavMeshGenerator::Generate` is public and had no `isfinite` / `max > min` bounds check before
`rcCalcGridSize` — garbage or inverted bounds meant a huge grid allocation. One was added.

> Historical note: these memories flag "`CrowdManager::AddAgent` has zero callers" as an open
> follow-up. **That was since fixed** — see
> [crowd-manager-follower-parity.md](crowd-manager-follower-parity.md); a valid navmesh now routes
> every `NavAgentComponent` through the crowd follower.

## 6. Off-mesh links

Jump/drop/ladder/teleport connections live as `std::vector<OffMeshLink> m_Links` on the existing
`NavMeshBoundsComponent` — deliberately **not** a new ECS component. `NavMeshGenerator::Generate`
emits each as a Detour `dtOffMeshConnection`.

**The START endpoint must be inside the bake bounds (XZ) and within `AgentMaxClimb` vertically plus
`radius` horizontally of a walkable poly**, or `dtCreateNavMeshData` silently drops the whole link.
Endpoint flags/area are pinned to the walkable poly's (`flags=1`, `RC_WALKABLE_AREA`) so the default
query filter routes across them.

Not built: per-area traversal cost, editor gizmo authoring, and Lua/C# scripting of the link list
(a vector-of-structs isn't `OLO_PROPERTY`-scriptable yet).

## 7. Dialogue handlers carry the speaker's UUID, and must guard component presence

`DialogueSystem` dispatches action and condition nodes to handlers registered via
`RegisterActionHandler` / `RegisterConditionHandler`. The callbacks carry the **UUID of the
speaking entity** first: `void(UUID dialogueEntity, const std::string& name, const std::string& args)`.
UUID rather than `Entity` **deliberately**, to keep the Dialogue header free of the heavy
Scene/Entity/EnTT include — resolve the `Entity` from the scene when needed.

Registration happens in one composition root, `Scene::InitDialogueSystem()`, which covers both the
runtime and the headless harness (`FunctionalTest::EnableDialogue`), so Functional tests exercise
the real path.

To add a new dialogue→subsystem handler, create a `*DialogueBridge` in that subsystem's `Gameplay/`
folder and register it from `Scene::InitDialogueSystem` — the bridge knows both sides, so Dialogue
and the subsystem never include each other.

> **Guard `DialogueComponent` at every use site.** Any method calling
> `entity.GetComponent<DialogueComponent>()` while a live `DialogueStateComponent` may exist must
> `HasComponent` first and fall through to `EndDialogue(entity)` — as `EndDialogue` itself already
> does. `AdvanceDialogue` and `ProcessNode` did not, so removing the component mid-conversation
> (editor button, script, gameplay logic) hit an EnTT assert in Debug and UB in Release.
>
> This generalises: wherever a *state* component's lifetime is meant to track a *definition*
> component's presence but nothing enforces it structurally, a `HasComponent` guard at the point of
> use is cheaper than trying to prevent removal.

## 8. Inventory economy conventions

Trading lives in `Gameplay/Inventory/InventorySystem`. A shop is an entity with
`ItemContainerComponent.IsShop == true`; the trader has an `InventoryComponent`.

- Currency is **integer `i32`**. No floats ever enter pricing — integer plus `i64` overflow guards.
- **Shops have unlimited gold** — only the player side tracks currency, deliberately, to avoid the
  serializer touch-points a currency field on `ItemContainerComponent` would add.
- Sell price is `ItemDefinition::SellPrice` if set, else buyback = `BuyPrice / 2`. Integer division
  **truncates toward zero**, so a `BuyPrice` of 1 sells for 0. Deliberate.
- Trades are **all-or-nothing** — validated against a *copy* of the destination, with currency
  moving only after the item transfer commits. A rejected trade is a no-op on both sides.
- A whole-stack move preserves the original `ItemInstance` (ID, affixes, durability); only a partial
  pull from a larger stack mints a fresh `InstanceID`.

## 9. Terrain erosion: the editor brush is non-deterministic by construction

`Terrain/Editor/TerrainErosion` is a GPU compute shader running one thread per droplet. Many
droplets read-modify-write the same heightmap texels with **no synchronization**, so it cannot be
reused for anything needing a reproducible result.

The generation post-pass therefore has a separate **CPU sequential** port,
`TerrainGenerator::ApplyErosion`, mirroring the shader's droplet physics and PCG RNG exactly —
only the dispatch order differs. It lives in the pure headless `GenerateHeightField` path.

For any terrain feature needing reproducibility (golden renders, deterministic regen, save-game
stability) use the CPU path. Note the droplet model **loses mass** — sediment carried when a droplet
ends is discarded — so repeated iterations flatten relief. Faithful to the brush, not a bug.

## 10. Foliage without an albedo cutout is invisible

`Foliage_Instance.glsl` does `if (texColor.a < AlphaCutoff) discard;` — **the cutout comes from the
albedo texture**. `CommandDispatch::DrawFoliageLayer` binds the diffuse unit only when
`albedoTextureID != 0`, so an empty `AlbedoPath` leaves whatever was last bound: billboards either
fully discard or render as solid garbage quads.

The editor's "+ Add Layer" defaults `AlbedoPath = ""`, so this bites silently — the layer scatters
instances (visible in counts) and nothing appears on screen. Point it at
`assets/textures/grass.png`, which ships under `OloEditor/assets`.

Auto-population (`TerrainGenerator::MakeFoliageLayersFromRules`) sets it on every emitted layer,
takes each layer's placement mask from the matching material rule, and adds **zero new ECS state** —
it reuses the already-serialized `FoliageLayer`, so no cross-binding edits.

> **Two verification gotchas.** The headless `RunEditorFrames` harness does **not** composite the
> foliage draw pass — instances generate but a framebuffer read-back shows only terrain, so assert
> the *instance count*, not pixels, and verify visually in the live editor over MCP. And foliage is
> correctly masked to grass areas, so from a distance sparse billboards blend into the green terrain
> *material* — get close before concluding it didn't render.

## 11. The gameplay system scheduler, and EnTT owning groups (issue #453)

**Rule:** a per-tick gameplay system registers in `Scene::GetGameplayScheduler()` (`Scene/Scene.cpp`)
with `Reads/Writes/After/Before` constraints against the named channel constants
(`GameplayChannel::k*`), never raw strings. The execution order is derived
(`Scene/SystemScheduler.{h,cpp}`: Kahn topological sort, registration order as the tie-break;
duplicate name, dangling reference or cycle throws `SystemSchedulerError` in every build config).
Declare the real data flow, not a position: a missing edge is invisible in sequential order because
the tie-break masks it, and becomes a data race under the parallel executor. The seam test
`SystemSchedulerTest.GameplayScheduleHonoursDocumentedSeams` therefore asserts reachability
(`SystemScheduler::DependsOn`), never positions.

Two parallelism mechanisms with different audit bars:

1. **The physics shadow.** The ECS-free physics world step (Box2D + Jolt) runs as an engine task
   between the `PhysicsKick` and `PhysicsFence` nodes (`Scene::KickPhysicsStep` /
   `FencePhysicsStep`); the ECS-touching phases (contact drain, character/vehicle input, joint
   break, transform sync) were hoisted into kick/fence on the game thread, see the `JoltScene` phase
   methods. Systems registered between kick and fence run on the game thread and need no
   worker-thread audit, only independence from physics and transform state. Current occupants:
   Dialogue, Quest.
2. **`.Parallelizable()` worker dispatch.** Only after a thread-safety audit against the other
   marked systems: no GL/GPU calls, no EnTT structural changes, no `GameplayEventBus` publish, no
   draws from the seeded game-thread RNG stream (#452). Record it in the audit-table comment at the
   schedule builder, and extend the `Scene::Scene()` storage pre-warm list with every component type
   the system's views or groups touch (see
   [notes-core-and-threading.md §16](notes-core-and-threading.md)). Unmarked systems are join-all
   barriers; everything joins before the tick returns.

Bisect lever for both: `OLO_GAMEPLAY_SCHEDULER_SEQUENTIAL=1` or
`SystemScheduler::SetParallelExecutionEnabled(false)`: same systems, same order, one thread. The
editor Simulate tick keeps the synchronous `Scene::StepPhysics`, which shares the `JoltScene` phases
and `PostPhysicsSync`, so the two paths cannot drift.

**Owning groups.** The hottest multi-component loops use `registry.group<Owned>(entt::get<Observed>)`
for packed iteration. EnTT allows a component to be owned by at most one group (`get<>`-observed
types are unconstrained), so `TransformComponent`, owned by the 2D sprite loop, is borrowed by the
physics-sync, particle and audio groups. Read and update the ownership-map comment at the top of
`Scene/Scene.cpp` before adding an owning group: owning an already-owned component is a runtime
assert, and an owned pool cannot be `.sort()`ed.

## 12. Script writes reach the live Jolt body; a carried body follows its entity (issue #1559)

**Rule:** what the game writes into a body's entity between steps is applied to the live body before
the next step (`JoltScene::ApplyAuthoredBodyState`, from `PreSimulate`): a changed
`Rigidbody3DComponent::m_Type`, and a moved root `TransformComponent` (teleported). Before this,
`entity_utils.set_translation`, the C# `Translation` setter, an MCP write or the inspector moved the
transform and the physics fence wrote the body's own pose straight back over it, and every script
type change only wrote the field. A type change a body cannot make (created Static) is refused with a
warning and the field put back.

**Carry:** `Scene::AttachEntity` parents an entity, optionally on a bone, and makes its body
kinematic and *carried*: `DriveCarriedBodies` teleports it to the entity's composed world pose before
each step, and neither write-back (`JoltScene::SynchronizeTransforms` and the
`Scene::PostPhysicsSync` group loop, two separate places) touches it. Writing a world pose into a
parent-relative transform composes it again under the parent every tick; the first carried ball left
at 196 m/s. `DetachEntity` bakes the world pose, restores the type the body had before it was first
picked up, and gives it the velocity it was carried at, so a thrown toy needs no extra call.
A carried entity's own translation is parent-relative: read where it is with Lua
`entity_utils.get_world_translation` / C# `Entity.WorldTranslation`. A toy in the player's hand
read through `get_translation` sat at (0, 0, 0), and the dog watched the world origin.
`AttachEntityInPlace` attaches without moving the child, under the parent's (or bone's) pose as last
composed, which is the pose on screen.

**Contacts:** `Physics.GetContacts` / `JoltScene::GetContacts` answers pairs touching now plus pairs
that began in the steps the latest `PreSimulate` drained, so a contact that begins and ends within
one frame's steps is still heard. A body that has rested long enough to **sleep has no contacts**:
Jolt removes a sleeping pair's contacts. Hear a landing when it happens; do not poll a resting toy.

## 13. Navmesh bake: no moving geometry, and it builds its own ground (issue #1559)

**Rule:** `NavMeshGenerator::CollectSceneGeometry` skips geometry that moves (`IsMovingGeometry`: a
nav agent, an animated or skinned body, a character controller, a non-static rigid body, or anything
parented under one), and reads a single-tile terrain's heights GPU-free
(`Scene::CpuTerrainHeights`, the source the physics height field uses) when the renderer has not built them.

**Why:** the bake took every `MeshComponent` and collider as static. A dog carved a hole where it
stood, so its own agent started off the mesh; a ball lying on the lawn left an island; the dog's 160k
skinned vertices fed Recast for nothing. And the terrain's height field was built only by the
rendered update, so a bake before the first rendered frame (the packaged runtime's start, the server,
a test) found no ground at all ("No geometry found in scene").

## 14. Steering on root motion (issue #1559)

**Rule:** a `NavAgentComponent` with `m_UseRootMotion` is moved by its animation's root motion and
only *turned* by navigation (local +Z toward the next corner, at `m_TurnSpeed`), and stays out of the
crowd, whose own integration would move it a second time. `Navigation` is ordered `.After
("RootMotionApply")`, pinned by `SystemSchedulerTest`'s seam test. Navigation judges arrival on the
position root motion produced; a script stopping a fast clip must start the next clip early, because
the blend out of a run still travels.

## 15. Box2D runs on the engine scheduler

Configure every `b2WorldDef` with `Physics2D::UseEngineTaskSystem` before `b2CreateWorld`; a world
created without it steps single-threaded inside `b2World_Step`, even when that step already runs as
the async physics task.

Box2D 3.2 takes `enqueueTask`/`finishTask` callbacks and a `workerCount` on `b2WorldDef`.
`UseEngineTaskSystem` maps each Box2D task onto one `Tasks::Launch` (High priority) and waits on it
in `finishTask`, with scheduler workers + 1 Box2D workers, capped at 8; with no scheduler workers
the world stays single-threaded. With no callbacks Box2D stays single-threaded at `workerCount` 1;
it would start its own threads only for a count above 1, which the engine never asks for without
the callbacks.

Box2D results do not depend on the worker count:
`Physics2DTasks.SchedulerSteppedWorldMatchesASingleThreadedOneBitForBit` pins that a
scheduler-stepped world is bit-identical to a single-threaded one. The third `b2World_Step`
argument is the sub-step count (`kPhysics2DSubSteps`), not an iteration count; Box2D 3.x has no
velocity or position iterations.

Two properties make this safe and are worth knowing before touching it:

- **Progress never depends on the scheduler.** The thread inside `b2World_Step` races for the
  solver's orchestrator slot itself (Box2D enqueues worker 0 first, then runs worker 0 inline), so
  a task the scheduler runs inline (no workers) or late cannot deadlock the step. Workers that
  start after the solve see its end sentinel and return. `SteppingCompletesWhenTheSchedulerHasNoWorkers`
  stops the workers mid-test to pin this.
- **Non-orchestrating solver workers spin for the whole constraint solve.** Each one holds a
  scheduler thread while the world steps, which is why the count is capped at 8.

The test binary does not start the scheduler (an `Application` does), so a test that wants the
parallel path starts workers in its suite fixture.

## 16. A body's origin is not its centre of mass

Two faults that hid each other, found when Drift's generated boat needed its collider below
its entity (the buoyancy box floats the entity above the waterline; the hull is below it).

- **A lone collider's `m_Offset` moved nothing in the simulation.** `JoltShapes::CreateShapeForEntity`
  returned an entity's only shape as it was and applied offsets only when building a compound of two
  or more. The inspector, the debug draw, the navmesh bake and `DiscoverySystem` all read the
  offset, so the editor showed a box where the physics had none. Drift's six island triggers are
  authored with `Offset: [210, 24, 210]` and sat at their islands' corners in Jolt. A lone shape
  with an offset is now a `RotatedTranslatedShape`. The offset is multiplied by the entity's scale,
  as the extents are, in the lone and the compound case alike: the navmesh, `DiscoverySystem` and
  `StructuralGraph` put it through the entity's matrix, and an unscaled offset on a scaled entity
  put the simulated collider where none of them said it was. The editor's collider gizmo draws the
  same thing (offset turned and scaled with the entity, extents through
  `JoltShapes::ApplyScaleTo*`); it used to add the raw offset to the translation.
- **The transform sync wrote the centre of mass over the entity's origin.** `JoltBody::GetPosition`
  returned `GetCenterOfMassPosition` while `SetPosition` set the body's origin, so the pair were
  not inverses. With every shape centred on its body nobody could tell. With an offset shape the
  entity would have jumped by the offset on the first step. `GetPosition` now returns the origin
  and `GetCenterOfMassPosition` is its own call.

What follows for a system that pushes a body around:

- place a point with `body->GetPosition() + rotation * localOffset` and hand it to
  `AddForce(force, point)`: Jolt turns the body about its real centre of mass. `localOffset` is
  in metres in the body's frame, as `SailComponent`'s centre of effort and `BoatComponent`'s
  thrust point are. An offset authored in the entity's local units, a collider's `m_Offset`
  for one, is multiplied by the entity's scale first, as `JoltShapes` does;
- a hand-computed lever or point velocity (`linearVelocity + cross(angularVelocity, point - c)`)
  takes `c` from `GetCenterOfMassPosition()`. `AircraftSystem`'s landing-gear damper and
  `FluidSystem`'s body proxy do;
- a collider offset moves the centre of mass with it. Offsets authored on components (thrust point,
  centre of effort, buoyancy probes) stay measured from the entity's origin;
- a body's shape may now be a `RotatedTranslatedShape` around its primitive. Code that switches on
  `GetShape()->GetSubType()` looks inside it first, as `FluidSystem::BuildProxy` does, or a sphere
  with an offset is treated as its bounding box.

`ColliderOffsetKeepsEntityOriginTest` pins it: a weightless body with an offset collider stays
where it was authored, one that spins carries its origin round its centre of mass, and one on an
entity scaled by two carries it round twice as far.

## 17. Parented physics bodies spawn at the world pose

Compose the ancestor transforms before creating a body or applying an authored Box2D
teleport. Box2D uses the world XY position and rotation about Z. Jolt uses a rigid
rotation and scales the collider at creation. A sheared hierarchy supplies an
orthonormal basis for rigid physics while the renderer can still draw the full affine
transform.

Transform authored collider centers with the full world basis and then express them
in the rigid body's frame. This keeps off-center shapes aligned under shear and
reflection. Box2D uses the XY basis, which still works for a sprite with zero Z scale.

The physics simulation owns the body pose after creation. Moving a parent keeps the
body where physics put it. Writeback uses the current ancestor frame to store the
appropriate local transform. A simulated ancestor contributes its live body pose
regardless of the order its entity is synchronized. Explicit `Scene::AttachEntity`
carrying still moves the kinematic body with its carrier.

On a streamed region load, deserialize the entire region before starting runtime
components. Build every rigid body before creating joints, vehicles, or running
script `OnCreate` callbacks.

### Reading and writing composed poses between ticks

Use `ComputeWorldPosition`, `ComputeWorldTransform` and `ComputeWorldTRS` for
game-thread queries that can follow an edit to an ancestor in the same tick.
Detour paths, steering velocities, sight rays, collision queries and spatial-index
entries all use world coordinates. Use `TrySetWorldPosition` and
`TrySetWorldRotation` to write movement through the current parent or bone frame.
Move a registered crowd agent on its corridor before stepping avoidance when its
composed position changes externally.

A simulated body needs independent parent axes for writeback. A collapsed axis
leaves the authored local pose at its last representable value while the native
body continues simulating. Jolt checks the spatial basis. Box2D checks its XY
projection, which permits zero Z scale. The inspector identifies the affected
dynamic body and the runtime logs the first rejected write. Restoring the axes
resumes writeback from the current simulated pose on the next physics tick. For a
full-rank parent with extreme anisotropy, verify the stored quaternion reproduces
the requested world rotation at float precision. If it cannot, the native
position still writes back and the local orientation keeps its previous value.
A collapsed Box2D fixture waits until its projected area is representable and is
then built in the native body's current frame.

Keep streamed terrain origins, height samples, chunks and foliage in terrain
space. Transform the camera into that frame for tile selection. Use the full
tile model for submission and collider placement. Rigid parent motion repositions
resident colliders and wakes sleeping bodies in the old and new support regions.
A change in the scaled or sheared basis requires a new shape. A render-time
height rebuild uses the simulation frame while visual interpolation is active.
World-XZ height queries on terrain support sloping height samples, yaw, and
non-uniform scale when local height points vertically. A pitched height axis can
put several samples in the same world column. Ground and shoreline lookups omit
that terrain. Editor picking intersects the ray in terrain space.

Water waves displace the composed grid in world axes. For a world-XZ query,
invert the horizontal wave displacement, including wake flattening, before adding
the vertical displacement to the base vertex's rest height. Spray launches from
the displaced FFT crest within the tile footprint. A nearly vertical grid
(`abs(normal.y) <= 1e-4` for a unit normal) can be drawn but supplies no water
column for buoyancy, spray or the underwater lens.
The underwater pass slides each captured surface height along the eye tile's
slope to the eye's column. Only surface the eye tile drew lies on that plane:
a captured point counts as the eye tile's when it is over its footprint
(`UnderwaterFog::TileFootprintRows`) and within its drawn wave band of the
plane (`EyeTileSurfaceBand`). Another tile keeps its own captured height.
Take the nearest of the four depth texels there, never a filtered sample, or
a silhouette under upscaling reconstructs a point past the tile.

## 18. Before Scripts on a late registration reorders other systems (issue #1745)

**Rule:** register a module system that declares `.Before("Scripts")` early in the module's
`RegisterGameModule`, before the systems whose order relative to `Scripts` other code relies on.

The scheduler orders by declared edges and breaks ties by registration index; the engine's `Scripts`
system has a low index, so it normally runs as soon as its own predecessors are done. KESTREL's guest
view publisher declared `.Before("Scripts")` so the managed HUD reads this tick's guests (as the clock's
presentation system does). Registered after the lifts, it gave `Scripts` a predecessor with a high
index: by the time it was ready, the probe's simulate and publish systems (registered earlier, ready
since the clock ran) had run too, so `Scripts` moved after them. `KestrelProbeScript.ACSharpCommandIsValidatedAppliedAndReadBackThroughTheView`,
which asserts the script reads the view published by the previous step, failed with `SeenTicks` 2
instead of 1. Dropping the publisher's `.After(Lifts::kPublishSystem)` edge did not help; registering
the guest module before the probe module did. A missing edge hidden by the tie-break is rule 1's
failure; this is the converse, a real edge whose late registration moves unrelated systems.

