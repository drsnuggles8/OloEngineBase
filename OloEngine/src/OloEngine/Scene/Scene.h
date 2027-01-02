#pragma once

#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Core/UUID.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Task/Task.h"
#include "OloEngine/Containers/Map.h"
#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Physics3D/BoatWakeSystem.h"
#include "OloEngine/Renderer/AmbientOccluder.h"
#include "OloEngine/Renderer/Camera/EditorCamera.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/RenderView.h"
#include "OloEngine/Core/FrameTimeTail.h"
#include "OloEngine/Scene/AnimalScheduler.h"
#include "OloEngine/Scene/BoneAttachment.h"
#include "OloEngine/Scene/Pose.h"
#include "OloEngine/Scene/Streaming/StreamingSettings.h"
#include "OloEngine/Scene/SceneViewDriver.h"
#include "OloEngine/Scene/WorldOriginSettings.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"
#include "OloEngine/Scene/SceneLightmap.h"
#include "OloEngine/Scene/SpatialAcceleration.h"
#include "OloEngine/Dialogue/DialogueVariables.h"
#include "OloEngine/Wind/WindField.h"
#include "OloEngine/Navigation/NavMesh.h"
#include "OloEngine/Navigation/NavMeshQuery.h"
#include "OloEngine/Navigation/CrowdManager.h"
// The groom deformation's per-entity runtime state is held below, and
// GroomRootTransform / GroomHistoryResetCause are members of it rather than
// pointers to it — so the complete type is needed here, not a declaration.
#include "OloEngine/Groom/GroomDeformation.h"
#include "OloEngine/Groom/GroomBodyCollider.h"
#include "OloEngine/Scene/PickVolumes.h"
#include "OloEngine/Groom/GroomGuideInfluence.h"
#include "OloEngine/Groom/GroomStrandRequest.h"
// Scene builds the groom/target signatures itself to answer
// GroomBindingAsset::CheckCompatibility before it deforms, so the builder is a
// complete type here rather than the declaration GroomBinding.h leaves.
#include "OloEngine/Groom/GroomBindingBuilder.h"

#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <box2d/id.h>

#pragma warning(push)
#pragma warning(disable : 4996)
#include <entt/entt.hpp>
#pragma warning(pop)

namespace OloEngine
{
    class Entity;
    struct StartupScriptCall;
    class MeshSource;
    class Material;
    class MaterialOverrideCache;
    class Skeleton;
    class SnowSurfaceMap;
    class Texture2D;
    class Prefab;
    class JoltScene;
    class FluidWorld;
    class SceneStreamer;
    class CrowdRenderer;
    class ModelRecordCache;
    struct CrowdVisibilityCounts;
    struct IKTargetComponent;
    struct TerrainComponent;
    struct TerrainOverlayPresentation;
    struct GroundMarkPlacement;
    class TerrainTile;
    struct SpringBoneComponent;
    struct NoiseAnimationComponent;
    struct FootIKComponent;
    struct FootIKStateComponent;
    struct AudioSoundGraphComponent;
    struct ClothComponent;
    // The groom binding's two public surface resolvers take these; a
    // declaration is enough because both are passed by pointer or reference
    // and this header must not pull Components.h in behind it.
    struct MeshComponent;
    struct LODGroupComponent;
    struct SkeletonComponent;
    struct InstancedMeshComponent;
    struct InstanceData;
    class DialogueSystem;
    class SubtitleSystem;
    class GameplayEventBus;
    class UINavigation;
    class UIDataLayer;
    class SystemScheduler;
    struct GameSceneState;
    struct GameNewWorldParams;
    struct FlockingWorkspace;
    struct StructuralGraph;

    namespace VisualScript
    {
        class VisualScriptSystem;
    } // namespace VisualScript

    namespace Animation
    {
        struct SpringBoneState;
        struct NoiseAnimationState;
    } // namespace Animation

    class AudioListener;
    namespace Audio
    {
        class AudioEventsManager;
        class AudioCommandRegistry;
        struct Transform;
    } // namespace Audio

    struct ScenePendingEntityCommand
    {
        enum class Kind : u8
        {
            CreateEntity,
            InstantiatePrefab,
            CreateBuildBox,
            DestroyEntity,
            // Show (m_Texture set) or hide the terrain data overlay on terrain m_EntityID.
            SetTerrainOverlay,
            // Create or change the ground mark m_EntityID; a null m_Texture keeps its image.
            SetGroundMark
        };

        Kind m_Kind = Kind::CreateEntity;
        // Spawns: the UUID handed back to the script at request time.
        // Destroys: the target.
        UUID m_EntityID{ 0 };
        AssetHandle m_PrefabHandle{ 0 };
        FString m_Name;
        glm::vec3 m_Translation{ 0.0f };
        glm::vec3 m_RotationEuler{ 0.0f };
        glm::vec3 m_Scale{ 1.0f };
        glm::vec4 m_Color{ 1.0f };
        bool m_RuntimeOwned = false;
        // SetTerrainOverlay: the uploaded overlay image (null hides it) and the
        // presentation (normal threshold, height margin, brightness; the region's min and max).
        Ref<Texture2D> m_Texture;
        glm::vec3 m_OverlaySettings{ 0.0f };
        glm::vec4 m_OverlayRegion{ 0.0f, 0.0f, 1.0f, 1.0f };
        // SetGroundMark, whose centre is m_Translation and size m_Scale: axis and opacity,
        // then GroundMarkBlend and the order.
        glm::vec3 m_MarkSettings{ 1.0f, 0.0f, 1.0f };
        u8 m_MarkBlend = 0;
        u8 m_MarkOrder = 0;
    };

    // Commands own independent string storage, scalar transform/ID fields and, for
    // SetTerrainOverlay and SetGroundMark, one Ref<Texture2D>: an intrusive count on the texture, which
    // a bitwise move carries along (Ref's own TIsTriviallyRelocatable says so).
    template<>
    struct TIsTriviallyRelocatable<ScenePendingEntityCommand>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Kind)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_EntityID)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_PrefabHandle)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Name)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Translation)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_RotationEuler)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Scale)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Color)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_RuntimeOwned)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_Texture)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_OverlaySettings)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_OverlayRegion)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_MarkSettings)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_MarkBlend)> &&
                                      TIsTriviallyRelocatable_V<decltype(ScenePendingEntityCommand::m_MarkOrder)>;
    };

    // Marks an entity that a runtime system builds and rebuilds by itself: the
    // dialogue UI, the caption overlay, the rebind menu, debris, projectiles and
    // impact decals (#1712). A save-game never captures such an entity, nor any
    // entity parented under one; the owning system recreates it after Continue.
    // Deliberately not a `*Component`: it is never authored and never serialised,
    // so it stays out of every generated component list (scene YAML, save-game,
    // Lua, C#, inspector). Scene YAML needs no filter: Play runs on a copy of the
    // edit scene, and these entities exist only in that copy.
    struct RuntimeOwnedTag
    {
    };

    class Scene : public Asset
    {
      public:
        Scene();
        ~Scene();

        static Ref<Scene> Create();
        // Synchronous GPU readback for capture tools, outside the timed interval.
        [[nodiscard]] CrowdVisibilityCounts ReadCrowdVisibilityCounts() const;
        [[nodiscard]] u64 GetGPUSceneOwnerToken() const
        {
            return static_cast<u64>(m_GPUSceneOwnerToken);
        }
        static Ref<Scene> Copy(Ref<Scene>& other);

        // Release the process-wide render defaults Scene.cpp caches lazily (currently
        // the fallback PBR material every un-materialed submesh draws with). Not
        // per-scene state, so ~Scene() is the wrong place; called from
        // ~Application after Project::Unload() and before Renderer::Shutdown(), i.e.
        // the narrowest teardown that is unconditional for every session that can
        // create them and still has a live graphics context (#839).
        // See docs/agent-rules/lazy-static-release-ownership.md.
        static void ReleaseSharedRenderDefaults();

        [[nodiscard("Store this!")]] Entity CreateEntity(const std::string& name = std::string());
        [[nodiscard("Store this!")]] Entity CreateEntityWithUUID(UUID uuid, const std::string& name = std::string());
        void DestroyEntity(Entity entity);

        // Runtime-owned entities (see RuntimeOwnedTag). IsRuntimeOwned is true for
        // a marked entity and for every entity parented under one; both refuse an
        // entity of another scene. CollectRuntimeOwned is the same rule over the
        // whole scene, as the UUIDs the save-game leaves out.
        void MarkRuntimeOwned(Entity entity);
        [[nodiscard]] bool IsRuntimeOwned(Entity entity) const;
        [[nodiscard]] std::unordered_set<u64> CollectRuntimeOwned() const;

        // Destroy `entity` together with its whole descendant subtree (children
        // first, root last) and unlink it from its parent's child list. Plain
        // DestroyEntity leaves children behind as orphans — correct for the
        // editor's delete-one-node semantics, wrong for gameplay, where a
        // destroyed prefab instance must take its hierarchy with it. This is
        // what the deferred script destroy applies (issue #643).
        void DestroyEntityAndChildren(Entity entity);

        // Prefab instantiation
        [[nodiscard("Store this!")]] Entity Instantiate(AssetHandle prefabHandle);
        [[nodiscard("Store this!")]] Entity InstantiateWithUUID(AssetHandle prefabHandle, UUID uuid);

        // ── Script-driven runtime spawning (issue #643) ──────────────────────
        // Structural operations gameplay scripts may ask for. These are
        // DEFERRED: the request is appended to a command
        // queue and applied by FlushPendingEntityCommands at a drain point that
        // is guaranteed to sit outside every EnTT view/group iteration.
        //
        // Why deferral is mandatory, not defensive: Scene::UpdateScripts walks
        // `m_Registry.view<ScriptComponent>()` and `view<LuaScriptComponent>()`
        // while dispatching OnUpdate. A prefab whose root carries a
        // ScriptComponent pushes into the very pool being iterated, and a
        // destroy swap-and-pops out of it — both invalidate the live iterator.
        // The same hazard exists for a script callback invoked from any other
        // system's iteration (dialogue actions, UI button handlers, gameplay
        // event subscribers), which is why the rule is "always defer" rather
        // than "defer only inside UpdateScripts": one uniform contract cannot
        // be broken by adding a new script-invoking call site.
        //
        // Spawn calls pre-allocate and return the new entity's UUID
        // immediately, so a script can store the handle in the same call; the
        // entity itself materialises at the next drain. That is why the spawn
        // transform is part of the request rather than something the caller
        // pokes in afterwards.
        //
        // Thread-safety: the REQUEST side is mutex-guarded,
        // so concurrent callers cannot corrupt the queue. That alone does NOT
        // make the surface worker-safe: the APPLY side performs EnTT structural
        // changes and is game-thread-only, and IsEntityLiveForScripts falls
        // through to an unlocked m_EntityMap read. Marking the Scripts node
        // .Parallelizable() therefore needs more than this mutex — see the
        // drain-placement note in Scene::UpdateScripts.
        [[nodiscard("The spawned entity's UUID is the only handle to it")]] UUID
        ScriptCreateEntity(const std::string& name, const glm::vec3& translation);
        [[nodiscard("The spawned entity's UUID is the only handle to it")]] UUID
        ScriptInstantiatePrefab(AssetHandle prefabHandle, const glm::vec3& translation,
                                const glm::vec3& rotationEuler, const glm::vec3& scale);
        // Game-thread request for an ordinary tinted unit cube. A nonzero ID
        // restores a previously destroyed placement after the destroy drains.
        // The rotation (Euler radians) applies before the box is first visible.
        [[nodiscard]] UUID ScriptCreateBuildBox(UUID id, std::string_view name, const glm::vec3& position,
                                                const glm::vec3& size, const glm::vec4& color, bool runtimeOwned = false,
                                                const glm::vec3& rotationEuler = glm::vec3(0.0f));
        void ScriptDestroyEntity(UUID entityID);
        // Game-thread request to show `texture` as the terrain data overlay on the
        // terrain `terrainID`, or to hide it (null texture), at the next drain
        // (TerrainDataOverlay.h). The overlay entity is a structural change, so a
        // script never makes it inline.
        void ScriptSetTerrainOverlay(UUID terrainID, Ref<Texture2D> texture, const TerrainOverlayPresentation& presentation);
        // Game-thread request to create or change the ground mark `id` at the next drain
        // (GroundMark.h). A null texture keeps its image. ScriptDestroyEntity removes it.
        void ScriptSetGroundMark(UUID id, Ref<Texture2D> texture, const GroundMarkPlacement& placement);

        // Apply every queued command, in request order. Safe to call with an
        // empty queue (the common case — one cheap flag read). Re-entrant calls
        // are ignored: a spawned entity's OnCreate may queue further commands,
        // which the drain picks up in a following round rather than nesting.
        void FlushPendingEntityCommands();

        // Discard every queued command without applying it. Called at runtime
        // stop so commands from the last tick of a session cannot leak into the
        // next one.
        void ClearPendingEntityCommands();

        [[nodiscard("Store this!")]] sizet GetPendingEntityCommandCount() const;

        // A UUID handed out by ScriptCreateEntity / ScriptInstantiatePrefab
        // whose entity has not been materialised yet.
        [[nodiscard("Store this!")]] bool IsEntitySpawnPending(UUID entityID) const;
        // A live entity that a script has already asked to destroy.
        [[nodiscard("Store this!")]] bool IsEntityDestroyPending(UUID entityID) const;
        // The script-facing liveness answer: true while the handle refers to an
        // entity that exists or is about to, false once it has been destroyed
        // or asked to be. This is what Entity.IsValid reports so a script sees
        // its own spawn/destroy requests reflected immediately rather than one
        // drain later.
        [[nodiscard("Store this!")]] bool IsEntityLiveForScripts(UUID entityID) const;

        // Prefab override management
        void UpdateAllPrefabInstances();
        void RevertPrefabComponent(Entity entity, const std::string& componentName) const;
        void ApplyPrefabComponent(Entity entity, const std::string& componentName) const;
        void MarkPrefabComponentOverridden(Entity entity, const std::string& componentName) const;

        void OnRuntimeStart();
        void OnRuntimeStop();

        void OnSimulationStart();
        void OnSimulationStop();

        // A checkpoint load requested inside either update is applied when the
        // update returns (QueueCheckpointLoad).
        void OnUpdateRuntime(Timestep ts);
        // Deterministic real-time entry for windowed hosts (editor Play,
        // OloRuntime): accumulate the raw frame delta `frameTs` and advance the
        // gameplay simulation in fixed `fixedDt` steps (N catch-up steps,
        // clamped against a spiral of death), then render once at the display
        // rate. This decouples the simulation rate from the frame rate, which is
        // what makes a run reproducible and unlocks rollback/replay (issue
        // #452). Headless hosts and tests that need exact single-step control
        // keep calling OnUpdateRuntime(ts) directly. Both paths funnel through
        // the same SimulateRuntimeStep, so they advance identical state.
        void OnUpdateRuntimeFixed(Timestep frameTs, f32 fixedDt);
        void OnUpdateSimulation(Timestep ts, EditorCamera const& camera);
        void OnUpdateEditor(Timestep ts, EditorCamera const& camera);
        void OnViewportResize(u32 width, u32 height);

        // Count of fixed simulation steps executed since the scene started
        // ticking (one per gameplay tick). The addressable tick index that
        // rollback/replay netcode keys off, and the signal frame-rate-
        // independence tests use to assert two differently-paced runs took the
        // same number of steps. Reset to 0 at OnRuntimeStart.
        [[nodiscard("Store this!")]] u64 GetSimulationTick() const
        {
            return m_SimulationTick;
        }

        /// This frame's multi-animal scheduling telemetry (issue #1258): what
        /// the population asked for, what it was given, which axis dominates,
        /// and whether the budget could be met at all.
        ///
        /// Read by the editor's statistics panel and by the evidence tests.
        /// Zeroed every frame the scheduler runs, so a stale read is a frame of
        /// zeroes rather than a frame of last frame's numbers.
        [[nodiscard]] const AnimalSchedulerStats& GetAnimalSchedulerStats() const noexcept
        {
            return m_AnimalSchedulerStats;
        }

        /// Walk the animal paths one step outside the gameplay scheduler. Edit
        /// mode never runs "AnimalPaths", so a benchmark capture (an edit-mode
        /// tick on a pinned clock) calls this once per rendered frame; without
        /// it the herd played its walk cycle on the spot (issue #1259).
        void AdvanceAnimalPaths(Timestep ts)
        {
            UpdateAnimalPaths(ts);
        }

        /// This frame's per-animal decisions, keyed by entity UUID. Empty when
        /// nothing in the scene carries an AnimalBudgetComponent.
        [[nodiscard]] const std::unordered_map<UUID, AnimalSchedule>& GetAnimalSchedules() const noexcept
        {
            return m_AnimalSchedules;
        }

        /// The rolling frame-time distribution — p50/p95/p99/max plus a count
        /// of frames over `budgetMs` (#1258, criterion 4).
        ///
        /// THE TAIL IS THE POINT, not the mean. Amortising a population's work
        /// across frames does not remove it, and badly phased it makes the 99th
        /// percentile WORSE while every average improves — so this is the
        /// statistic the budget has to be judged on. Accumulated whether or not
        /// the budget is enabled, so the off arm is a usable control.
        [[nodiscard]] FrameTimeTailStats GetFrameTimeTail(f32 budgetMs = 0.0f) const
        {
            return m_FrameTimeTail.Query(budgetMs);
        }

        /// Drop the frame-time window. Called across a discontinuity — a scene
        /// load, a play-mode transition, a resolution change — because a window
        /// spanning two different configurations describes neither.
        void ResetFrameTimeTail()
        {
            m_FrameTimeTail.Reset();
        }

        // Deterministic simulation clock (seconds since OnRuntimeStart), advanced
        // by exactly one timestep per gameplay tick. This — NOT wall-clock
        // Time::GetTime — is the phase every time-driven physics system samples
        // the water surface with, so floating/driven bodies are reproducible
        // across frame pacings and rollback re-sim (issue #452). Exposed for the
        // scheduler-registered force systems (Boat) that need the wave clock.
        [[nodiscard("Store this!")]] f32 GetSimulationTime() const
        {
            return m_SimulationTime;
        }

        // ── Render interpolation (issue #502) ───────────────────────────────
        // Decouples the display rate from the fixed simulation tick. When
        // enabled, OnUpdateRuntimeFixed keeps the two most recent fixed-tick
        // states and RenderRuntime draws an interpolated pose using
        // alpha = accumulator / fixedStep as the blend factor, so motion stays
        // smooth even when the refresh rate isn't a multiple of the sim rate
        // (e.g. 60 Hz sim on a 144 Hz display). Purely a presentation concern:
        // it never mutates the persisted simulation state (poses are overwritten
        // for the draw then restored), so it does NOT affect determinism (#484).
        // On by default; the editor exposes a toggle.
        void SetRenderInterpolationEnabled(bool enabled)
        {
            m_RenderInterpolationEnabled = enabled;
            // Drop the cached snapshot pair when disabling so re-enabling doesn't
            // blend from a stale pose before the next fresh capture — until then
            // ShouldInterpolateThisFrame() falls back to the live pose.
            if (!enabled)
            {
                m_HasInterpSnapshots = false;
            }
        }
        [[nodiscard("Store this!")]] bool IsRenderInterpolationEnabled() const
        {
            return m_RenderInterpolationEnabled;
        }
        // The blend factor used for the most recent render, in [0, 1]:
        // accumulator / fixedStep after the last OnUpdateRuntimeFixed call.
        [[nodiscard("Store this!")]] f32 GetRenderInterpolationAlpha() const
        {
            return m_RenderInterpAlpha;
        }
        // The interpolated LOCAL transform matrix rendering would use for
        // `entity` this frame (lerp of the last two fixed-tick poses at the
        // current alpha). Falls back to the entity's live transform when
        // interpolation is disabled, no snapshot pair exists yet, or the entity
        // isn't present in both snapshots. Exposed for tests / diagnostics.
        [[nodiscard]] glm::mat4 GetInterpolatedLocalTransform(entt::entity entity) const;

        [[nodiscard]] u32 GetViewportWidth() const
        {
            return m_ViewportWidth;
        }
        [[nodiscard]] u32 GetViewportHeight() const
        {
            return m_ViewportHeight;
        }

        void SetViewportOffset(glm::vec2 offset)
        {
            m_ViewportOffset = offset;
        }
        [[nodiscard]] glm::vec2 GetViewportOffset() const
        {
            return m_ViewportOffset;
        }

        // A screen overlay the owner of a running scene draws on top of its UI: OloRuntime
        // gives each scene it starts the app shell's DrawOverlay hook (GameAppShell.h), which
        // draws the game's menus over whichever scene runs, paused or not (#1759). Called once
        // per rendered frame inside the UI pass, after the scene's own UI and any fullscreen
        // video, with UIRenderer's scene begun at framebuffer pixels (0,0 top left). It must
        // only draw: no entity, scene or GPU resource is created or changed there.
        using UIOverlayFn = void (*)(u32 width, u32 height);
        void SetUIOverlay(UIOverlayFn overlay)
        {
            m_UIOverlay = overlay;
        }
        [[nodiscard]] UIOverlayFn GetUIOverlay() const
        {
            return m_UIOverlay;
        }

        // Draw the running scene as `presentation` says until this is called again with nothing
        // (ScenePresentationOverride.h). For OnUpdateRuntime and OnUpdateRuntimeFixed. False,
        // changing nothing, for one that cannot be drawn.
        bool SetPresentationOverride(std::optional<ScenePresentationOverride> presentation);
        [[nodiscard]] const ScenePresentationOverride* GetPresentationOverride() const
        {
            return m_PresentationOverride ? &*m_PresentationOverride : nullptr;
        }

        [[nodiscard]] Entity DuplicateEntity(Entity entity);

        [[nodiscard("Store this!")]] Entity FindEntityByName(std::string_view name);
        [[nodiscard("Store this!")]] Entity GetEntityByUUID(UUID uuid);

        void UpdateEntityName(entt::entity entity, const std::string& oldName, const std::string& newName);

        [[nodiscard("Store this!")]] Entity GetPrimaryCameraEntity();

        [[nodiscard("Store this!")]] Entity FindEntityByName(std::string_view name) const;
        [[nodiscard("Store this!")]] Entity GetEntityByUUID(UUID uuid) const;

        [[nodiscard("Store this!")]] Entity GetPrimaryCameraEntity() const;

        // The view-projection the last runtime render drew through (the primary
        // camera's world pose; UI world anchors project through it).
        [[nodiscard]] const glm::mat4& GetCameraViewProjection() const
        {
            return m_CameraViewProjection;
        }

        // Bone entity management (Hazel-style)
        std::vector<glm::mat4> GetModelSpaceBoneTransforms(const std::vector<UUID>& boneEntityIds, const MeshSource& meshSource) const;
        std::vector<UUID> FindBoneEntityIds(Entity rootEntity, const Skeleton& skeleton) const;
        glm::mat4 FindRootBoneTransform(Entity entity, const std::vector<UUID>& boneEntityIds) const;
        void BuildAnimationBoneEntityIds(Entity entity, Entity rootEntity);

        // Entity lookup utilities
        [[nodiscard("Store this!")]] std::optional<Entity> TryGetEntityWithUUID(UUID id) const;

        // IK target resolution: copies IKTargetComponent and resolves entity-linked targets.
        // Returns true if entity has IKTargetComponent; resolved result written into `out`.
        bool ResolveIKTargets(Entity entity, IKTargetComponent& out) const;

        // Spring-bone resolution: returns the entity's enabled SpringBoneComponent
        // (or nullptr) and ensures the runtime SpringBoneStateComponent exists,
        // writing a pointer to its state into `outState`.
        const SpringBoneComponent* ResolveSpringBone(Entity entity, Animation::SpringBoneState*& outState);

        // Noise-animator resolution: returns the entity's enabled
        // NoiseAnimationComponent (or nullptr) and ensures the runtime
        // NoiseAnimationStateComponent exists, writing a pointer to its state
        // into `outState`.
        const NoiseAnimationComponent* ResolveNoiseAnimation(Entity entity, Animation::NoiseAnimationState*& outState);

        // Resolve ground-adaptation foot/hand IK for the entity (issue #631
        // part 3): lazily adds the runtime FootIKStateComponent, refreshes the
        // per-foot ground cache from Jolt raycasts (probing from LAST tick's
        // foot pose — the animation systems run pre-PhysicsKick where Jolt
        // queries are legal), and resolves hand target entity overrides.
        // Returns nullptr (outState untouched) when the entity has no enabled
        // FootIKComponent.
        const FootIKComponent* ResolveFootIK(Entity entity, FootIKStateComponent*& outState);

        [[nodiscard("Store this!")]] bool IsRunning() const
        {
            return m_IsRunning;
        }

        // Mark the scene as running without invoking the full
        // `OnRuntimeStart` lifecycle. Used by headless test harnesses
        // (Functional tests) that exercise per-tick behaviour but can't
        // call `OnRuntimeStart` because it depends on `Application::Get()`.
        // Production code should keep using `OnRuntimeStart` so the
        // physics/audio/dialogue init runs properly.
        void SetRunning(bool running) noexcept
        {
            m_IsRunning = running;
        }
        [[nodiscard("Store this!")]] bool IsPaused() const
        {
            return m_IsPaused;
        }

        // Scripts track a button's click as its state from one step to the next, and no step
        // runs while paused: a press before the pause and a release during it would read as a
        // click on the first step after it. So a resume sets every interactable button Normal,
        // and the UI input holds them there until a step has run and the mouse button is up:
        // a button held through the resume needs a fresh press to click (issue #1759).
        void SetPaused(bool paused);
        // A game whose own clock stands while the scene runs (the player pauses time but still
        // builds) holds the weather's picture too: clouds and their shadows, drifting fog,
        // precipitation, the depth of the snow cover and its tracks, wakes, foam and spray, thrown-up
        // snow, and what the wind moves (trees, grass, water). Presentation only, not saved; a
        // paused scene holds it anyway (#2281).
        void SetWeatherPaused(bool paused)
        {
            m_WeatherPaused = paused;
        }
        [[nodiscard]] bool IsWeatherPaused() const
        {
            return m_WeatherPaused;
        }
        // True from a resume until a simulation step has run and the UI input has seen the
        // mouse button up since the resume, in either order (see SetPaused).
        [[nodiscard]] bool HoldsUIButtons() const
        {
            return m_UIButtonHold != UIButtonHold::None;
        }
        // The UI input reports the mouse button up this frame (see SetPaused).
        void NoteUIMouseUp()
        {
            if (m_UIButtonHold == UIButtonHold::UntilStepAndMouseUp)
                m_UIButtonHold = UIButtonHold::UntilStep;
            else if (m_UIButtonHold == UIButtonHold::UntilMouseUp)
                m_UIButtonHold = UIButtonHold::None;
        }

        [[nodiscard("Store this!")]] bool GetPendingReload() const
        {
            return m_PendingReload;
        }
        void SetPendingReload(bool pending)
        {
            m_PendingReload = pending;
            // A reload and a load are the same request with different targets,
            // so the newer one wins rather than both firing (see
            // SetPendingSceneLoad).
            if (pending)
            {
                m_PendingSceneLoad.Reset();
                m_PendingSceneLoadSaveSlot.Reset();
                ClearQueuedCheckpointLoad();
            }
        }

        // --- Runtime scene transitions (issue #642) --------------------------
        //
        // A script asks for a scene change by path; the HOST picks the request
        // up after the tick has returned and performs the swap (OloRuntime's
        // RuntimeLayer, or the editor's Play mode). Scene deliberately does not
        // load anything itself: tearing the registry down from inside
        // OnUpdateRuntime would destroy the very scene mid-iteration, which is
        // the same hazard SetPendingReload exists to avoid. This generalizes
        // that mechanism from "reload m_ScenePath" to "load an arbitrary path".
        //
        // The request is a raw, script-supplied string ("Level2",
        // "Level2.olo", "Scenes/Level2.olo"); resolving it against the game's
        // scene directory is the host's job — see SceneTransition::ResolveScenePath.
        //
        // Reload and load are mutually exclusive: whichever was requested last
        // during a tick is the one that happens.
        [[nodiscard("Store this!")]] bool HasPendingSceneLoad() const
        {
            return !m_PendingSceneLoad.IsEmpty();
        }
        [[nodiscard("Store this!")]] std::string GetPendingSceneLoad() const
        {
            return m_PendingSceneLoad.ToStdString();
        }
        [[nodiscard("Store this!")]] std::string GetPendingSceneLoadSaveSlot() const
        {
            return m_PendingSceneLoadSaveSlot.ToStdString();
        }
        void SetPendingSceneLoad(std::string_view path)
        {
            m_PendingSceneLoad = path;
            m_PendingSceneLoadSaveSlot.Reset();
            if (!m_PendingSceneLoad.IsEmpty())
            {
                m_PendingReload = false;
                ClearQueuedCheckpointLoad();
            }
        }
        // Continue-game transition: the host loads the target scene, restores
        // `saveSlot` into that not-yet-running scene, and only then performs the
        // normal stop -> swap -> start sequence. Pairing the slot with the scene
        // request prevents a process-global request from leaking into a later
        // unrelated transition.
        void SetPendingSceneLoadFromSave(std::string_view path, std::string_view saveSlot)
        {
            if (path.empty() || saveSlot.empty())
            {
                return;
            }
            m_PendingSceneLoad = path;
            m_PendingSceneLoadSaveSlot = saveSlot;
            m_PendingReload = false;
            ClearQueuedCheckpointLoad();
        }
        void ClearPendingSceneLoad()
        {
            m_PendingSceneLoad.Reset();
            m_PendingSceneLoadSaveSlot.Reset();
        }

        // --- Checkpoint loads requested inside a tick (#2001) ----------------
        //
        // A save-game load asked for from inside OnUpdateRuntime or
        // OnUpdateRuntimeFixed (a script's OnUpdate, a dialogue action, a
        // visual-script node, a physics contact) must not replace the registry
        // under the loops and the system still on the stack. SaveGameManager::Load
        // stages and checks the save, queues its validated payload here and
        // returns SaveLoadResult::Queued. The scene restores that payload (the
        // file is not read again) as soon as the update returns, through the same
        // stop, restore and start path a host's load between ticks takes. The
        // script cannot read the restored state on the line after its call; it
        // sees it from the next tick on. Only an OnCreate run by OnRuntimeStart
        // loads synchronously; one of an entity spawned during a tick is inside
        // the tick and is queued like any other.
        //
        // A queued checkpoint load, a scene load and a reload are one request
        // with three targets: whichever was asked for last during a tick wins.
        [[nodiscard("Store this!")]] bool DefersCheckpointLoads() const
        {
            // A startup script's load keeps the synchronous path: OnRuntimeStart
            // records and rebinds its caller (StopRuntimeForCheckpoint).
            return m_InRuntimeTick && !m_ActiveStartupScript;
        }
        [[nodiscard("Store this!")]] bool HasQueuedCheckpointLoad() const
        {
            return !m_QueuedCheckpointLoad.IsEmpty();
        }
        [[nodiscard("Store this!")]] std::string GetQueuedCheckpointLoad() const
        {
            return m_QueuedCheckpointLoad.ToStdString();
        }
        void QueueCheckpointLoad(std::string_view saveFilePath, std::vector<u8> payload)
        {
            m_QueuedCheckpointLoad = saveFilePath;
            m_QueuedCheckpointPayload = std::move(payload);
            if (!m_QueuedCheckpointLoad.IsEmpty())
            {
                m_PendingReload = false;
                m_PendingSceneLoad.Reset();
                m_PendingSceneLoadSaveSlot.Reset();
            }
        }

        void Step(int frames = 1);

        void SetName(std::string_view name);
        [[nodiscard("Store this!")]] std::string GetName() const
        {
            return m_Name.ToStdString();
        }

        template<typename... Components>
        auto GetAllEntitiesWith()
        {
            return m_Registry.view<Components...>();
        }

        template<typename... Components>
        auto GetAllEntitiesWith() const
        {
            return m_Registry.view<Components...>();
        }

        // Physics access
        // Read on the game thread, after the physics fence (diagnostics only).
        b2WorldId GetPhysicsWorld2D() const
        {
            return m_PhysicsWorld;
        }

        JoltScene* GetPhysicsScene() const
        {
            return m_JoltScene.get();
        }

        // Structural connectivity for progressive collapse (issue #786): the
        // support graph over this scene's StructuralNodeComponent pieces, built
        // lazily and kept across ticks by DestructibleSystem. Runtime-only —
        // never serialized, never copied by Scene::Copy; it is fully rederived
        // from the components.
        [[nodiscard]] StructuralGraph& GetStructuralGraph() const
        {
            return *m_StructuralGraph;
        }

        // Fluid access (issue #630): the per-scene registry of PBF solver
        // instances, created lazily by FluidSystem on the first tick that sees
        // a FluidComponent. Defined out-of-line (FluidWorld is only
        // forward-declared here).
        [[nodiscard]] FluidWorld& GetFluidWorld();
        [[nodiscard]] FluidWorld* TryGetFluidWorld() const
        {
            return m_FluidWorld.get();
        }

        // Latest world-space particle positions of a live cloth soft body (issue #460),
        // row-major in the generating grid order. Refreshed every runtime tick from the
        // Jolt soft body (GPU-free), so it is readable headless. Returns nullptr when the
        // entity has no live cloth body (edit mode, no ClothComponent, or cloth disabled).
        // Backs the cloth functional tests and any gameplay query of the draped shape.
        const TArray<glm::vec3>* GetClothVertexPositions(UUID entityID) const;

        // Physics lifecycle (public for external scene setup)
        void OnPhysics3DStart();
        void OnPhysics3DStop();
        void OnPhysics2DStart();
        void OnPhysics2DStop();

        // Game-thread grading hook. Row-major normalised heights, in the
        // resident field's sample coordinates. True means the edit committed
        // even in headless mode. The next view rebuilds the derived geometry.
        [[nodiscard]] bool EditTerrainHeights(Entity terrainEntity, u32 x, u32 z, u32 width, u32 depth,
                                              std::span<const f32> samples);

        // Terrain sculpt/erosion collision sync (issue #469). After a sculpt or erosion
        // edit mutates a single-tile terrain's CPU height field over the given sample
        // rect ([regionX, regionX+regionWidth) columns × [regionZ, regionZ+regionHeight)
        // rows), refresh the static height-field collision body so a dropped body rests on
        // the NEW surface. No-op unless physics is running and the terrain has a live
        // collision body (edit mode has no JoltScene). Streamed terrains are not sculpted,
        // so their per-tile bodies are managed by the streaming reconcile instead. Pass the
        // whole edited region (or the accumulated stroke rect); it is snapped to Jolt's
        // block grid internally. Debounce at the call site — one call per stroke settle,
        // not per drag frame. Returns true if a collision body was updated.
        bool UpdateTerrainCollisionAfterEdit(Entity terrainEntity, u32 regionX, u32 regionZ,
                                             u32 regionWidth, u32 regionHeight);

        // Audio runtime init. Production code reaches this via
        // OnRuntimeStart (non-headless path). Exposed for headless test
        // harnesses that need a working AudioEventsManager + position
        // resolver without depending on Application::Get().
        void InitAudioRuntime();

        // Per-entity SoundGraph startup. Shared between InitAudioRuntime (loops
        // over every AudioSoundGraphComponent at OnRuntimeStart) and the
        // OnComponentAdded<AudioSoundGraphComponent> specialisation (runtime-
        // spawned entities — script-spawned, networked actors arriving mid-
        // session). Without this shared entry point, components added after
        // OnRuntimeStart stay silent until the next InitAudioRuntime.
        void InitializeAudioSoundGraph(entt::entity entity, AudioSoundGraphComponent& sgc) const;
        // The entity's world position, +Z axis and up axis. A sound source faces its
        // Orientation; a listener or camera looks along the opposite direction.
        [[nodiscard]] Audio::Transform GetAudioSourceWorldPose(entt::entity entity) const;

        // DialogueSystem instantiation. Production code reaches this via
        // OnRuntimeStart. Exposed for headless test harnesses that drive
        // dialogue state machines without invoking the full runtime
        // lifecycle (which would also wire up scripting, networking, etc.).
        void InitDialogueSystem();

        // VisualScriptSystem instantiation (issue #634). Same rationale as
        // InitDialogueSystem: production code reaches it via OnRuntimeStart, and
        // headless harnesses need it without the rest of the runtime lifecycle
        // (which requires Application::Get()). Idempotent.
        void InitVisualScriptRuntime();

        // 3D rendering mode
        void SetIs3DModeEnabled(bool enabled)
        {
            m_Is3DModeEnabled = enabled;
        }
        [[nodiscard("Store this!")]] bool IsIs3DModeEnabled() const
        {
            return m_Is3DModeEnabled;
        }

        // Render throttling — skip scene rendering while keeping simulation running
        void SetRenderingEnabled(bool enabled)
        {
            m_RenderingEnabled = enabled;
        }
        [[nodiscard]] bool IsRenderingEnabled() const
        {
            return m_RenderingEnabled;
        }
        /// The animation time the last rendered frame used; -1 before the
        /// first one. An unrendered (throttled) tick leaves it alone.
        [[nodiscard]] f32 GetLastAnimationTime() const
        {
            return m_LastAnimationTime;
        }

        /// One more view of this scene for its NEXT rendered 3D frame (ADR
        /// 0026, issue #1352): the scene renders it into `View`, a view made
        /// with Renderer3D::CreateView, in the same physical frame as its main
        /// view. The world is advanced once for the frame, by whichever view
        /// renders first; the other draws the same world from its own camera
        /// with its own histories, exposure and occlusion pyramid.
        ///
        /// A request is for one frame, like every per-frame publication to the
        /// renderer: ask again each frame the view should render. A view asked
        /// for twice in one frame renders once, with the last request.
        struct SceneViewRequest
        {
            RenderViewId View{};
            /// The camera's world transform (the inverse of its view matrix).
            glm::mat4 CameraTransform{ 1.0f };
            glm::mat4 Projection{ 1.0f };
            f32 NearClip = 0.1f;
            f32 FarClip = 1000.0f;
            /// Render it ahead of the main view, which makes it the frame's
            /// primary view: the one whose camera anchors the frame's render
            /// origin and the camera-following simulation windows.
            bool BeforeMainView = false;
            /// The frustum the sun's shadow cascades are fitted to, when it is not
            /// the view's own: a picture's tile fits them to the whole picture, so
            /// every tile draws the same shadows and no edge steps at a seam.
            std::optional<glm::mat4> ShadowFitProjection;
        };
        void RequestAdditionalView(const SceneViewRequest& request);
        [[nodiscard]] u32 GetPendingAdditionalViewCount() const
        {
            return static_cast<u32>(m_AdditionalViewRequests.Num());
        }

        // What stands on the ground and hides the sky from it, in the scene's own (rebased) space, for the
        // soft shade of a cloudy day (#2359). Kept until the next call; a game hands it over each frame.
        void SetAmbientOccluders(TArray<AmbientOccluder> occluders)
        {
            m_AmbientOccluders = std::move(occluders);
        }
        [[nodiscard]] const TArray<AmbientOccluder>& GetAmbientOccluders() const
        {
            return m_AmbientOccluders;
        }

        // Whether snow, and what stands on it, is shaded as under a closed sky when the weather's clouds
        // close it (#2359). Off: a scene looks as it did. A game switches it on in its code; not saved.
        void SetClosedSkyShade(bool on)
        {
            m_ClosedSkyShade = on;
        }
        [[nodiscard]] bool HasClosedSkyShade() const
        {
            return m_ClosedSkyShade;
        }

        // Viewport grid settings (editor only)
        void SetGridVisible(bool visible)
        {
            m_ShowGrid = visible;
        }
        [[nodiscard("Store this!")]] bool IsGridVisible() const
        {
            return m_ShowGrid;
        }
        void SetLightGizmosVisible(bool visible)
        {
            m_ShowLightGizmos = visible;
        }
        [[nodiscard("Store this!")]] bool AreLightGizmosVisible() const
        {
            return m_ShowLightGizmos;
        }
        void SetWorldAxisHelperVisible(bool visible)
        {
            m_ShowWorldAxisHelper = visible;
        }
        [[nodiscard("Store this!")]] bool IsWorldAxisHelperVisible() const
        {
            return m_ShowWorldAxisHelper;
        }
        void SetCameraFrustumsVisible(bool visible)
        {
            m_ShowCameraFrustums = visible;
        }
        [[nodiscard("Store this!")]] bool AreCameraFrustumsVisible() const
        {
            return m_ShowCameraFrustums;
        }
        void SetGridSpacing(f32 spacing)
        {
            if (spacing > 0.0f)
            {
                m_GridSpacing = spacing;
            }
        }
        [[nodiscard("Store this!")]] f32 GetGridSpacing() const
        {
            return m_GridSpacing;
        }

        // Skeleton visualization settings (editor only)
        struct SkeletonVisualizationSettings
        {
            bool ShowSkeleton = false;
            bool ShowBones = true;
            bool ShowJoints = true;
            f32 JointSize = 1.0f;
            f32 BoneThickness = 1.0f;
        };

        void SetSkeletonVisualization(const SkeletonVisualizationSettings& settings)
        {
            m_SkeletonVisualization = settings;
        }
        [[nodiscard]] const SkeletonVisualizationSettings& GetSkeletonVisualization() const
        {
            return m_SkeletonVisualization;
        }
        [[nodiscard]] SkeletonVisualizationSettings& GetSkeletonVisualization()
        {
            return m_SkeletonVisualization;
        }

        void SetPostProcessSettings(const PostProcessSettings& settings)
        {
            m_PostProcessSettings = settings;
        }
        [[nodiscard]] const PostProcessSettings& GetPostProcessSettings() const
        {
            return m_PostProcessSettings;
        }
        [[nodiscard]] PostProcessSettings& GetPostProcessSettings()
        {
            return m_PostProcessSettings;
        }

        /// How many grooms in this scene need a temporal resolve to render at all
        /// (issue #1429): strand rendering on, a groom assigned, and
        /// GroomCompositionMode::StochasticAlpha requested. Published to
        /// Renderer3D::RequestSceneTemporalResolve before every BeginScene, so a
        /// scene that holds one gets TAA without anyone ticking it, in the editor
        /// and in OloRuntime alike. A count rather than a bool so the editor can
        /// say how many grooms the resolve is running for.
        [[nodiscard]] u32 CountGroomsNeedingTemporalResolve() const;

        /// A simulated coat's solver state (#1250), or null when the entity is
        /// not simulated. Read-only: the particles (`Curr`) against the targets
        /// the last step was handed (`LastTargets`), both WORLD space, are what
        /// tell a coat whose long hair swings from one its roots carry rigidly
        /// -- which no counter and no still frame can (#1533).
        [[nodiscard]] const GroomGuideSimulationState* FindGroomGuideSimulation(UUID groomEntity) const;
        // The colliders the groom's last simulated frame was solved against, in
        // world space: the body proxy, then any external ones (GroomColliderFlags::
        // External). Empty when the groom has not simulated (#1559).
        [[nodiscard]] std::span<const GroomCollider> FindGroomSimulationColliders(UUID groomEntity) const;

        /// A coat's representation-LOD state (#1252): the tier it is drawn as
        /// and each budget's step, or null when its LOD did not run this frame.
        [[nodiscard]] const GroomLodState* FindGroomLodState(UUID groomEntity) const;

        void SetLightmapSettings(const SceneLightmapSettings& settings)
        {
            m_LightmapSettings = settings;
            if (m_LightmapRuntime)
            {
                m_LightmapRuntime->Invalidate();
            }
        }
        [[nodiscard]] const SceneLightmapSettings& GetLightmapSettings() const
        {
            return m_LightmapSettings;
        }
        [[nodiscard]] SceneLightmapSettings& GetLightmapSettings()
        {
            return m_LightmapSettings;
        }
        // The runtime-resolved lightmap state; created lazily. Never null after
        // this call, but only IsValid() once Resolve() found a non-stale bake.
        // Non-const Ref on purpose: Ref<T> propagates const through operator->,
        // and callers must Resolve()/Invalidate() the runtime.
        [[nodiscard]] Ref<SceneLightmapRuntime>& GetLightmapRuntime()
        {
            if (!m_LightmapRuntime)
            {
                m_LightmapRuntime = Ref<SceneLightmapRuntime>::Create();
            }
            return m_LightmapRuntime;
        }

        // The snow a game's simulation puts on the ground and in the trees
        // (issue #2165): presentation, never saved, copied or digested. Null, the
        // default, leaves snow to the procedural cover. Shown while
        // GetSnowSettings().Surface.Enabled.
        void SetSnowSurface(Ref<SnowSurfaceMap> surface);
        [[nodiscard]] const Ref<SnowSurfaceMap>& GetSnowSurface() const
        {
            return m_SnowSurface;
        }

        void SetSnowSettings(const SnowSettings& settings)
        {
            m_SnowSettings = settings;
        }
        [[nodiscard]] const SnowSettings& GetSnowSettings() const
        {
            return m_SnowSettings;
        }
        [[nodiscard]] SnowSettings& GetSnowSettings()
        {
            return m_SnowSettings;
        }

        // The rendering path this scene is authored for (issue #1601): a scene
        // render setting like the blocks around it, serialized in the .olo and
        // published to Renderer3D by SceneTransition::ApplySceneRenderSettings
        // whenever a host makes this scene the one it draws. Forward when the
        // file carries no key.
        void SetRenderingPath(RenderingPath path)
        {
            m_RenderingPath = path;
        }
        [[nodiscard]] RenderingPath GetRenderingPath() const
        {
            return m_RenderingPath;
        }

        void SetFogSettings(const FogSettings& settings)
        {
            m_FogSettings = settings;
        }
        [[nodiscard]] const FogSettings& GetFogSettings() const
        {
            return m_FogSettings;
        }
        [[nodiscard]] FogSettings& GetFogSettings()
        {
            return m_FogSettings;
        }

        void SetWindSettings(const WindSettings& settings)
        {
            m_WindSettings = settings;
        }
        [[nodiscard]] const WindSettings& GetWindSettings() const
        {
            return m_WindSettings;
        }
        [[nodiscard]] WindSettings& GetWindSettings()
        {
            return m_WindSettings;
        }
        /// The wind the scene is drawn with, for anything that sways beside the
        /// trees and the snow (issue #2094): the one snapshot of the displayed
        /// frame, already this frame's in a game module's frame presentation.
        /// An edit of GetWindSettings() during a frame reaches every reader with
        /// the next one. A scene that has drawn nothing yet answers with its
        /// settings. Presentation only: a simulation reads GetWindSettings()
        /// with GetSimulationTime().
        [[nodiscard]] WindField GetWindField() const
        {
            return m_FrameWind ? *m_FrameWind : WindField::From(m_WindSettings, m_AnimationClock);
        }

        void SetSnowAccumulationSettings(const SnowAccumulationSettings& settings)
        {
            m_SnowAccumulationSettings = settings;
        }
        [[nodiscard]] const SnowAccumulationSettings& GetSnowAccumulationSettings() const
        {
            return m_SnowAccumulationSettings;
        }
        [[nodiscard]] SnowAccumulationSettings& GetSnowAccumulationSettings()
        {
            return m_SnowAccumulationSettings;
        }

        void SetSnowEjectaSettings(const SnowEjectaSettings& settings)
        {
            m_SnowEjectaSettings = settings;
        }
        [[nodiscard]] const SnowEjectaSettings& GetSnowEjectaSettings() const
        {
            return m_SnowEjectaSettings;
        }
        [[nodiscard]] SnowEjectaSettings& GetSnowEjectaSettings()
        {
            return m_SnowEjectaSettings;
        }

        void SetSkinDiffusionSettings(const SkinDiffusionSettings& settings)
        {
            m_SkinDiffusionSettings = settings;
        }
        [[nodiscard]] const SkinDiffusionSettings& GetSkinDiffusionSettings() const
        {
            return m_SkinDiffusionSettings;
        }
        [[nodiscard]] SkinDiffusionSettings& GetSkinDiffusionSettings()
        {
            return m_SkinDiffusionSettings;
        }

        void SetPrecipitationSettings(const PrecipitationSettings& settings)
        {
            m_PrecipitationSettings = settings;
        }
        [[nodiscard]] const PrecipitationSettings& GetPrecipitationSettings() const
        {
            return m_PrecipitationSettings;
        }
        [[nodiscard]] PrecipitationSettings& GetPrecipitationSettings()
        {
            return m_PrecipitationSettings;
        }

        void SetStreamingSettings(const StreamingSettings& settings)
        {
            m_StreamingSettings = settings;
        }
        [[nodiscard]] const StreamingSettings& GetStreamingSettings() const
        {
            return m_StreamingSettings;
        }
        [[nodiscard]] StreamingSettings& GetStreamingSettings()
        {
            return m_StreamingSettings;
        }

        SceneStreamer* GetSceneStreamer() const
        {
            return m_SceneStreamer.get();
        }

        // ── Floating-origin / origin-rebasing (issue #429) ──────────────────
        // Scene-level config (serialized + carried through Scene::Copy). See
        // WorldOriginSettings.h for the mechanism overview.
        void SetWorldOriginSettings(const WorldOriginSettings& settings)
        {
            m_WorldOriginSettings = settings;
            SanitizeWorldOriginSettings(m_WorldOriginSettings);
        }
        [[nodiscard]] const WorldOriginSettings& GetWorldOriginSettings() const
        {
            return m_WorldOriginSettings;
        }
        [[nodiscard]] WorldOriginSettings& GetWorldOriginSettings()
        {
            return m_WorldOriginSettings;
        }

        // The absolute (authored) world coordinate that currently maps to the
        // rebased-space origin (0,0,0). Starts at (0,0,0) and accumulates -shift
        // on every RebaseOrigin, so `absolute = rebased + GetWorldOrigin()`.
        // A fresh scene starts in authored coordinates. A checkpoint preserves
        // the origin along with the rebased transforms it carries.
        [[nodiscard]] const glm::vec3& GetWorldOrigin() const
        {
            return m_WorldOrigin;
        }
        // Convert between the live rebased space (what every stored transform /
        // physics body holds) and the original authored absolute space. Use these
        // whenever gameplay/tools must reason in a frame the rebase must not move
        // (a persisted waypoint, a networked absolute position, a save file).
        [[nodiscard]] glm::vec3 RebasedToAbsolute(const glm::vec3& rebased) const
        {
            return rebased + m_WorldOrigin;
        }
        [[nodiscard]] glm::vec3 AbsoluteToRebased(const glm::vec3& absolute) const
        {
            return absolute - m_WorldOrigin;
        }

        // Shift every stored world position — root-entity TransformComponents,
        // 3D (Jolt) rigid bodies + terrain + character controllers, and 2D
        // (Box2D) bodies — by `shift`, atomically on the game thread, then
        // re-propagate world matrices and accumulate the origin offset. Only ROOT
        // entities' local translations move (children are parent-relative, so the
        // whole hierarchy translates uniformly). A zero (or non-finite) shift is a
        // no-op. Exposed for tests / tools; the runtime triggers it automatically.
        void RebaseOrigin(const glm::vec3& shift);

        // If rebasing is enabled and `referenceWorldPos` (in rebased space) is
        // beyond RebaseThreshold from the rebased origin, rebase by the grid-
        // snapped delta that brings it back near origin. Returns the applied
        // shift (zero when nothing was done). Called once per frame from
        // UpdateStreaming on the game thread with physics idle, so it never races
        // the parallel/worker-dispatched gameplay systems.
        glm::vec3 MaybeRebaseOrigin(const glm::vec3& referenceWorldPos);

        // Combine inline and asset-backed placements of an InstancedMeshComponent
        // into one contiguous buffer (cached on `imc._MergedCache`), ready for
        // submission to DrawMeshInstanced / CrowdRenderer / GPUScene.
        [[nodiscard]] std::span<const InstanceData> ResolveInstancedBatch(
            InstancedMeshComponent& imc,
            bool* outStableInputsChanged = nullptr,
            sizet* outInlineCount = nullptr) const;

        // Reconcile per-instance LightmapScaleOffset lanes in the active buffer
        // (`imc.Instances` for inline-only batches, `imc._MergedCache.Data`
        // otherwise) against `m_LightmapRuntime`.
        void ReconcileInstancedLightmapRegions(
            entt::entity entity,
            InstancedMeshComponent& imc,
            sizet inlineCount,
            sizet totalCount) const;

        DialogueVariables& GetDialogueVariables()
        {
            return m_DialogueVariables;
        }
        const DialogueVariables& GetDialogueVariables() const
        {
            return m_DialogueVariables;
        }
        DialogueSystem* GetDialogueSystem() const
        {
            return m_DialogueSystem.get();
        }

        // Node-graph gameplay logic (issue #634). Runtime-only: created at
        // OnRuntimeStart, destroyed at OnRuntimeStop, never serialized or copied
        // with the scene. Null outside a runtime session.
        [[nodiscard("Store this!")]] VisualScript::VisualScriptSystem* GetVisualScripts() const
        {
            return m_VisualScriptSystem.get();
        }

        // Caption overlay (issue #458). Created alongside the dialogue system;
        // null outside the runtime lifecycle. Game code pushes non-dialogue
        // captions through SubtitleSystem::ShowCaption.
        SubtitleSystem* GetSubtitleSystem() const
        {
            return m_SubtitleSystem.get();
        }

        // Navigation
        void SetNavMesh(const Ref<NavMesh>& navMesh);

        // Bake a navmesh from the current scene geometry, using every
        // NavMeshBoundsComponent's box (defaults if none) and off-mesh links, then
        // install it via SetNavMesh. Returns false if generation failed. Shared by
        // the OnRuntimeStart auto-bake and the floating-origin rebake path.
        bool BakeNavMesh();

        // Floating-origin rebase (issue #613): keep a live navmesh + crowd
        // consistent across an origin shift. Detour cannot be translated in place,
        // so this shifts the bake inputs (NavMeshBoundsComponent boxes / links) and
        // each agent's world-space target by `shift`, regenerates the mesh at the
        // shifted location, and restores agent targets. No-op without a live
        // navmesh. Called by RebaseOrigin.
        void RebaseNavigation(const glm::vec3& shift);

        [[nodiscard]] Ref<NavMesh> GetNavMesh() const
        {
            return m_NavMesh;
        }
        [[nodiscard]] NavMeshQuery* GetNavMeshQuery()
        {
            return m_NavMeshQuery.get();
        }
        [[nodiscard]] CrowdManager* GetCrowdManager()
        {
            return m_CrowdManager.get();
        }

        // Spatial acceleration — a uniform grid over every entity's
        // TransformComponent position, rebuilt once per runtime tick (inside
        // OnUpdateRuntime, after scripts/physics/navigation have moved entities
        // and before query consumers like AI perception run). Gameplay systems
        // use it for proximity queries instead of an O(n) scan over all
        // entities. The index is runtime-only — it reflects the most recent
        // tick and is empty before the first OnUpdateRuntime call.
        [[nodiscard]] const SceneSpatialIndex& GetSpatialIndex() const
        {
            return m_SpatialIndex;
        }

        // Convenience forwarders so gameplay code can query without reaching
        // through GetSpatialIndex(). Results are entity UUIDs; resolve them with
        // GetEntityByUUID. See SceneSpatialIndex for ordering / edge-case
        // semantics. These read the index as last rebuilt — they do NOT re-scan
        // the registry, so a query reflects positions as of the previous
        // UpdateSpatialIndex (i.e. this tick's, when called from a system that
        // runs after it).
        [[nodiscard]] TArray<UUID> QueryEntitiesInRadius(const glm::vec3& center, f32 radius) const
        {
            return m_SpatialIndex.QueryRadius(center, radius);
        }
        [[nodiscard]] TArray<UUID> QueryEntitiesInAABB(const glm::vec3& min, const glm::vec3& max) const
        {
            return m_SpatialIndex.QueryAABB(min, max);
        }
        [[nodiscard]] TArray<UUID> QueryNearestEntities(const glm::vec3& center, u32 count,
                                                        f32 maxRadius = std::numeric_limits<f32>::max()) const
        {
            return m_SpatialIndex.NearestN(center, count, maxRadius);
        }

        // Rebuild the spatial index from the live TransformComponent positions.
        // Called automatically once per OnUpdateRuntime tick; exposed so headless
        // harnesses / tools can refresh it after mutating transforms outside the
        // tick (e.g. a unit test that places entities then queries immediately).
        void UpdateSpatialIndex();

        // Compose parent-chain world matrices for every entity with a
        // TransformComponent in one flat, depth-sorted sweep (issue #499):
        // roots first, breadth-first over RelationshipComponent::m_Children,
        // so a parent's WorldTransformComponent is always written before any
        // child that reads it. Called automatically once per tick (runtime,
        // simulation, and editor-preview updates); exposed so headless
        // harnesses / tests can refresh world transforms after reparenting or
        // mutating local transforms outside a tick.
        //
        // A BoneAttachmentComponent child composes against its parent skeleton's
        // bone instead (issue #1533): parentWorld * boneGlobal * local. At runtime
        // the scheduler orders this pass after every writer of the skeleton pose
        // (the SkeletonPose channel), so the attachment follows THIS tick's pose.
        void PropagateWorldTransforms();

        // Reads the composed world matrix written by PropagateWorldTransforms()
        // for a raw entt handle (render/submission loops iterate EnTT views
        // directly rather than through the Entity wrapper). Falls back to the
        // local transform if the propagation pass hasn't run yet this tick.
        // Defined out-of-line in Scene.cpp: TransformComponent / WorldTransformComponent
        // are only forward-declared here (full definitions live in Components.h).
        [[nodiscard("Store this!")]] glm::mat4 GetWorldTransform(entt::entity entity) const;

        // Position-only consumers can read the propagated translation without
        // copying the matrix or populating a local transform cache.
        [[nodiscard]] glm::vec3 GetWorldPosition(entt::entity entity) const;
        // For game-thread placement between propagation passes.
        [[nodiscard]] glm::vec3 ComputeWorldPosition(entt::entity entity) const;
        [[nodiscard]] glm::mat4 ComputeWorldTransform(entt::entity entity) const;

        // For consumers that require a rigid rotation and axis lengths rather
        // than an affine matrix (such as particle emitters and colliders).
        // Composes the parent chain now, so it is valid between propagation
        // passes, including for an entity created or reparented this tick.
        // Policy for shear and singular parents: Scene/Pose.h.
        [[nodiscard]] WorldPose ComputeWorldTRS(entt::entity entity) const;
        // The same split, of the matrix the last PropagateWorldTransforms
        // wrote (GetWorldTransform), for a consumer that follows what was
        // drawn. Falls back to ComputeWorldTRS where that matrix holds no
        // rotation.
        [[nodiscard]] WorldPose GetWorldTRS(entt::entity entity) const;
        // Game-thread writes between propagation passes. A singular parent leaves the local pose intact.
        bool TrySetWorldPosition(entt::entity entity, const glm::vec3& position);
        bool TrySetWorldRotation(entt::entity entity, const glm::quat& rotation);
        // Orient the rendered local -Z axis, including the parent's affine basis.
        bool TrySetWorldForward(entt::entity entity, const glm::vec3& forward, const glm::vec3& up);
        [[nodiscard]] bool HasSingularParentFrame(entt::entity entity, bool planar) const;

        struct Physics2DPlacement
        {
            glm::vec3 Position;
            glm::vec2 Scale;
            f32 Angle;
            glm::mat2 OffsetToBody;
        };
        [[nodiscard]] Physics2DPlacement GetPhysics2DPlacement(entt::entity entity) const;
        void ApplyAuthoredPhysics2DPose(Entity entity) const;
        // Write a simulated body's world pose back into its TransformComponent,
        // converting into the parent's frame. Takes a WorldPose (issue #1797),
        // so a parent-local value cannot be written back as if it were world.
        void SetPhysicsWorldPose(entt::entity entity, const WorldPose& pose, const JoltScene& physics);

        // Where a local light (point, spot, sphere area) sits in the world
        // (issue #1707). Position is the light entity's composed world
        // translation, so a light parented under a moved entity shines where
        // its bulb mesh is drawn. ParentBasis is the linear part of the frame
        // the light's TransformComponent lives in (its parent's world frame,
        // bone included): a SpotLightComponent::m_Direction is authored in that
        // frame, exactly as Translation is, and the light entity's OWN rotation
        // stays unused, as it always was. A root light answers its raw
        // Translation and hands its direction back untouched, bit-for-bit what
        // it packed before. Every consumer that places a local light — the
        // renderer's light collection, the light gizmos, the path-tracing
        // reference and the lightmap staleness key — reads it here, so they
        // cannot disagree. Directional lights are not placed: their direction
        // stays world-space whatever their parent.
        struct LocalLightWorldPose
        {
            glm::vec3 Position{ 0.0f };
            glm::mat3 ParentBasis{ 1.0f };
            bool Parented = false;

            // An authored spot direction carried into the world frame, the way
            // the parent carries its children's meshes: through the parent's
            // linear part, so a mirrored or non-uniformly scaled parent aims
            // the cone where its lamp shade points. Keeps the authored length
            // (the packing does not normalise, SanitizeSpotLightDirection). A
            // parent frame that collapses the direction leaves it as authored.
            [[nodiscard]] glm::vec3 ToWorldDirection(const glm::vec3& authoredDirection) const
            {
                if (!Parented)
                    return authoredDirection;
                const glm::vec3 carried = ParentBasis * authoredDirection;
                const f32 carriedLength = glm::length(carried);
                const f32 authoredLength = glm::length(authoredDirection);
                if (!std::isfinite(carriedLength) || !(carriedLength > 1.0e-12f) || !std::isfinite(authoredLength))
                    return authoredDirection;
                return carried * (authoredLength / carriedLength);
            }
        };
        [[nodiscard("Store this!")]] LocalLightWorldPose GetLocalLightWorldPose(entt::entity entity) const;

        // How the BoneAttachmentComponent on `entity` resolves right now (issue
        // #1533): Attached plus the bone index, or the reason the entity composes
        // parent-relative instead. nullopt when the entity carries no attachment.
        // Pure — no cache, no log — so the inspector can ask it every frame and a
        // test can ask it without disturbing the warn-once bookkeeping that
        // PropagateWorldTransforms keeps.
        [[nodiscard]] std::optional<BoneAttachmentResolution> ResolveBoneAttachment(entt::entity entity) const;

        // A single-tile terrain's height field on the CPU, without the GPU: the
        // render-built TerrainData when there is one, else the heightmap file
        // decoded on the CPU, else the procedural recipe generated headless, else
        // flat: the order the render path builds its own field in. `scratch` holds generated or decoded heights. False for a
        // streamed terrain, and for a heightmap file that does not resolve or
        // decode (logged). The physics height field and
        // the navmesh bake both read it, so a bake before the first rendered
        // frame (runtime start, a server) still finds the ground (#1559).
        enum class TerrainHeightSource : u8
        {
            PreferBuilt,
            Authored,
        };
        [[nodiscard]] static bool CpuTerrainHeights(const TerrainComponent& terrain, TArray<f32>& scratch,
                                                    std::span<const f32>& outHeights, u32& outResolution,
                                                    TerrainHeightSource source = TerrainHeightSource::PreferBuilt);

        // Carry `child` on `parent` (issue #1559) -- on one of the parent's
        // skeleton bones when `boneName` is not empty -- at the given LOCAL pose,
        // and let it go again. Generic: a toy in a dog's mouth, a ball in the
        // player's hand, a sword in a fist.
        //
        // While carried, a child with a live Jolt body is KINEMATIC and follows
        // the pose the renderer draws (JoltScene::DriveCarriedBodies), instead of
        // writing its body pose back into a transform that is now parent-relative.
        // DetachEntity bakes the composed world pose into the child's own
        // transform, puts it back at the scene root, returns the body to the
        // motion type it had before it was first picked up, and gives it the
        // velocity it was being carried at, so a carried throw needs no extra
        // call. A static body cannot be carried (Jolt cannot move it) and is
        // refused before anything changes. Both return false, with a log line,
        // when they do nothing.
        bool AttachEntity(Entity child, Entity parent, std::string_view boneName,
                          const glm::vec3& localTranslation, const glm::quat& localRotation);
        // AttachEntity, keeping the child where it is in the world: its local pose
        // is the one that puts it there under the parent's (or the bone's) pose
        // as last composed -- the pose on screen, where the player touched it. A
        // parent moved again before the next composition carries the child along.
        // A hand resting on a moving dog rides the spot it touched.
        bool AttachEntityInPlace(Entity child, Entity parent, std::string_view boneName);
        bool DetachEntity(Entity child);

        // The world-space ray through a point of `camera`'s view (issue #1559):
        // `viewportUv` in [0,1]^2 with the origin at the BOTTOM-left. Built from
        // the camera's COMPOSED world transform, so a camera parented under a
        // moving character casts from where it draws. False when `camera` has no
        // CameraComponent or the point is not finite.
        bool ScreenToWorldRay(Entity camera, const glm::vec2& viewportUv, glm::vec3& outOrigin,
                              glm::vec3& outDirection) const;

        // Use the primary camera's last rendered pose, including interpolation.
        // The ray origin is in the scene's current, possibly rebased frame.
        // False until the runtime has rendered a camera.
        bool RenderedCameraScreenToWorldRay(const glm::vec2& viewportUv, glm::vec3& outOrigin,
                                            glm::vec3& outDirection) const;

        // Where a ray first meets a pickable character's SKIN (issue #1559): over
        // every entity with an enabled PickVolumesComponent. A capsule per bone,
        // fitted to its skin at rest and carried by its CURRENT palette, is the
        // broad phase; the triangles of the bones whose capsules the ray enters
        // are then posed (skinned on the CPU, morphs included) and intersected,
        // nearest capsule first, so the hit lies on the animated surface rather
        // than on a proxy centimetres off it. `direction` need not be unit length.
        // Fits are cached per entity and redone when the surface or skeleton
        // changes. False when no skin is hit within `maxDistance`.
        bool RaycastPickVolumes(const glm::vec3& origin, const glm::vec3& direction, f32 maxDistance,
                                PickVolumeHit& outHit);

        // Audio Events
        [[nodiscard]] Audio::AudioCommandRegistry* GetAudioCommandRegistry()
        {
            return m_AudioCommandRegistry.get();
        }

        // Gameplay event dispatcher — quest/inventory systems publish their
        // POD notification payloads here; UI / audio / scripting subscribe.
        // Always non-null (constructed in the Scene ctor). See GameplayEventBus.h.
        // Defined out-of-line so Scene.h only needs the forward declaration.
        [[nodiscard]] GameplayEventBus& GetGameplayEvents();
        [[nodiscard]] const GameplayEventBus& GetGameplayEvents() const;

        // Moves the running scene's camera at the display's rate (SceneViewDriver.h). Stepped at the
        // top of every runtime frame's rendering half and dropped on OnRuntimeStop.
        void SetViewDriver(std::unique_ptr<SceneViewDriver> driver)
        {
            m_ViewDriver = std::move(driver);
        }
        [[nodiscard]] SceneViewDriver* GetViewDriver()
        {
            return m_ViewDriver.get();
        }

        // Runtime UI navigation + widget-event state (focus target, OnClick /
        // OnValueChanged / OnSubmit delegates). Runtime-only — never serialized
        // or copied, Clear()ed on OnRuntimeStop. Driven by UINavigationSystem
        // each OnUpdateRuntime tick. Always non-null (constructed in the ctor).
        // Defined out-of-line so Scene.h only needs the forward declaration.
        [[nodiscard]] UIDataLayer& GetUIData()
        {
            return *m_UIData;
        }
        [[nodiscard]] UINavigation& GetUINavigation();
        [[nodiscard]] const UINavigation& GetUINavigation() const;

        // Recover the entity that owns a component instance stored in this
        // scene's registry. Returns a null Entity if `component` is not one of
        // this registry's T components. Used by the scripting glue, which binds
        // methods on component references without a handle back to the owning
        // entity (needed to stamp gameplay events with the entity UUID).
        // O(n) in the number of live T components — fine at script-call rates.
        template<typename T>
        [[nodiscard]] Entity GetEntityForComponent(const T& component);

        // Editor-mode streamer management (allows streaming preview without entering Play mode)
        void InitializeEditorStreamer();
        void ShutdownEditorStreamer();

        // Asset interface
        static AssetType GetStaticType()
        {
            return AssetType::Scene;
        }
        AssetType GetAssetType() const override
        {
            return GetStaticType();
        }

        /// The MeshSource an animated entity is actually drawn from this frame:
        /// the LOD level the deformation pass wrote, or the entity's own source
        /// when it has no animated LOD selection (#1227).
        ///
        /// PUBLIC because it is the one resolver, and #1249 found out what
        /// happens when a second consumer guesses. The editor's "does this
        /// binding still fit?" read-out and its Build Binding action were
        /// resolving `MeshComponent::m_MeshSource` directly while the runtime
        /// resolved this — so on an LOD-grouped body the inspector cooked and
        /// validated against one surface and the renderer refused against
        /// another, showing a green "Attaches" next to a coat stuck at its bind
        /// pose. Every consumer asks this and nothing else.
        [[nodiscard]] static Ref<MeshSource> ResolveAnimatedSurface(const LODGroupComponent* lodComp,
                                                                    const MeshComponent& meshComp);

        /// The Skeleton behind a body, resolved the way the deformation resolves
        /// it: the entity's SkeletonComponent first, then the surface's own.
        /// Both authoring shapes exist in this repo and a consumer that
        /// understood only one would silently stop deforming on the other.
        ///
        /// Returns a CONST pointer: every consumer of it only reads the palettes
        /// and the history flags, and the deformation must never be the thing
        /// that writes a pose.
        [[nodiscard]] static const Skeleton* ResolveSurfaceSkeleton(const SkeletonComponent* skeletonComp,
                                                                    const Ref<MeshSource>& surface);

        /// The per-imported-material patches (MaterialOverridesComponent, issue
        /// #1533) this entity's submeshes shade with, prepared against
        /// `importedTable` — the imported materials of the MeshSource (or Model)
        /// the caller is about to resolve submeshes of. Null when the entity has
        /// no overrides, or when a MaterialComponent overrides every submesh
        /// anyway.
        ///
        /// PUBLIC and the ONE way in, for the reason ResolveAnimatedSurface is:
        /// every path that shades or records the entity's submeshes — the scene
        /// draw loops, the GPU Scene records, the lightmap gather and bake key,
        /// the reference path tracer, olo_material_get — asks here, so none of
        /// them can shade a submesh the others see differently. What the list
        /// does against the table (an unknown name, a duplicate, shadowing by a
        /// MaterialComponent) is logged once per edit of the list, not silently
        /// ignored. Game thread only.
        [[nodiscard]] const MaterialOverrideCache* PrepareMaterialOverrides(entt::entity entity,
                                                                            std::span<const Ref<Material>> importedTable);

        struct VirtualMeshDraw
        {
            Ref<MeshSource> Source;
            const MaterialOverrideCache* Patches;
            bool UseVirtualGeometry;
        };

        /// Prepare the entity's single patch cache for the selected Deferred draw.
        [[nodiscard]] VirtualMeshDraw PrepareVirtualMeshDraw(entt::entity entity, const Ref<MeshSource>& source,
                                                             bool virtualGeometryEnabled);

      private:
        template<typename T>
        void OnComponentAdded(Entity entity, T& component);

        // Runtime-owned helpers (see RuntimeOwnedTag).
        [[nodiscard]] bool OwnsLiveEntity(Entity entity) const;
        [[nodiscard]] bool ResolveRuntimeOwned(entt::entity start, std::unordered_map<entt::entity, bool>* memo) const;

        // Called by Entity::RemoveComponent before the component is erased
        // from the registry, so subsystem teardown can read runtime state
        // (e.g. m_RuntimeBodyToken for Rigidbody3DComponent). The primary
        // template is intentionally declaration-only — every component type
        // that supports RemoveComponent<T>() has an explicit specialisation
        // in Scene.cpp, mirroring the OnComponentAdded pattern. The compiler
        // emits an unresolved-symbol error for any component type that adds
        // RemoveComponent<T>() callsites without a matching specialisation,
        // forcing the engine author to acknowledge the new component's
        // teardown semantics.
        template<typename T>
        void OnComponentRemoved(Entity entity, T& component);

        void RenderScene(EditorCamera const& camera);
        void RenderScene3D(EditorCamera const& camera);
        void RenderScene3D(Camera const& camera, const glm::mat4& cameraTransform);
        // The runtime overload above with the clip planes handed in: it reads
        // them off the primary CameraComponent, an additional view brings its own.
        void RenderScene3DFromCamera(Camera const& camera, const glm::mat4& cameraTransform, f32 cameraNearClip,
                                     f32 cameraFarClip);
        void RenderAdditionalView3D(const SceneViewRequest& request);
        // Brackets one 3D frame of this scene. With no additional view
        // requested it does nothing at all. With some, it opens the renderer's
        // physical frame, renders the views asked for ahead of the main view,
        // and on destruction renders the rest and closes the frame.
        class AdditionalViewFrame
        {
          public:
            explicit AdditionalViewFrame(Scene& scene);
            ~AdditionalViewFrame();
            AdditionalViewFrame(const AdditionalViewFrame&) = delete;
            AdditionalViewFrame& operator=(const AdditionalViewFrame&) = delete;
            AdditionalViewFrame(AdditionalViewFrame&&) = delete;
            AdditionalViewFrame& operator=(AdditionalViewFrame&&) = delete;

          private:
            Scene& m_Scene;
            TArray<SceneViewRequest> m_Requests;
        };
        void ProcessScene3DSharedLogic(const glm::mat4& viewMatrix, const glm::mat4& projectionMatrix,
                                       const glm::vec3& cameraPosition,
                                       f32 cameraNearClip, f32 cameraFarClip);
        void LoadAndRenderSkybox(const glm::vec3& cameraPosition);
        // The camera's height over the world's y = 0, the same for every view of a
        // physical frame: how much air the clock's sun and sky are seen through.
        [[nodiscard]] f32 SkyViewerHeight(const glm::vec3& cameraPosition);
        // Override the global IBL when a baked reflection probe contains the
        // camera. Falls through (no-op) when no probe applies, leaving the
        // EnvironmentMapComponent IBL set by LoadAndRenderSkybox in place.
        void ApplyReflectionProbeOverride(const glm::vec3& cameraPosition);
        void RenderParticleSystems(const glm::vec3& camPos, f32 nearClip, f32 farClip);
        void RenderUIOverlay();
        // Hand the 3D frame about to be rendered through an editor camera what
        // is laid over it: tilemaps, world text and the UI overlay, drawn by
        // the UI composite pass. Called by BOTH editor-camera entry points
        // (OnUpdateEditor and OnUpdateSimulation) ahead of RenderScene3D; a
        // frame rendered without it shows none of the three. `camera` must
        // outlive the frame.
        void QueueEditorOverlay(EditorCamera const& camera);
        // Submit every world sprite, circle or text into the 2D batch that is
        // open, farthest from the camera first and ties by UUID, so overlapping
        // ones stack the same way in Edit, Simulate and Play (#1700). Every
        // site that draws them calls these; `viewMatrix` is that site's camera.
        void DrawWorldSprites(const glm::mat4& viewMatrix);
        void DrawWorldCircles(const glm::mat4& viewMatrix);
        void DrawWorldText(const glm::mat4& viewMatrix);
        struct WorldSpace2DEntry;
        template<typename Component>
        TArray<WorldSpace2DEntry> CollectBackToFront(const glm::mat4& viewMatrix);
        // Submit every TilemapComponent's visible chunks into the batch that is
        // already open (issue #646). Called from all three 2D draw sites — the
        // editor camera, the 2D-only runtime frame and the 3D UI-composite
        // overlay — so a tilemap is never visible in one and missing from
        // another. `viewProjection` is whatever BeginScene was given, and is the
        // frustum the chunk culler tests against.
        void RenderTilemaps(const glm::mat4& viewProjection);
        // Create the static Box2D bodies backing every TilemapComponent with
        // GenerateColliders set (issue #646). Called at the end of
        // OnPhysics2DStart, once the world exists.
        void BuildTilemapColliders();
        void ProcessSnowDeformers(Timestep ts, TMap<u64, glm::vec3>& prevPositions);

        // Sub-stages of the runtime tick, shared by OnUpdateRuntime (single
        // step) and OnUpdateRuntimeFixed (accumulated fixed steps). Splitting
        // them lets the windowed loop run the simulation N times per displayed
        // frame while rendering exactly once (issue #452).
        //   UpdateStreaming     — locale refresh + scene streaming; once per frame.
        //   SimulateRuntimeStep — one gameplay tick (scripts, physics, AI, …);
        //                         advances by exactly `ts` and bumps the tick
        //                         counter. The pause / single-step gate lives in
        //                         the callers, not here.
        //   RenderRuntime       — camera resolve + UI layout + draw; once per frame.
        void UpdateStreaming();
        void SimulateRuntimeStep(Timestep ts);
        void RenderRuntime(Timestep ts);

        // Step the animation clock and publish the wind for the frame about to
        // be displayed (issue #2094). Every OnUpdate* calls it before the
        // frame's first reader: GPU emitters simulate, a game module presents
        // and foliage is queued for ray tracing before the frame is rendered.
        // `eye` is the camera, for the turbulence volume. Nothing happens in a
        // frame that draws no 3D: its GPU emitters keep the last drawn wind.
        // The eye the next OnUpdateRuntime draws from: a presentation override's camera, else the
        // primary one. Nothing without either: that frame draws nothing.
        [[nodiscard]] std::optional<glm::vec3> DisplayedEye() const;
        void BeginDisplayedFrame(const glm::vec3& eye);
        void StepDisplayedInstant(const glm::vec3& eye);
        [[nodiscard]] glm::vec3 PrimaryCameraPosition() const; // world space; the origin without a camera

        // ── Render interpolation snapshots (issue #502) ─────────────────────
        // A per-entity local-transform pose captured at a fixed-tick boundary.
        // Deliberately NOT named *Component so it never gets swept into the
        // generated ECS/serializer tuples — it is transient render state.
        struct InterpTransform
        {
            glm::vec3 Translation{ 0.0f };
            glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 Scale{ 1.0f };
        };
        // Snapshot every entity's live local TransformComponent into `out`
        // (clearing prior contents). Keyed by the raw entt entity id.
        void CaptureLocalTransforms(std::unordered_map<u32, InterpTransform>& out);
        // Compose the interpolated pose for `entity` at the current alpha
        // (m_RenderInterpAlpha) into `out`. Returns false (leaving `out`
        // untouched) when interpolation is disabled, no snapshot pair exists, or
        // the entity is absent from one of the snapshots — callers then use the
        // live transform.
        [[nodiscard]] bool ComputeInterpolatedLocal(entt::entity entity, InterpTransform& out) const;
        // True when this frame should render interpolated poses: the toggle is
        // on, a snapshot pair exists, and m_RenderInterpAlpha > 0.0f (alpha == 0
        // renders the current pose verbatim, so the overwrite is skipped).
        [[nodiscard]] bool ShouldInterpolateThisFrame() const;
        // Step 2D (Box2D) + 3D (Jolt, incl. m_SimulationTime-driven buoyancy)
        // physics one tick and sync the results back onto the ECS transforms
        // (Rigidbody2D / Rigidbody3D / CharacterController3D). This is the
        // SYNCHRONOUS whole-step path, used by the editor Simulate-mode tick
        // (OnUpdateSimulation). The runtime gameplay schedule instead drives the
        // kick/fence split below so the ECS-free world step can overlap the
        // physics-shadow systems; both paths share PostPhysicsSync and the
        // JoltScene phase methods, so they cannot drift. The caller advances
        // m_SimulationTime before calling.
        void StepPhysics(Timestep ts);

        // ── Async physics split (issue #453, UE TG_DuringPhysics analog) ────────
        // KickPhysicsStep — GAME THREAD. Queues buoyancy forces, drains queued
        //   contact events, advances the fixed-step accumulator, runs the ECS-
        //   reading character/vehicle phase, then launches the ECS-free world
        //   step (Box2D + Jolt world update) as an engine task. Falls back to
        //   fully-synchronous stepping when the frame authorizes != 1 fixed step
        //   (idle / hitch catch-up), when parallel execution is disabled, or
        //   when there is no 3D physics scene — the fallback is bit-identical to
        //   StepPhysics' stepping order.
        // FencePhysicsStep — GAME THREAD. Joins the in-flight world step, runs
        //   the joint-break phase (ECS reads + event publish, per-step impulse
        //   state must be consumed before the next world update), writes body
        //   poses back to the ECS transforms, and runs PostPhysicsSync. Every
        //   downstream transform consumer is ordered after this node by the
        //   derived graph. Between kick and fence, only the physics-shadow
        //   systems (see GetGameplayScheduler) run — on the game thread, so they
        //   need no worker-thread-safety audit, only physics-independence.
        void KickPhysicsStep(Timestep ts);
        void FencePhysicsStep();
        // Cloth readback + Box2D / Jolt rigid-body / character-controller ECS
        // transform sync — the tail shared verbatim by StepPhysics (sync path)
        // and FencePhysicsStep (async path).
        void PostPhysicsSync();

        // ── Gameplay systems that make up one SimulateRuntimeStep tick ──────────
        // Each is one node in the declarative dependency graph (issue #453); the
        // execution order is DERIVED from the read/write + before/after
        // constraints declared in GetGameplayScheduler(), not from the order these
        // are called here. Bodies are the historical hard-coded blocks, moved out
        // of SimulateRuntimeStep verbatim so the derived sequential run is a
        // bit-for-bit no-op. See SystemScheduler.h.
        void UpdateScripts(Timestep ts);       // C# + Lua entity OnUpdate
        void UpdateVisualScripts(Timestep ts); // node-graph gameplay logic (issue #634)
        void UpdateCinematics(Timestep ts);    // authored sequence playback
        // Reusable player + camera rig (issue #645). Split across two nodes for
        // ORDERING, not for parallelism: the input/movement half must land
        // before the physics kick so the same tick's step integrates it, while
        // the camera half must observe the target's FINAL pose and so runs last.
        // See PlayerRigSystem.h.
        void UpdatePlayerRig(Timestep ts);       // input -> character motion (pre-physics)
        void UpdateCameraRig(Timestep ts);       // spring-arm camera placement (post-everything)
        void UpdateDialogue(Timestep ts);        // dialogue runner
        void UpdateSubtitles(Timestep ts);       // caption overlay (issue #458)
        void UpdateLocomotion(Timestep ts);      // velocity->animation-parameter controller (issue #631)
        void UpdateGroomWetness(Timestep ts);    // waterline-driven wet coats (issue #1615)
        void UpdateRetargeting(Timestep ts);     // live-retarget clip bake (issue #631)
        void UpdateAnimation(Timestep ts);       // skeletal + morph-only sampling
        void UpdateAnimationGraphs(Timestep ts); // animation state machines
        void UpdateRootMotion(Timestep ts);      // apply extracted root-motion deltas (issue #631)
        void EvaluateMorphTargets();             // deform meshes from morph weights
        // Resolve, once per frame at the frame boundary, which conventional mesh LOD
        // level every ANIMATED entity's shared surface is drawn at (#1227). Must run
        // before the morph deformation pass: that pass writes into the very mesh the
        // renderer is about to draw, so the two have to agree on which mesh that is.
        void SelectAnimatedSurfaceLOD();
        void UpdateNavigation(Timestep ts); // pathfinding / crowds
        void UpdatePerception(Timestep ts); // AI sight sensing
        void UpdateAI(Timestep ts);         // behavior trees / FSM / GOAP
        // Flocking is split across two nodes (issue #731): the neighbour search
        // + force solve is worker-safe because it writes nothing but each
        // agent's own component, while the integrate/move half writes
        // TransformComponent and so must stay on the game thread. See
        // FlockingSystem.h for the full rationale.
        void UpdateBoidSteering(Timestep ts); // neighbour search + steering forces (worker-safe)
        void UpdateBoidMovement(Timestep ts); // integrate velocity + move entities (game thread)
        // Walk the reproducible animal population along its authored paths
        // (issue #1258). Registered in the gameplay scheduler as "AnimalPaths".
        void UpdateAnimalPaths(Timestep ts);
        void UpdateInventory(Timestep ts);     // pickups / despawn
        void UpdateDiscovery(Timestep ts);     // landing-trigger discovery loop + objective UI (issue #881)
        void UpdateDestructibles(Timestep ts); // shatter breakables + age/cleanup debris (issue #459)
        void UpdateQuest(Timestep ts);         // quest timers / conditions
        void UpdateProgression(Timestep ts);   // XP/level resolution + point grants (issue #635)
        void UpdateAbilities(Timestep ts);     // gameplay ability system
        void UpdateCombat(Timestep ts);        // weapon input, traces, and projectiles (post-physics)
        void UpdateAudio(Timestep ts);         // listener/source pose sync + events
        // Places the listener: the active AudioListenerComponent, or the primary camera
        // in a scene that has none.
        void SyncAudioListener();
        // Particle update is split by GPU usage (issue #576): the CPU partition
        // is worker-dispatchable (Parallelizable), the GPU partition stays on the
        // game thread because it issues GL compute. UpdateParticlesPartition does
        // the shared camera-LOD + group walk; each wrapper picks its partition.
        void UpdateParticlesCPU(Timestep ts); // CPU-only systems (worker-safe)
        void UpdateParticlesGPU(Timestep ts); // GPU / GL-compute systems (game thread)
        void UpdateParticlesPartition(Timestep ts, bool gpuPartition);
        void UpdateSnowDeformers(Timestep ts); // snow deformation stamps + ejecta
        void UpdateBoatWake(Timestep ts);      // boat hull-pose history + wake splats (#967)

      public:
        // The process-wide gameplay system schedule. Built once (thread-safe
        // function-local static), shared across every Scene / tick because each
        // system's exec callback takes the Scene by reference and captures nothing
        // instance-specific. Building it derives the execution order and throws
        // SystemSchedulerError if the authored graph is cyclic or references an
        // unknown system. Public for tests / diagnostics (DependsOn seam queries);
        // the systems it runs are still private Scene members.
        static SystemScheduler& GetGameplayScheduler();

        // Adds the engine's own gameplay systems, with their declared reads,
        // writes and ordering, to `scheduler`. GetGameplayScheduler builds the
        // process-wide schedule from it; GameModuleHost builds a trial schedule from
        // it to check a native game module's systems before installing the module.
        static void AddEngineGameplaySystems(SystemScheduler& scheduler);

        // The derived gameplay-system execution order, for tests / diagnostics.
        // Proves the scheduler reproduces the historical hard-coded sequence.
        static const TArray<FString>& GetGameplaySystemOrderForTesting();

        // What this scene holds for the native game module (issue #1731): the
        // queue of submitted commands and the store of published read-only state
        // views and the pinned content. A Play copy starts with a fresh state.
        [[nodiscard]] GameSceneState& GetGameState();
        [[nodiscard]] const GameSceneState* FindGameState() const
        {
            return m_GameState.get();
        }
        void PinGameContent();

        // Builds the active module's starting state for a new world, once per
        // scene (GameModuleRegistry::NewWorld, issue #1849). OnRuntimeStart calls
        // it with no parameters; a host that needs a seed or data (the fixture
        // runner, a trace replay) calls it first, and the later call does nothing.
        void PrepareNewGameWorld(const GameNewWorldParams& params);

        // The game module's command point: applies every queued command, in
        // submission order, on the calling (game) thread. Runs at the start of
        // each simulation step and once per paused frame (`stepped` false: no
        // system runs after it); public so a host that drives the scene by hand
        // can add one. See GameCommands.h.
        void ApplyGameCommands(bool stepped = true);

      private:
      private:
        entt::registry m_Registry;
        u32 m_ViewportWidth = 0;
        u32 m_ViewportHeight = 0;
        glm::vec2 m_ViewportOffset{ 0.0f, 0.0f };
        UIOverlayFn m_UIOverlay = nullptr;
        std::optional<ScenePresentationOverride> m_PresentationOverride;
        glm::mat4 m_CameraViewProjection{ 1.0f }; // Cached for UI world-anchor projection
        struct RuntimeCameraView
        {
            glm::mat4 ViewProjection;
            glm::vec3 SceneOrigin;
        };
        std::optional<RuntimeCameraView> m_LastRenderedRuntimeView;
        std::unique_ptr<SceneViewDriver> m_ViewDriver;
        bool m_IsRunning = false;
        StartupScriptCall* m_ActiveStartupScript = nullptr;
        bool m_BlockCheckpointLoad = false;
        // Inside OnUpdateRuntime / OnUpdateRuntimeFixed: a checkpoint load from
        // here must not stop the runtime under its caller.
        bool m_InRuntimeTick = false;
        bool StopRuntimeForCheckpoint();
        // The save QueueCheckpointLoad recorded during this tick: its file (for
        // messages) and its validated payload. Empty = none.
        FString m_QueuedCheckpointLoad;
        std::vector<u8> m_QueuedCheckpointPayload;
        void ClearQueuedCheckpointLoad()
        {
            m_QueuedCheckpointLoad.Reset();
            m_QueuedCheckpointPayload = {};
        }
        // Restores the queued checkpoint, once no update is on the stack.
        void ApplyQueuedCheckpointLoad();
        void UpdateRuntimeTick(Timestep ts);
        void UpdateRuntimeFixedTick(Timestep frameTs, f32 fixedDt);
        bool m_IsPaused = false;
        bool m_WeatherPaused = false;
        bool m_PendingReload = false;
        // Profiler section spanning the current Play or Simulate session (0 = none).
        u32 m_SessionProfileSection = 0;
        // Script-requested scene to switch to, unresolved. Empty = no request.
        FString m_PendingSceneLoad;
        // Optional save slot restored into the loaded scene before runtime
        // startup. Empty means an ordinary authored-scene transition.
        FString m_PendingSceneLoadSaveSlot;
        int m_StepFrames = 0;
        u64 m_TerrainFrameCounter = 0;
        // SkyViewerHeight: this physical frame's viewer.
        bool m_HasSkyViewer = false;
        u64 m_SkyViewerFrame = 0;
        f32 m_SkyViewerHeight = 0.0f;
        u64 m_StreamingFrameCounter = 0;
        // Fixed-timestep accumulator for OnUpdateRuntimeFixed: leftover real
        // time (< fixedDt) carried into the next frame. Tick counter increments
        // once per SimulateRuntimeStep.
        f32 m_FixedTimeAccumulator = 0.0f;
        u64 m_SimulationTick = 0;
        // Native game module state (issue #1731); null until first used.
        Scope<GameSceneState> m_GameState;
        // Render interpolation (issue #502). The two most recent fixed-tick
        // local-transform poses (m_InterpPrev = one tick behind m_InterpCurr),
        // the blend factor for the last render (accumulator / fixedDt), whether
        // a valid snapshot pair exists yet, and the enable toggle (on by
        // default). Maps are keyed by the raw entt entity id; cleared/refilled
        // each capture so destroyed entities drop out naturally.
        std::unordered_map<u32, InterpTransform> m_InterpPrev;
        std::unordered_map<u32, InterpTransform> m_InterpCurr;
        f32 m_RenderInterpAlpha = 0.0f;
        bool m_HasInterpSnapshots = false;
        bool m_RenderInterpolationEnabled = true;
        // Deterministic simulation clock (seconds), advanced by exactly `ts` per
        // sim tick, used for time-driven physics (buoyancy wave phase) so it is
        // reproducible across frame pacings / rollback instead of wall-clock.
        // Reset to 0 at OnRuntimeStart.
        f32 m_SimulationTime = 0.0f;
        // Spiral-of-death cap: most fixed steps a single frame may run before
        // the accumulator is clamped and excess wall-time dropped. 15 mirrors
        // Application::s_MaxTimestep (0.25 s) at the 60 Hz default.
        static constexpr u32 kMaxFixedStepsPerFrame = 15;
        // Last-observed LocalizationManager generation. LocalizationSystem
        // compares against this to skip the LocalizedTextComponent sweep when
        // nothing's changed. Starts at 0 so the first tick always refreshes.
        u64 m_LocalizationGeneration = 0;
        friend class LocalizationSystem;
        bool m_Is3DModeEnabled = false;    // Toggle for 3D rendering mode
        bool m_RenderingEnabled = true;    // Skip rendering when throttled
        bool m_ShowGrid = true;            // Viewport grid visibility
        bool m_ShowLightGizmos = true;     // Light gizmo visibility
        bool m_ShowWorldAxisHelper = true; // World-origin XYZ axes visibility
        bool m_ShowCameraFrustums = true;  // Per-CameraComponent frustum gizmo visibility
        f32 m_GridSpacing = 1.0f;          // Viewport grid spacing
        f32 m_LastAnimationTime = -1.0f;   // Tracks previous-frame animation time for wind/water/foliage velocity reprojection
        // The previous animation time every view of the current physical frame
        // uses (ADR 0026): latched by the frame's primary view, so a second view
        // does not read the first view's "now" as its "previous".
        f32 m_FramePrevAnimationTime = -1.0f;
        TArray<AmbientOccluder> m_AmbientOccluders;        // see SetAmbientOccluders
        bool m_ClosedSkyShade = false;                     // see SetClosedSkyShade
        TArray<SceneViewRequest> m_AdditionalViewRequests; // see RequestAdditionalView
        std::optional<glm::mat4> m_ShadowFitProjection;    // the drawing additional view's, see SceneViewRequest
        // Animation clock for water/foliage/wind. NOT the wall clock: it stops
        // while the scene is paused. See ProcessScene3DSharedLogic.
        f32 m_AnimationClock = 0.0f;
        f32 m_AnimationClockWall = -1.0f;       // last wall-clock sample, -1 = unseeded
        bool m_DisplayedInstantStepped = false; // stepped for a frame that is not rendered yet
        std::optional<WindField> m_FrameWind;   // see GetWindField
        WindSettings m_PublishedWindSettings;   // m_WindSettings as the renderer last took them
        bool m_PreviousMouseButtonDown = false; // Track mouse state for UI input
        // See SetPaused: a resume holds the buttons until a step has run and the mouse has been
        // up; the two may come in either order.
        enum class UIButtonHold : u8
        {
            None,
            UntilStepAndMouseUp,
            UntilStep,   // the mouse has been up since the resume
            UntilMouseUp // a step has run since the resume
        };
        UIButtonHold m_UIButtonHold = UIButtonHold::None;
        // No press from before now becomes a click later, and no slider follows the pointer without a
        // new one: for a resume, and for an interface that goes.
        void LetGoOfWidgets();
        bool m_UILayoutResolvedThisFrame = false;               // Guard against double ResolveLayout per frame
        glm::vec2 m_RuntimeCameraLastMouse{ 0.0f, 0.0f };       // FPS fly-camera mouse tracking
        SkeletonVisualizationSettings m_SkeletonVisualization;  // Editor skeleton visualization
        PostProcessSettings m_PostProcessSettings;              // Post-processing settings
        RenderingPath m_RenderingPath = RenderingPath::Forward; // Authored rendering path (issue #1601)
        SnowSettings m_SnowSettings;                            // Snow rendering settings
        Ref<SnowSurfaceMap> m_SnowSurface;                      // Published by the game, runtime only
        FogSettings m_FogSettings;                              // Fog & atmospheric scattering settings
        WindSettings m_WindSettings;                            // Wind simulation settings
        SnowAccumulationSettings m_SnowAccumulationSettings;    // Snow accumulation & deformation
        SnowEjectaSettings m_SnowEjectaSettings;                // Snow ejecta particle settings
        SkinDiffusionSettings m_SkinDiffusionSettings;          // Skin subsurface diffusion settings (issue #1689)
        PrecipitationSettings m_PrecipitationSettings;          // Precipitation system settings
        StreamingSettings m_StreamingSettings;                  // Scene streaming settings
        WorldOriginSettings m_WorldOriginSettings;              // Floating-origin / rebase config (issue #429)
        SceneLightmapSettings m_LightmapSettings;               // Baked-GI lightmap settings (issue #439)
        // Runtime-resolved lightmap state (atlas texture + per-entity regions).
        // Deliberately NOT copied by Scene::Copy() — the runtime copy
        // re-resolves at Play start so stale state cannot survive a transition.
        Ref<SceneLightmapRuntime> m_LightmapRuntime;

        // Issue #864: signature of the last virtual-geometry "silent zero" state warned
        // about, so the per-frame check in the submission loop logs a state CHANGE rather
        // than the same line every frame. 0 means "not currently in the silent-zero state",
        // which is also what re-arms the warning if a fixed scene breaks again.
        u64 m_VirtualGeometrySilentZeroWarned = 0;

        // Runtime-only origin accumulator: absolute = rebased + m_WorldOrigin.
        // Reset to (0,0,0) at OnRuntimeStart; never serialized or copied.
        glm::vec3 m_WorldOrigin{ 0.0f };

        // Durable identity for the GPU-scene extraction owner. A pointer is not
        // sufficient: an allocator may reuse a destroyed Scene's address and
        // accidentally carry temporal history into the replacement scene.
        // Vulkan also starts a new table when a checkpoint replaces the
        // registry in place. The incoming staging scene supplies its token.
        UUID m_GPUSceneOwnerToken;
        std::unique_ptr<CrowdRenderer> m_CrowdRenderer;
        std::unique_ptr<ModelRecordCache> m_ModelRecords;

        // Per-entity previous positions for velocity estimation (snow ejecta)
        TMap<u64, glm::vec3> m_RuntimeSnowPrevPositions;
        TMap<u64, glm::vec3> m_EditorSnowPrevPositions;
        // Bounded, time-stamped hull-pose history per boat (issue #967).
        // Scene-owned, and split runtime/editor exactly like the snow maps
        // above, so it dies with the scene instead of leaking a trail from one
        // play session into the next.
        TMap<u64, BoatWakeTrail> m_RuntimeBoatWakeTrails;
        TMap<u64, BoatWakeTrail> m_EditorBoatWakeTrails;

        b2WorldId m_PhysicsWorld = b2_nullWorldId;
        std::unique_ptr<JoltScene> m_JoltScene;
        struct TerrainCollisionPlacement
        {
            glm::mat4 Model;
            glm::mat3 ShapeBasis;
            glm::quat Rotation;
            bool Streamed;
        };
        std::unordered_map<entt::entity, TerrainCollisionPlacement> m_TerrainCollisionFrames;
        std::unordered_map<entt::entity, u32> m_TerrainCollisionRetryTicks;
        TerrainCollisionPlacement CaptureTerrainCollisionFrame(entt::entity entity, bool streamed) const;
        std::optional<TerrainCollisionPlacement> TerrainCollisionFrameForRender(entt::entity entity, bool streamed) const;
        void RebuildTerrainCollision(Entity entity, TerrainComponent& terrain, const TerrainCollisionPlacement& frame);
        void SyncStreamingTerrainCollision(Entity entity, TerrainComponent& terrain, const TArray<Ref<TerrainTile>>& readyTiles,
                                           const TerrainCollisionPlacement& frame);
        void SyncTerrainCollisionFrames();
        std::unordered_set<entt::entity> m_RejectedPhysicsWritebacks;
        void ReportPhysicsWriteback(entt::entity entity, bool rejected);
        bool m_DeserializingStreamedEntities = false;

        // PBF fluid solver instances (issue #630), lazily created by
        // FluidSystem; destroyed with the scene on the game thread (the GPU
        // solver owns GL buffers). unique_ptr with an incomplete FluidWorld is
        // fine — ~Scene() is defined in Scene.cpp where the type is complete.
        std::unique_ptr<FluidWorld> m_FluidWorld;

        // In-flight async physics world step (issue #453): launched by
        // KickPhysicsStep, joined by FencePhysicsStep within the SAME tick — it
        // never outlives a SimulateRuntimeStep call, so no teardown handling is
        // needed. Invalid whenever the kick took the synchronous fallback.
        Tasks::TTask<void> m_PhysicsStepTask;
        // Fixed steps the current frame authorized (BeginSteps) and whether the
        // kick launched the world step asynchronously — the fence uses these to
        // run the deferred joint-break phase only on the async single-step path.
        u32 m_PhysicsStepsThisFrame = 0;
        bool m_PhysicsStepRanAsync = false;

        // Cloth soft-body runtime state (issue #460), keyed by the owning ClothComponent
        // entity. Built at OnPhysics3DStart, torn down at OnPhysics3DStop; never serialized
        // or copied. m_Positions / m_Normals are CPU buffers refreshed each runtime tick from
        // JoltScene::GetClothVertices (GPU-free — functional tests read them, the dedicated
        // server needs no GL). m_RenderMesh is the deforming render mesh, built and its VBO
        // updated lazily only inside the GL render pass; a headless run leaves it null.
        struct ClothRuntimeState
        {
            Ref<MeshSource> m_RenderMesh;
            TArray<glm::vec3> m_Positions;
            TArray<glm::vec3> m_Normals;
            u32 m_Columns = 0;
            u32 m_Rows = 0;

            // Skeleton attachment (issue #460 cape slice). Resolved once at physics start
            // from ClothComponent::m_AttachmentEntity / m_AttachmentBone. When inactive the
            // cloth's pinned vertices stay welded to the world (pre-cape behaviour).
            bool m_AttachmentActive = false;
            UUID m_AttachEntity = 0;        // entity carrying the SkeletonComponent to follow
            i32 m_AttachBoneIndex = -1;     // -1 = use m_AttachEntity's own world transform
            TArray<u32> m_AttachedVertices; // pinned particle indices, into m_Positions order
            // Each pinned vertex's rest position expressed in the resolved bone's local
            // frame at bind time. target_world = boneWorld_now * m_AttachedLocalOffsets[i].
            TArray<glm::vec3> m_AttachedLocalOffsets;
        };
        std::unordered_map<UUID, ClothRuntimeState> m_ClothRuntime;

        // ── Groom surface binding runtime (issue #1249) ───────────────
        //
        // Per-entity working state for a groom bound to a body: the scratch
        // buffers the per-frame deformation fills, and the identity of
        // everything the previous frame's strand positions depend on.
        //
        // KEYED BY UUID and held HERE rather than on GroomBindingComponent, the
        // same split m_ClothRuntime makes for its weld offsets: this is
        // per-frame working data, and keeping it out of the component is what
        // lets the component stay trivially copyable, hole-free and
        // automatically scene-serialized.
        //
        // The identity fields exist to answer ONE question every frame — "are
        // this entity's previous-frame strand positions still about the same
        // coat on the same body in a continuous pose?" — and every field is
        // there because a NO answer to it has a different cause that has to be
        // nameable (GroomHistoryResetCause). A single "dirty" bool could not
        // distinguish an LOD switch from a teleport, and the whole point of
        // attributing a reset is that a coat that ghosts is diagnosable.
        struct GroomBindingRuntimeState
        {
            // Scratch, reused across frames so a bound groom does not allocate
            // per frame. SelectedCurves is the strand budget's selection;
            // Transforms is one entry per curve of the groom.
            TArray<u32> m_SelectedCurves;
            TArray<GroomRootTransform> m_Transforms;

            // The DRAWN selection -- before the simulation's guides are merged
            // in -- remembered with what it was chosen from (#1533 E1).
            // SelectGroomStrandCurves walks every curve through the coat
            // authoring, ~20 ms a frame on the showcase dog's 300k strands, and
            // its answer changes only with the build settings (the budget and
            // the coat digest) or the curves it chooses among. The asset
            // POINTER alone would be the recycling trap m_TargetGeneration
            // describes, so the handle and the curve count ride with it.
            TArray<u32> m_DrawnSelection;
            GroomStrandBuildSettings m_DrawnSelectionSettings{};
            const GroomAsset* m_DrawnSelectionGroom = nullptr;
            const void* m_DrawnSelectionLevel = nullptr;
            AssetHandle m_DrawnSelectionHandle = 0;
            u32 m_DrawnSelectionCurveCount = 0;
            bool m_DrawnSelectionValid = false;

            // ── History identity ───────────────────────────────

            AssetHandle m_Binding = 0; ///< binding asset last deformed with
            AssetHandle m_Groom = 0;   ///< groom asset last deformed
            UUID m_Target = 0;         ///< body entity last deformed against

            /// The target's REST VERTEX BUFFER identity, not its MeshSource
            /// pointer: a conventional LOD switch hands the entity a different
            /// MeshSource and a freed one can be replaced at the same address
            /// (the recycling trap DeformedSurfaceKey and
            /// MorphTargetComponent::BaseCacheKey both key around). A
            /// MeshSource generation counter cannot be recycled.
            u64 m_TargetGeneration = 0;
            u32 m_TargetVertexCount = 0;
            u32 m_TargetIndexCount = 0;

            /// The skeleton's deformation revision pair as of the last frame
            /// this groom was deformed. Compared rather than the palette bytes,
            /// because the pair is exactly the shared output's own statement of
            /// continuity (#1228) and re-deriving it here would be a second
            /// spelling that could disagree with it.
            u32 m_DeformationRevision = 0;
            u32 m_PrevDeformationRevision = 0;

            /// Fold of everything OTHER than the palette that moves the target's
            /// vertices — today the morph weights, applied on the CPU straight
            /// into the vertex array. A hash for the reason
            /// GPUSceneAnimatedSurface::m_MorphStateHash is one: every consumer
            /// asks the same question of it.
            u64 m_MorphStateHash = 0;

            /// World-space position of the target last frame, for the teleport
            /// test. The TARGET's, not the groom's: the coat is carried by the
            /// body, so a body that cuts across the level invalidates the coat's
            /// history whether or not the groom entity itself moved.
            glm::vec3 m_TargetWorldPosition{ 0.0f };

            /// The target-to-groom matrix the PREVIOUS frame deformed with, fed
            /// back as GroomDeformationInputs::PrevSurfaceToGroom so a previous
            /// position is skinned and mapped in the same frame throughout.
            /// Only meaningful while m_HasHistory holds; the reset path sets it
            /// to this frame's matrix, which is what makes the first frame after
            /// a teleport emit zero motion rather than the teleport itself.
            glm::mat4 m_PrevSurfaceToGroom{ 1.0f };

            /// What the coat's FIRST deformation of a frame decided and read,
            /// kept for every later one of the same frame (ADR 0026): the
            /// function runs once per view, and by the time a second view
            /// re-enters it the members above already describe THIS frame.
            /// m_HistoryFrame is the Scene::m_GroomFrameSerial they belong to.
            u64 m_HistoryFrame = ~0ull;
            GroomHistoryResetCause m_FrameCause = GroomHistoryResetCause::None;
            glm::mat4 m_FramePrevSurfaceToGroom{ 1.0f };

            /// The binding's centre at bind time and the same roots on the
            /// body's surface (BoundGroomPlacementOffset), cached on the binding
            /// handle and the surface generation they were averaged from: a
            /// pass over every root is not a per-frame cost.
            AssetHandle m_AnchorBinding = 0;
            u64 m_AnchorGeneration = 0;
            glm::vec3 m_AnchorRest{ 0.0f };
            glm::vec3 m_AnchorSurface{ 0.0f };
            bool m_AnchorValid = false;

            // ── The compatibility verdict, cached ───────────────────────
            //
            // Signing a target means an FNV pass over every index AND every
            // vertex position, byte at a time; signing a groom means one over
            // every curve root; and CheckCompatibility then scans every record.
            // Run per groom per camera per frame on the tick thread, that is
            // millions of serial steps for an answer that changes only when one
            // of the identities below does.
            //
            // So the verdict is cached and re-derived only when the CHEAP keys
            // move — the asset handles, the mesh generation, the counts. Those
            // are exactly the things the signatures are derived FROM, so a
            // change that could alter the verdict cannot slip past them: a
            // re-cooked groom is a new handle or a new curve count, a rebuilt
            // mesh bumps its generation, an LOD switch changes the counts.
            //
            // What this deliberately does not do is re-hash to confirm. A hash
            // that agrees with itself every frame is not a check, it is a cost.
            GroomBindingRejectReason m_CachedVerdict = GroomBindingRejectReason::None;
            bool m_HasCachedVerdict = false;

            bool m_HasHistory = false;
            /// Why the CURRENT frame has no usable history. Meaningful only
            /// while m_HasHistory is false — a coat that has recovered its
            /// history has no live discontinuity to name, and reporting the last
            /// one would make a debug view name a reset that is over.
            GroomHistoryResetCause m_ResetCause = GroomHistoryResetCause::FirstUse;

            /// The refusal already written to the log for this entity, so the
            /// warning fires on a CHANGE of reason rather than once per frame.
            /// A binding refusal is permanent until someone rebuilds something,
            /// so without this one misconfigured groom writes sixty lines a
            /// second and the log stops being readable at all — the same
            /// rate-limit GroomRenderPass keeps for its composition fallback.
            GroomBindingRejectReason m_LastReportedReject = GroomBindingRejectReason::None;
        };
        std::unordered_map<UUID, GroomBindingRuntimeState> m_GroomBindingRuntime;
        struct GroomStreamingGuideMetadata
        {
            Ref<GroomAsset> Source;
            u32 Slots = 0;
            u32 Points = 0;
        };
        std::unordered_map<AssetHandle, GroomStreamingGuideMetadata> m_GroomStreamingGuides;
        // Per groom entity, last frame's GroomStreamingResidencyToken: what the
        // temporal-history reset compares, not the geometry's StreamingKey.
        std::unordered_map<UUID, u64> m_GroomStreamingEffectiveKeys;
        /// The root evaluation's skinned surface (#1533 review), shared by every
        /// bound groom this scene evaluates, one at a time: it keeps the largest
        /// body's capacity across frames, is counted in the evaluation-scratch
        /// ledger (GroomEvaluationScratch.h), and is given back when the last
        /// bound groom's state goes, and with the scene.
        GroomSurfaceSkinScratch m_GroomSkinScratch;

        // == Groom guide simulation runtime (issue #1250) ==
        //
        // Per-entity working state for a SIMULATED coat: the particles, the
        // fixed-step accumulator, the fitted body proxy and the two frames of
        // guide displacement the rendered coat interpolates from.
        //
        // KEYED BY UUID and held HERE rather than on GroomSimulationComponent,
        // the same split m_GroomBindingRuntime and m_ClothRuntime make and for
        // the same reason: this is per-frame working data, and keeping it out of
        // the component is what lets the component stay trivially copyable,
        // hole-free and automatically scene-serialized.
        //
        // SEPARATE FROM GroomBindingRuntimeState rather than folded into it,
        // because the two have different lifetimes and different reset rules. A
        // coat can be bound and not simulated (every #1249 scene is), and a
        // binding refusal is not automatically a simulation reset -- the coat
        // keeps its particles while a body finishes loading, and re-seeds only
        // when the shape it is simulated AGAINST has actually changed.
        struct GroomSimulationRuntimeState
        {
            GroomGuideSimulationState m_Solver;

            /// The influence table's guide SLOTS this entity's budget selected,
            /// in ascending slot order, and the inverse map the strand build
            /// reads. Kept as a pair rather than re-derived per frame because
            /// the strand build indexes the inverse one per strand per point.
            TArray<u32> m_SlotOfGuide; ///< guide index -> table slot
            TArray<u32> m_GuideOfSlot; ///< table slot -> guide index, or GroomNoGuide

            /// The groomed rest shape of every simulated guide point, WORLD
            /// space. Scratch, refilled every frame; held so a bound groom does
            /// not allocate per frame.
            TArray<glm::vec3> m_Targets;

            /// This frame's and last frame's OBJECT-space offset from that rest
            /// shape. The pair is what makes a simulated coat's motion vectors
            /// real: the previous position of a moving strand is not recoverable
            /// from any matrix, exactly as #1249 found for the binding.
            TArray<glm::vec3> m_Displacements;
            TArray<glm::vec3> m_PrevDisplacements;
            /// The Scene::m_GroomFrameSerial the pair was last rotated in: once
            /// per frame, on the coat's first step of it (SimulateGroomGuides).
            u64 m_RotatedFrame = ~0ull;

            /// EVERY SLOT'S stand-ins (issue #1509): for each slot the budget
            /// left out, the nearest simulated guides of its group
            /// (BuildGroomGuideStandIns), whose blend it is drawn with. Without
            /// them a strand whose guides were all left out drew at its groomed
            /// rest shape, a third of the coat at a quarter of the guides.
            /// Rebuilt on a budget change and published as it is, beside the
            /// simulated guides (#1589): the GPU expands them where it draws the
            /// coat, so only the simulated points cross the bus. Null when every
            /// slot is simulated.
            Ref<GroomGuideStandInSet> m_StandIns;
            /// What the last frame published -- its stand-ins and its guides'
            /// offsets; its displacements are m_PrevDisplacements once rotated --
            /// which a budget step seeds the new guide set from, so the coat
            /// keeps its drape across the step instead of dropping back to rest.
            Ref<GroomGuideStandInSet> m_PublishedStandIns;
            TArray<u32> m_PublishedOffsets;
            bool m_PublishedEverySlot = false;
            TArray<u32> m_SeedOffsets;             ///< scratch for a budget step's expanded seed
            TArray<glm::vec3> m_SeedDisplacements; ///< scratch for a budget step's expanded seed
            TArray<glm::vec3> m_Seeds;             ///< scratch for a budget step's seed

            /// The fitted body proxy, in the body's REST object space, and this
            /// frame's resolution of it into world space.
            TArray<GroomColliderBinding> m_ColliderBindings;
            TArray<GroomCollider> m_Colliders;
            GroomColliderBuildStats m_ColliderStats;

            /// The identity the fitted proxy was built against. The proxy is a
            /// pure function of the surface, so it is re-fitted exactly when one
            /// of these moves -- the same keys, and the same argument, as
            /// GroomBindingRuntimeState::m_CachedVerdict.
            UUID m_ProxyTarget = 0;
            u64 m_ProxyGeneration = 0;
            u32 m_ProxyVertexCount = 0;
            u32 m_ProxyBoneCount = 0;
            bool m_HasProxy = false;

            /// The groom the guide budget was selected for, and the budget it
            /// was selected with. A budget change re-selects; nothing else does,
            /// because re-selecting hands the solver a different particle set
            /// and re-seeds it.
            AssetHandle m_BudgetGroom = 0;
            u32 m_BudgetByRole[GroomCoatRoleCount]{};

            /// The last m_ResetKey this entity was seen with. A CHANGE is the
            /// reset; comparing rather than clearing is what makes the control
            /// work identically from the inspector, a script, a save game and an
            /// MCP write -- see GroomSimulationComponent::m_ResetKey.
            u32 m_ResetKey = 0;
            bool m_HasResetKey = false;

            /// The GROOM entity's world position last frame, for the teleport
            /// test. The groom's and not the body's, because this solver runs in
            /// WORLD space: it is the coat's own motion through the level that
            /// the particles have inertia against.
            glm::vec3 m_WorldPosition{ 0.0f };

            /// False when this frame's previous displacements are not
            /// comparable. Distinct from the binding's history: a coat whose
            /// binding is fine can still have had its particles re-seeded.
            bool m_HasHistory = false;
            GroomHistoryResetCause m_ResetCause = GroomHistoryResetCause::FirstUse;
        };
        std::unordered_map<UUID, GroomSimulationRuntimeState> m_GroomSimulationRuntime;

        // The fitted pick volumes per PickVolumesComponent entity (issue #1559),
        // keyed by the same identity a re-import or LOD switch changes.
        struct PickVolumeRuntimeState
        {
            TArray<GroomColliderBinding> m_Bindings;
            // Per binding: the surface triangles its bone dominates, tested once
            // the ray enters that bone's capsule.
            TArray<TArray<u32>> m_Triangles;
            const MeshSource* m_Surface = nullptr;
            u32 m_VertexCount = 0;
            u32 m_BoneCount = 0;
            u64 m_MorphWriteRevision = 0;
            std::string m_RegionsText;
            std::unordered_map<std::string, std::string> m_BoneToRegion;
            bool m_Fitted = false;
        };
        std::unordered_map<UUID, PickVolumeRuntimeState> m_PickVolumeRuntime;

        // Representation-LOD hysteresis state, per entity (issue #1252).
        //
        // HERE RATHER THAN IN GroomRenderPass, and that is not a filing choice.
        // A pass runs once per CAMERA — a split-screen scene, a second
        // viewport and a reflection probe all re-enter it — while a hysteresis
        // must advance once per FRAME. Advanced in the pass, a two-viewport
        // scene would burn its hold twice as fast and a coat straddling a
        // threshold would hand over in half the frames it was authored to.
        // Exactly the reason the guide simulation's clock is consumed in
        // PublishGroomStrandRequests, and the same fix.
        //
        // Keyed by UUID and swept against the entities seen this frame, for
        // m_GroomRegionMaps' reason: an entity destroyed mid-session would
        // otherwise leave its counters resident for the Scene's lifetime.
        std::unordered_map<UUID, GroomLodState> m_GroomLodRuntime;
        // The dithered cross-fade's window per groom entity (#1612), beside the
        // LOD state it follows and swept with it, for the same reasons.
        std::unordered_map<UUID, GroomCrossFadeState> m_GroomCrossFadeRuntime;
        // What the frame's first publish decided per groom entity (#1612): the
        // LOD decision before the population budget, and the cross-fade. A
        // later publish in the same frame -- a second viewport, a probe face --
        // draws the coat as the frame decided it, the way it sees the frame's
        // simulated pose, instead of deciding again from state the frame has
        // already advanced. See m_GroomLodFrameArmed.
        struct GroomLodFrameDecision
        {
            GroomLodDecision Lod;
            GroomCrossFadeDecision CrossFade;
        };
        std::unordered_map<UUID, GroomLodFrameDecision> m_GroomLodFrameDecisions;

        // ── Multi-animal scheduling budgets (issue #1258) ────────────────
        //
        // HERE RATHER THAN IN A PASS, and for GroomLodState's reason: a pass
        // runs once per CAMERA while a hysteresis and a starvation counter must
        // advance once per FRAME. Advanced in a pass, a split-screen scene
        // would burn its hold twice as fast and starve at double rate against a
        // budget that did not.
        //
        // Keyed by UUID and swept against the animals seen this frame, so an
        // entity destroyed mid-session does not leave its counters resident for
        // the Scene's lifetime.
        std::unordered_map<UUID, AnimalScheduleState> m_AnimalScheduleRuntime;

        /// This frame's decisions, gathered once and spent in three places: the
        /// animation tick rate in UpdateAnimation, the groom budgets in
        /// PublishGroomStrandRequests, and the shadow bias the pass applies.
        ///
        /// ONE EVALUATION, THREE CONSUMERS — the rule #1252 states for
        /// AdvanceGroomLod and for the same reason: deciding it in each place
        /// would mean three evaluations of a hysteretic function and three sets
        /// of counters that drift apart by construction.
        std::unordered_map<UUID, AnimalSchedule> m_AnimalSchedules;

        /// The schedule a BODY is posed by when its budget sits on a coat bound
        /// to it (#1259), keyed by the body's UUID. A bound coat is its own
        /// entity, parented to the body it rides (a-bound-coat-rides-its-body.md),
        /// so the budgeted entity carries the groom and the skeleton is one
        /// binding away. Without this the deformation axis priced no bones and
        /// gated no pose: a herd of bound coats silently lost a whole axis.
        /// Only for a body that has no AnimalBudgetComponent of its own; with
        /// two budgeted coats on one body, the finer deformation step wins.
        std::unordered_map<UUID, AnimalSchedule> m_AnimalBodySchedules;

        AnimalSchedulerStats m_AnimalSchedulerStats;

        /// The clock the deformation stagger is phased on, advanced once per
        /// ANIMATION PASS — immediately above each of the two loops whose body
        /// evaluates the gate, and nowhere else.
        ///
        /// THE STAGGER IS THE WHOLE POINT, and it is what makes the frame-time
        /// TAIL fall rather than only the mean. Forty animals at a quarter rate
        /// all ticking on the same frame is the same peak cost as forty at full
        /// rate, once every four frames; spread across the period it is a
        /// quarter of the peak. A scheduler without the phase improves every
        /// average and leaves the stutter exactly where it was.
        ///
        /// IT COUNTS ANIMATION PASSES, NOT FRAMES, and the distinction has
        /// already produced two freezes. A per-frame counter is wrong because
        /// UpdateAnimation runs from SimulateRuntimeStep, which the fixed-step
        /// accumulator calls zero or more times per rendered frame — at 120 Hz
        /// against a 60 Hz step the sim ticks land only on even frames and a
        /// period-2 animal with an odd phase is never posed. And advancing it
        /// in UpdateAnimation alone is wrong because OnUpdateEditor runs its own
        /// preview loop, which froze the clock outright in edit mode.
        ///
        /// Its absolute value is never read — only `(tick + phase) % period` —
        /// so a wrap is harmless.
        u64 m_AnimalPoseTick = 0;

        /// Gather every animal, share the frame out between them, and publish
        /// the result into m_AnimalSchedules. Called once per frame from the
        /// frame boundary, beside SelectAnimatedSurfaceLOD and for its reason:
        /// it must run BEFORE the tick that poses the bodies and before the
        /// submission that draws their coats.
        void ScheduleAnimalPopulationForFrame(Timestep ts);

        /// The rolling frame-time window (#1258, criterion 4).
        ///
        /// HERE RATHER THAN ON Application, because it has to be readable from
        /// a headless test and from OloServer, neither of which has one — and
        /// because what this feature needs to compare is two runs of the SAME
        /// scene with the budget on and off, which is a scene-scoped question.
        /// Ten seconds at 60 Hz: the shortest window in which a 99th percentile
        /// means anything (see FrameTimeTail.h).
        FrameTimeTail m_FrameTimeTail{ FrameTimeTail::kDefaultCapacity };

        /// This frame's schedule for `id`, or null when the animal is not
        /// budgeted. Null is not an error: it is the answer for every entity
        /// without an AnimalBudgetComponent, which is every entity in every
        /// scene authored before #1258.
        [[nodiscard]] const AnimalSchedule* FindAnimalSchedule(UUID id) const;

        /// Whether this animal's skeleton should be posed on this frame.
        ///
        /// True for every unbudgeted entity, so the pre-#1258 behaviour is
        /// exactly "no AnimalBudgetComponent". For a budgeted one the period is
        /// 2^step and the phase is derived from the UUID, which is what spreads
        /// the population's expensive frames instead of aligning them.
        ///
        /// `outScaledSeconds` receives the time the pose must advance by when
        /// the answer is true: the WHOLE period's worth, not one frame's, so
        /// the clip time never drifts behind the world and an animal at a
        /// quarter rate is not also running at a quarter speed.
        [[nodiscard]] bool ShouldPoseAnimalThisFrame(UUID id, f32 frameSeconds, f32& outScaledSeconds) const;

        // The guide-to-strand influence table, keyed by GROOM ASSET HANDLE and
        // invalidated by the asset's identity, exactly as m_GroomRegionMaps is
        // keyed and invalidated -- and for the same reason: a hot-reload or a
        // re-cook hands the asset manager a NEW GroomAsset under the same
        // handle, so a handle-only key would serve a table describing the
        // previous groom's guides forever.
        //
        // The table is a pure function of the asset and costs one pass over the
        // curves, so it is built once and shared by every entity wearing that
        // groom. See GroomGuideInfluence.h for why it is derived at runtime
        // rather than cooked.
        struct GroomGuideInfluenceCacheEntry
        {
            Ref<GroomAsset> m_Source;
            Ref<GroomGuideInfluenceTable> m_Table;
        };
        std::unordered_map<AssetHandle, GroomGuideInfluenceCacheEntry> m_GroomGuideInfluence;

        /// The influence table for `groom`, built on first use and cached.
        /// Never null.
        [[nodiscard]] Ref<GroomGuideInfluenceTable> ResolveGroomGuideInfluence(AssetHandle handle,
                                                                               const Ref<GroomAsset>& groom);

        /// Choose which of the asset's guides this entity will simulate, and
        /// APPEND their curve indices to `selectedCurves`.
        ///
        /// The append is the load-bearing part. A guide the strand budget did
        /// not select has no deformed root transform, so simulating it would
        /// solve against the BIND POSE while the body moves -- a coat that
        /// lags its own animal by a whole animation. Widening the deformer's
        /// selection is what makes the guides and the strands agree about which
        /// pose they are in.
        ///
        /// Returns false when this entity is not simulated at all, in which case
        /// `selectedCurves` is untouched and the frame costs exactly what it did
        /// before this issue.
        [[nodiscard]] bool SelectGroomSimulationGuides(Entity groomEntity, const GroomAsset& groom,
                                                       const GroomCoatContext& coat,
                                                       const GroomStrandRequest& request,
                                                       TArray<u32>& selectedCurves);

        /// Step this entity's guide simulation and fill in `request`'s
        /// simulation half. Called from DeformGroomAgainstSurface, AFTER the
        /// root transforms exist and BEFORE they are swapped into the request,
        /// because the guides' targets are derived from them.
        ///
        /// Leaves the request UN-SIMULATED on every refusal, which draws the
        /// groomed rest coat -- visibly still, and therefore diagnosable, rather
        /// than a coat moving with somebody else's particles.
        void SimulateGroomGuides(Entity groomEntity, const GroomAsset& groom, const GroomBindingAsset& binding,
                                 const GroomCoatContext& coat, const GroomSurfaceView& surface,
                                 const GroomSkinningView& skinning, const glm::mat4& surfaceToGroom,
                                 UUID targetId, u64 targetGeneration,
                                 std::span<const GroomRootTransform> transforms, GroomHistoryResetCause bindingCause,
                                 GroomStrandRequest& request);

        /// Drop every simulated groom's particles, attributing the cause. The
        /// simulation twin of ResetGroomBindingHistory, called from the same
        /// places for the same reason.
        void ResetGroomSimulation(GroomHistoryResetCause cause);

        /// Seconds the guide simulation should advance by this frame.
        ///
        /// ZERO IN EDIT MODE and zero while paused, both deliberately. A scene
        /// must not change just from being open -- the rule
        /// TimeOfDayComponent::m_AdvanceInEditMode states for the clock -- and a
        /// paused frame must hold the pose it paused on, which is the
        /// pause/resume half of the issue's criterion 1.
        f32 m_GroomSimulationDeltaSeconds = 0.0f;

        /// Counts the frame entry points (BeginGroomFrame). A coat's per-entity
        /// history -- the binding's previous matrix and continuity verdict, the
        /// simulation's displacement pair -- advances on the coat's FIRST
        /// publish under a given value and is reused by every later one: the
        /// publish runs once per view, the history once per frame (ADR 0026).
        u64 m_GroomFrameSerial = 0;

        /// Whether this frame's first groom publish is still to come.
        ///
        /// The representation LOD's hysteresis and the cross-fade window
        /// (#1252, #1612) advance ONCE PER FRAME, re-armed with the clock above
        /// by BeginGroomFrame at every frame entry point. A second publish in
        /// one frame -- a second viewport, a probe bake's six faces -- reuses
        /// the frame's decisions (m_GroomLodFrameDecisions): it never shortens
        /// a hold or a fade, never re-opens a window, and a probe camera's
        /// distance never moves the coat's tier in the main view. It does not
        /// compare or sweep the per-entity state either.
        bool m_GroomLodFrameArmed = true;

        // ── Coat authoring: the CPU copy of a root-UV map (issue #1251) ──
        //
        // A regional or colour map is a Texture2D asset, and the strand build
        // samples it PER STRAND on the CPU — see GroomRegionMap for why that is
        // the right side of the bus for a value that decides whether a strand
        // exists at all. Getting the pixels back out of a Texture2D is a GPU
        // readback, so it is done ONCE per map and cached here.
        //
        // KEYED BY HANDLE, INVALIDATED BY THE TEXTURE OBJECT'S IDENTITY. A
        // hot-reload hands the asset manager a NEW Texture2D under the same
        // handle, so a handle-only key would serve the old pixels forever and an
        // artist repainting a density map would see nothing change. Holding the
        // source Ref and comparing it is what catches that.
        struct GroomRegionMapCacheEntry
        {
            Ref<Texture2D> m_Source;
            Ref<GroomRegionMap> m_Map;
            /// True once a readback has been ATTEMPTED and failed, so a process
            /// with no usable graphics device (OloServer, a headless test) logs
            /// once rather than every frame.
            bool m_Failed = false;
        };
        std::unordered_map<AssetHandle, GroomRegionMapCacheEntry> m_GroomRegionMaps;

        /// The CPU copy of a texture asset's pixels, or null. Null is not an
        /// error: it is the answer for handle 0, for an asset that will not
        /// resolve, and for a process with no graphics device — and the coat
        /// reads a null map as "no modulation", which is the coat the groom
        /// asset already describes.
        [[nodiscard]] Ref<GroomRegionMap> ResolveGroomRegionMap(AssetHandle handle);

        /// Publish this frame's grooms for the production strand pass, deforming
        /// the bound ones against their body surfaces first (issues #1246,
        /// #1249). Called once per frame from ProcessScene3DSharedLogic.
        void PublishGroomStrandRequests();
        /// The frame boundary for the grooms: zero the simulation clock and arm
        /// the once-per-frame LOD advance. Called by every frame entry point.
        void BeginGroomFrame() noexcept
        {
            m_GroomSimulationDeltaSeconds = 0.0f;
            m_GroomLodFrameArmed = true;
            ++m_GroomFrameSerial;
        }

        /// Fill in `request`'s binding half: resolve the body, check the binding
        /// against it, decide whether the previous frame is comparable, and
        /// evaluate the root transforms for the strands the budget will draw.
        ///
        /// Leaves the request UNBOUND and records a reason on every refusal.
        /// There is deliberately no path here that rebinds, re-snaps or falls
        /// back to a nearest point: a coat that is quietly attached to the wrong
        /// part of the body is the failure this whole feature exists to prevent
        /// (GroomBinding.h says so at more length).
        ///
        /// `crossFadePartner` (#1612) is the Outgoing copy of a fading coat's
        /// request, or null. It is the same coat on the other tier, so nothing
        /// per ENTITY runs twice: it takes the primary's binding verdict, root
        /// inputs, history and simulation, and only what depends on its own
        /// tier -- its streaming resolve and, on the CPU root path, its drawn
        /// curves' roots, evaluated in the same pass as the primary's -- is
        /// its own.
        void DeformGroomAgainstSurface(Entity groomEntity, const GroomAsset& groom, GroomStrandRequest& request,
                                       GroomStrandRequest* crossFadePartner = nullptr);
        // Where a BOUND groom's coat is drawn, as a translation of the groom's
        // rest bounds in its own object space (#1259). False for an unbound
        // groom, or one whose binding cannot address the body: those draw at
        // rest, where the asset's bounds already are.
        [[nodiscard]] bool BoundGroomPlacementOffset(Entity groomEntity, const GroomAsset& groom, glm::vec3& outOffset);
        /// Where a coat is drawn, against its groom's origin, in groom space:
        /// BoundGroomPlacementOffset for a bound coat, zero otherwise (#1615).
        [[nodiscard]] glm::vec3 GroomWetnessPlacement(Entity groomEntity, AssetHandle groom);

        /// Drop every bound groom's previous-frame data, attributing the cause.
        /// For wholesale discontinuities: scene load, play-mode transitions —
        /// the groom twin of SkeletalDeformationSystem::ResetHistory, and called
        /// from the same places for the same reason.
        void ResetGroomBindingHistory(GroomHistoryResetCause cause);

        // ── Cloth skeleton attachment (issue #460 cape slice) ──────────────────
        // Declared here (not up by PostPhysicsSync) because they reference the
        // ClothRuntimeState defined just above. SetupClothAttachment resolves
        // ClothComponent::m_AttachmentEntity / m_AttachmentBone into a ClothRuntimeState
        // (bone index + the pinned-vertex weld offsets), once, at physics start.
        // DriveClothAttachments runs each tick BEFORE the physics step (next to
        // ClothWindSystem::OnUpdate): for every attached cloth it looks up the bone's
        // current world transform and drives the pinned particles' velocities toward
        // their welded targets so the cloth follows the animation. `dt` is the frame
        // delta the physics step will advance. ResolveClothAttachmentTransform composes
        // the bone's world matrix (entity world transform × skeleton global bone
        // transform); returns false if the attachment entity has vanished.
        void SetupClothAttachment(Entity clothEntity, const ClothComponent& cloth, ClothRuntimeState& state);
        void DriveClothAttachments(f32 dt);
        // Append every enabled GroomColliderComponent that reaches the coat whose
        // guide particles are `guidePoints` (world space) to `colliders`, nearest
        // first, up to GroomSimulationLimits::MaxExternalColliders (issue #1559).
        void AppendExternalGroomColliders(std::span<const glm::vec3> guidePoints, TArray<GroomCollider>& colliders) const;
        [[nodiscard]] bool ResolveClothAttachmentTransform(const ClothRuntimeState& state, glm::mat4& outBoneWorld) const;

        std::unique_ptr<SceneStreamer> m_SceneStreamer;
        std::unique_ptr<DialogueSystem> m_DialogueSystem;
        // Declared AFTER m_DialogueSystem so it is destroyed first: both hold
        // UUIDs into m_EntityMap and tear their UI entities down in reverse
        // declaration order (same constraint the m_DialogueSystem.reset() in
        // ~Scene documents).
        std::unique_ptr<SubtitleSystem> m_SubtitleSystem;
        DialogueVariables m_DialogueVariables;
        std::unique_ptr<VisualScript::VisualScriptSystem> m_VisualScriptSystem;

        // Navigation
        Ref<NavMesh> m_NavMesh;
        std::unique_ptr<NavMeshQuery> m_NavMeshQuery;
        std::unique_ptr<CrowdManager> m_CrowdManager;

        // Spatial acceleration (runtime-only; rebuilt each OnUpdateRuntime tick,
        // never serialized/copied). See GetSpatialIndex / UpdateSpatialIndex.
        SceneSpatialIndex m_SpatialIndex;

        // Flocking scratch (issue #731) — runtime-only, rebuilt at the top of
        // every BoidSteering tick and never serialized/copied. Persistent only
        // so the per-tick snapshot + hash rebuild don't allocate. Held behind a
        // pointer so this header doesn't drag the flocking + spatial-hash
        // headers into every TU that includes Scene.h (same reason as
        // m_JoltScene / m_CrowdManager above); ~Scene() is out-of-line in
        // Scene.cpp where the type is complete.
        std::unique_ptr<FlockingWorkspace> m_FlockingWorkspace;

        // Support graph for progressive collapse (issue #786). See GetStructuralGraph.
        std::unique_ptr<StructuralGraph> m_StructuralGraph;

        // Scratch buffers for PropagateWorldTransforms (issue #499) — persistent
        // across ticks and .clear()ed at the top of each call instead of being
        // reconstructed/reserved from scratch, so the flat BFS sweep doesn't
        // pay a fresh heap allocation for every tick.
        TArray<entt::entity> m_TransformOrder;
        std::unordered_set<entt::entity> m_TransformVisited;
        TArray<entt::entity> m_TransformQueue;

        // ── Bone attachment (issue #1533) ────────────────────────────────────
        // The parent PropagateWorldTransforms composes an entity against: a
        // missing, dangling or transform-less RelationshipComponent parent is
        // entt::null ("no parent"), never a stale reference. One definition, so
        // the full sweep and the targeted recompose below cannot disagree.
        [[nodiscard]] entt::entity ResolveTransformParent(entt::entity entity) const;
        // True for a root with no negative scale axis: its authored values are
        // its world pose. Every other entity, a mirrored root included, takes
        // the world split and writes back through it (issue #1831), with the
        // identity as a root's parent frame.
        [[nodiscard]] bool KeepsAuthoredWorldPose(entt::entity entity) const;
        [[nodiscard]] glm::mat4 ComputeParentWorldTransform(entt::entity entity, const JoltScene* physics = nullptr) const;
        [[nodiscard]] glm::mat4 ComputePhysicsAncestorTransform(entt::entity entity, const glm::mat4& parentWorld, const JoltScene& physics) const;
        [[nodiscard]] glm::mat4 GetAttachmentBasis(entt::entity entity, entt::entity parent) const;
        [[nodiscard]] std::pair<glm::vec3, f32> GetReflectionProbePlacement(entt::entity entity) const;
        void CreatePhysics2DBody(Entity entity);
        struct Pending2DShapes
        {
            bool Box = false;
            bool Circle = false;
        };
        std::unordered_map<entt::entity, Pending2DShapes> m_Pending2DShapes;
        void CreateValid2DShapes(Entity entity, const Physics2DPlacement& pose, Pending2DShapes& pending);
        void RetryPending2DShapes();
        // One entity's world matrix from its local transform and its already
        // composed parent, following its BoneAttachmentComponent when
        // `boneAttached` and it resolves (warning once per (entity, reason) when
        // it does not). Shared by the full sweep and RecomposeBoneAttachedSubtrees;
        // the caller answers `boneAttached` from the pool it already holds.
        [[nodiscard]] glm::mat4 ComposeWorldTransform(entt::entity entity, entt::entity parent, bool boneAttached);
        // The bone's model-space global transform the attachment on `entity`
        // composes against this frame, or null (after reporting why) when it
        // falls back to parent-relative composition.
        [[nodiscard]] const glm::mat4* ResolveAttachedBoneTransform(entt::entity entity, entt::entity parent);
        // Re-composes every bone-attached entity and its descendants against the
        // CURRENT pose. OnUpdateEditor runs its full PropagateWorldTransforms
        // before its animation-preview loop poses the skeletons, so without this
        // targeted pass an attached entity would render one pose behind its bone.
        void RecomposeBoneAttachedSubtrees();

        // Per attached entity: the bone index cached against the skeleton it was
        // resolved on (re-validated by name every use, so a swapped skeleton, a
        // renamed bone or a reused skeleton address all re-resolve), and the
        // fallback reasons already logged. Runtime-only; entries for entities that
        // lost their component are pruned by PropagateWorldTransforms.
        struct BoneAttachmentRuntimeState
        {
            const Skeleton* CachedSkeleton = nullptr;
            i32 CachedBoneIndex = -1;
            u32 WarnedReasons = 0; // bit per BoneAttachmentStatus already reported
        };
        std::unordered_map<entt::entity, BoneAttachmentRuntimeState> m_BoneAttachmentRuntime;
        // Scratch for RecomposeBoneAttachedSubtrees, persistent like the three above.
        TArray<entt::entity> m_BoneRecomposeQueue;

        // Audio Events
        std::unique_ptr<Audio::AudioCommandRegistry> m_AudioCommandRegistry;
        std::unique_ptr<Audio::AudioEventsManager> m_AudioEventsManager;
        Ref<AudioListener> m_CameraListener;     // the primary camera's, when no entity is the listener
        std::optional<glm::vec3> m_ListenerCone; // inner angle, outer angle, outer gain: what the audio engine has

        // Gameplay event dispatcher (runtime-only; never serialized/copied)
        std::unique_ptr<GameplayEventBus> m_GameplayEventBus;

        // Runtime UI navigation state (runtime-only; never serialized/copied)
        std::unique_ptr<UIDataLayer> m_UIData;
        std::unique_ptr<UINavigation> m_UINavigation;

        // Entity UUID -> entt::entity lookup map
        // Using TMap for O(1) lookup with better cache locality
        TMap<UUID, entt::entity> m_EntityMap;

        // Entity name -> entt::entity fast lookup cache
        // Uses multimap to handle duplicate entity names correctly.
        // Maintained by CreateEntityWithUUID, DestroyEntity, and UpdateEntityName.
        std::unordered_multimap<std::string, entt::entity> m_EntityNameMap;

        // ── Deferred script spawn/destroy queue (issue #643) ─────────────────
        // See the ScriptCreateEntity / FlushPendingEntityCommands block in the
        // public section for the contract.
        using PendingEntityCommand = ScenePendingEntityCommand;

        // Screen a caller-supplied entity UUID against the live entity map,
        // returning either it or a freshly generated replacement. Mandatory
        // before CreateEntityWithUUID: that function Add()s unconditionally,
        // which OVERWRITES an existing mapping and strands the previous
        // occupant. Asserts in Debug (a collision means a real id-source bug);
        // regenerates and warns in Release. `context` names the caller in the
        // log.
        [[nodiscard("The screened UUID is the one you must create with")]] UUID
        ResolveUUIDCollision(UUID uuid, const char* context);

        // Apply one queued command. Game-thread only, and only ever called from
        // inside FlushPendingEntityCommands' drain loop.
        void ApplyPendingEntityCommand(const PendingEntityCommand& cmd);
        void ApplyPendingBuildBox(const PendingEntityCommand& cmd);
        // Fire C# OnCreate / Lua OnCreate for a freshly spawned entity. The
        // OnRuntimeStart sweep only covers entities that existed when the
        // session started, so without this a script-spawned scripted entity
        // would receive OnUpdate having never received OnCreate.
        void FireSpawnScriptLifecycle(Entity entity);
        // Same, for a spawned prefab's whole subtree (children can carry
        // scripts too).
        void FireSpawnScriptLifecycleRecursive(Entity entity);

        // Guards the queue, both pending sets, and the drain flag below.
        // Uncontended today (scripts run on the game thread) but present so
        // marking the Scripts node Parallelizable can never silently corrupt
        // the queue.
        mutable std::mutex m_EntityCommandMutex;
        TArray<PendingEntityCommand> m_PendingEntityCommands;
        std::unordered_set<UUID> m_PendingSpawnIDs;
        std::unordered_set<UUID> m_PendingDestroyIDs;
        // Re-entrancy guard for FlushPendingEntityCommands: a spawned entity's
        // OnCreate can queue more commands, and those must be applied by the
        // outer drain's next round, never by a nested drain running inside the
        // outer one's batch. Read and written under m_EntityCommandMutex, so it
        // cannot disagree with the queue it guards.
        bool m_DrainingEntityCommands = false;
        // Bound on drain rounds per FLUSH INVOCATION, so a script that
        // unconditionally spawns from OnCreate cannot hang the tick. Leftovers
        // stay queued for the next flush. Note UpdateScripts flushes twice per
        // tick (before and after the script loops), so a runaway spawner gets
        // up to two round-budgets per tick — still bounded, still progressing,
        // never blocking the frame.
        static constexpr u32 kMaxEntityCommandDrainRounds = 8;

        FString m_Name = "Untitled";

        friend class Entity;
        friend class SceneSerializer;
        friend class SceneStreamer;
        friend class SceneHierarchyPanel;
        friend class LightProbeBaker;
        friend class ReflectionProbeBaker;
        friend class ProbeSceneCapture;
        friend class SaveGameSerializer;
    };
} // namespace OloEngine
