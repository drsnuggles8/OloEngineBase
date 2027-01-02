#pragma once

#include "OloEngine/Renderer/Shadow/ShadowCasterFootprint.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Containers/LinkedList.h"

#include "OloEngine/Renderer/AmbientOccluder.h"
#include "OloEngine/Renderer/Commands/CommandDispatch.h"

// Self-containment: the inline template at CreateRenderStreamDrawCall uses
// OLO_PROFILE_FUNCTION(), so this header owes the macro rather than borrowing
// it from whatever the includer happened to pull in first. Every existing
// includer already had it (the PCH, or a sibling header), which is why a
// missing include here compiled everywhere for so long — until a test TU
// included this header on its own and Linux/Clang named it.
#include "OloEngine/Debug/Instrumentor.h"
#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Renderer/Passes/CommandBufferRenderPass.h"
#include "OloEngine/Renderer/FluidRenderData.h"
#include "OloEngine/Renderer/RenderGraph.h"
#include "OloEngine/Renderer/Camera/PerspectiveCamera.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/SkinProfileTable.h"
#include "OloEngine/Renderer/Mesh.h"
#include "OloEngine/Renderer/MeshSubmission.h"
#include "OloEngine/Renderer/Frustum.h"
#include "OloEngine/Renderer/LOD.h"
#include "OloEngine/Renderer/BoundingVolume.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "OloEngine/Renderer/Shadow/ShadowMap.h"
#include "OloEngine/Groom/GroomStrandRequest.h"
#include "OloEngine/Core/Timestep.h"
#include "OloEngine/Renderer/ShaderResourceRegistry.h"
#include "OloEngine/Renderer/StorageBuffer.h"
#include "OloEngine/Renderer/Instancing/InstanceBuffer.h"
#include "OloEngine/Renderer/Instancing/GPUFrustumCuller.h"
#include "OloEngine/Renderer/HZBGenerator.h"
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/PathTracing/EmissiveTriangleTable.h"
#include "OloEngine/Renderer/PathTracing/MaterialTextureTable.h"
#include "OloEngine/Renderer/MaterialShaderHeapTable.h"
#include "OloEngine/Renderer/RayTracing/DeformedSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/GroomSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/VegetationSurfaceCache.h"
#include "OloEngine/Renderer/RayTracing/RayTracingProbe.h"
#include "OloEngine/Renderer/RayTracing/RayTracingDemand.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneDrawLink.h"
#include "OloEngine/Wind/WindSystem.h"
#include "OloEngine/Snow/SnowAccumulationSystem.h"
#include "OloEngine/Snow/SnowEjectaSystem.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"
#include "OloEngine/Renderer/Water/WaterDisturbanceSystem.h"
#include "OloEngine/Renderer/Water/WaterFoam.h"
#include "OloEngine/Renderer/Water/WaterWakeSystem.h"
#include "OloEngine/Renderer/FoliageLeafProfileTable.h"
#include "OloEngine/Renderer/LightCulling/TiledForwardPlus.h"
#include "OloEngine/Renderer/ReflectionProbeArray.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Renderer/RenderView.h"
#include "OloEngine/Renderer/RendererMemoryBudget.h"
#include "OloEngine/Renderer/TerrainFormBindings.h"
#include "OloEngine/Renderer/TerrainVTBindings.h"
#include "OloEngine/Renderer/Texture2DArray.h"
#include "OloEngine/Renderer/Texture3D.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscalePolicy.h"
#include "OloEngine/Renderer/Upscaling/TemporalUpscaler.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <span>
#include <vector>

// Forward declarations
namespace OloEngine
{
    class Texture2D;
    class TextureCubemap;
    class Shader;
    class VertexArray;
    class Framebuffer;
    class GPUDrivenOcclusionPass;
    class CrowdCull;
    class CrowdShadowCaster;
    class DeferredGPUOcclusionPass;
    class DDGIProbeUpdatePass;
    class RayTracedShadowPass;
    class GroomRenderPass;
    class RayTracedReflectionPass;
    class GpuPathTracerPass;
    class ReSTIRDIPass;
    class ReSTIRGIPass;
    class ReSTIRPTPass;
    struct DDGIVolumeDesc;
    struct DDGIMeshCaster;
    class RenderCommand;
    class UniformBuffer;
    class CommandBucket;
    class Scene;
    class Entity;
    class CommandAllocator;
    class EditorCamera;
    class AssetReloadedEvent;
    class CommandPacket;
    class FoliageRenderer;

    struct FoliageParentUpload
    {
        u32 Link;
        Ref<StorageBuffer> Buffer;
        bool NewPublication;
    };

    template<>
    struct TIsTriviallyRelocatable<FoliageParentUpload>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(FoliageParentUpload::Buffer)>;
    };

    class Window;
    class MaterialOverrideCache;
    struct FramebufferSpecification;
    struct PODMaterialData;
} // namespace OloEngine

namespace OloEngine
{
    // @brief High-level 3D rendering API with scene and material management
    //
    // Thread Safety:
    // - BeginScene() / EndScene() must be called from the main thread only
    // - SubmitMeshesParallel() is called from the main thread and runs the workers itself
    // - All other Draw* methods are NOT thread-safe unless noted
    class ShaderLibrary;

    namespace Tests
    {
        // Test seam: grants the declaration-key tests access to the private
        // RenderPipeline / Renderer3DData so they can verify that every
        // declaration input moves the key and no execution-only input does
        // (issue #1333). See RenderGraphFingerprintTest.cpp.
        struct RenderPipelineFingerprintAccess;
    } // namespace Tests

    class Renderer3D
    {
        friend struct ::OloEngine::Tests::RenderPipelineFingerprintAccess;

      public:
        using RenderCallback = std::function<void()>;

        enum class RenderStreamType : u8
        {
            Geometry = 0,
            ForwardOverlay,
            Foliage,
            Water,
            Decal,
            // GPU-driven two-phase occlusion cull for dense instanced statics
            // (#431). Routed to GPUDrivenOcclusionPass, which draws after
            // ScenePass in Forward / Forward+.
            GPUOcclusion,
            // See-through debug draws (DrawLine / DrawSphere, #1533): routed to
            // DebugOverlayPass, which runs after every scene-colour writer on
            // every path, so foliage, fur, water and particles drawn later in
            // the frame no longer paint over a gizmo that sits inside them.
            DebugOverlay,
        };

        struct Statistics
        {
            u32 TotalMeshes = 0;
            u32 CulledMeshes = 0;
            u32 DrawCalls = 0;
            u32 ShaderBinds = 0;
            u32 TextureBinds = 0;
            u32 TotalAnimatedMeshes = 0;
            u32 RenderedAnimatedMeshes = 0;
            u32 SkippedAnimatedMeshes = 0;
            u32 LODSwitches = 0;
            u32 TotalEmitters = 0;
            u32 CulledEmitters = 0;
            // Draws SubmitMeshesParallel built on the worker pool. Zero under
            // Levers::SerialMeshSubmission, which is how a comparison proves the
            // lever took the other branch.
            u32 ParallelSubmittedMeshes = 0;
            // Instanced batches that took the compute-cull route
            // (SubmitGPUCulledInstanced) and not the CPU loop. Which route a
            // batch takes depends on its size, the culling switches and the
            // culler existing, so a test that means to cover this route asks
            // here whether it did.
            u32 GPUCulledInstanceBatches = 0;
            // Submitted cull batches by how their links resolved, not draws:
            // a two-phase batch draws twice. CommandDispatch counts the draws.
            u32 LinkedCullBatches = 0;
            u32 FallbackCullBatches = 0;
            // Batches handed to the second cull with this frame's depth.
            // A retained pyramid alone does not prove a two-phase route.
            u32 OcclusionPhase2Batches = 0;
            // GPU Scene instance records this frame kept from the last one
            // instead of staging them (RetainGPUSceneStaticGroup).
            u32 RetainedSceneRecords = 0;
            TArray64<u32> ObjectsPerLODLevel;

            void Reset()
            {
                TotalMeshes = 0;
                CulledMeshes = 0;
                DrawCalls = 0;
                ShaderBinds = 0;
                TextureBinds = 0;
                TotalAnimatedMeshes = 0;
                RenderedAnimatedMeshes = 0;
                SkippedAnimatedMeshes = 0;
                LODSwitches = 0;
                TotalEmitters = 0;
                CulledEmitters = 0;
                ParallelSubmittedMeshes = 0;
                GPUCulledInstanceBatches = 0;
                LinkedCullBatches = 0;
                FallbackCullBatches = 0;
                OcclusionPhase2Batches = 0;
                RetainedSceneRecords = 0;
                ObjectsPerLODLevel.Reset();
            }
        };

        struct DecalVisibilityObservation
        {
            bool HasSample = false;
            bool Submitted = false;
            bool DrawIssued = false;
            bool ReceiverIntersectionKnown = false;
            bool ReceiverIntersectsProjection = false;
            bool FragmentResultKnown = false;
            bool FragmentsSurvived = false;
            // Kept from before the diagnostic stopped for idleness: describes
            // an earlier frame, not the current one.
            bool Retained = false;
        };

      public:
        // @param loadingWindow  Optional window used to draw the shader loading
        //                       progress bar. Pass nullptr for headless init
        //                       (tests, offline tools); async shader links are
        //                       flushed synchronously without UI.
        static void Init(Window* loadingWindow = nullptr);
        static void Shutdown();
        // True once the render graph is fully built (Scene pass exists) and the
        // renderer is ready to draw. May be false immediately after Init() when
        // Init ran against a 0x0 framebuffer — see HasInitialized() for the
        // "Init() has run at all" query that init/shutdown guards want.
        static bool IsInitialized();
        // True once Init() has run (and allocated its one-shot singletons),
        // regardless of whether the deferred render-graph build has completed.
        // Use this — not IsInitialized() — to guard against double-Init and to
        // decide whether Shutdown() must run; IsInitialized() is for "ready to
        // render" gates only.
        static bool HasInitialized();

        /// Re-publish the process-global `CommandDispatch` bindings that `Init`
        /// established: the shared camera / material / bone UBOs, the model
        /// instance buffer and the Forward+ pointer.
        ///
        /// `Init` publishes these exactly once, so anything that calls
        /// `CommandDispatch::Shutdown()` while this renderer is still live
        /// silently drops them and every later draw runs with no camera or
        /// material UBO bound — geometry stops appearing, with no GL error and
        /// no log line to point at. There was previously no way back from that
        /// short of a full renderer restart.
        ///
        /// Today's caller is the Vulkan device test in the single-process suite
        /// (issue #1074): its buffers are allocated against a device it then
        /// destroys, so it MUST shut the dispatcher down, and this is how the
        /// GL renderer that outlives it gets its bindings back. The same
        /// sequence is what device-lost recovery or a runtime RHI switch would
        /// need, which is why this lives here rather than in the test.
        ///
        /// No-op when `Init` has not run. Safe to call repeatedly.
        static void RepublishCommandDispatchBindings();

      private:
        /// Re-take ownership of the process-wide singletons `Init` brought up
        /// (the command dispatcher's shared buffers, the GPU pass-timer pool)
        /// when something has shut them down while this renderer stayed live.
        /// Called at the top of every `BeginScene`; cheap when nothing moved.
        static void ReclaimSharedRenderState();

        /// Put every buffer `Init` created on a fixed binding point back on that
        /// point, except the four CommandDispatch binds per draw (its cache is
        /// reset every frame). A UniformBuffer binds itself only in its
        /// constructor, so anything that empties the slot later (deleting
        /// whatever buffer is bound there, a transient on the same binding
        /// number, a test) left every later frame reading zeroes, which for a
        /// feature block means "off" — found one block at a time: fog (#446),
        /// motion blur, then snow and the DRS bounds (#1511). Called by
        /// `RenderPipeline::UploadExecutionState`, just before the graph runs.
        /// The list is Init's and must track it; FrameBindingKnockoutTest fails
        /// when a buffer the frame reads is missing from it.
        static void RebindPersistentBuffers();

      public:
        // Make the motion-blur matrices (inverse and previous view-projection)
        // the occupant of UBO_USER_1. The binding is pass-scoped
        // (ShaderBindingLayout::IsPassScopedUBOBinding): it has other tenants
        // and no frame owner, so every pass whose shader declares
        // `MotionBlurMatrices` / `MotionBlurUBO` calls this before it draws
        // (issue #1687). Safe from a recording item: it publishes in the
        // calling recording context and writes nothing.
        static void BindMotionMatrices();

        // Diagnostics: which GPU-resource-holding members of s_Data are still alive?
        //
        // Shutdown() must release every one of them. A Ref<> it forgets survives into
        // STATIC destruction at process exit, where its destructor frees GPU buffers
        // through FrameResourceManager / RendererMemoryTracker / GPUResourceInspector —
        // Meyer's singletons that are already gone — and segfaults the process on the way
        // out, AFTER the test binary has printed a clean pass. Ref<GPUFrustumCuller> hid
        // there for exactly that reason. Pinned by RendererShutdownTest.
        //
        // Returns the names of the members still holding resources; empty after a correct
        // Shutdown(). Add any new GPU-owning s_Data member here AND to Shutdown().
        [[nodiscard]] static std::vector<std::string> DebugLiveGpuOwningStatics();

        // How much each owned context (ADR 0025) currently holds. Every count is
        // zero and ClockAtRest is true on a fresh renderer, so a restart, a
        // scene reset or a view reset is checked by asking which counts it
        // returned to zero and which it left alone.
        struct OwnedStateCensus
        {
            // Camera history facts that are set: a previous view position, an
            // observed temporal projection, a consumed motion-history reset, a
            // valid Hi-Z pyramid, a non-zero render origin.
            u32 ViewHistoryFacts = 0;
            // Live GPU Scene instances plus those with a previous pose.
            u32 ScenePoseRecords = 0;
            // Valid environment identities plus an enabled cloudscape.
            u32 ScenePublications = 0;
            // Requests, draw links, selection ids, fluid draws and pending pass
            // callbacks still held.
            u32 FrameHandOffs = 0;
            // The sampling sequences and time accumulators are where a fresh
            // renderer has them.
            bool ClockAtRest = true;
        };
        [[nodiscard]] static OwnedStateCensus DebugOwnedStateCensus();

        // Asset hot-reload handler — ensures next frame picks up new RendererIDs
        static void OnAssetReloaded(const AssetReloadedEvent& e);

        static void BeginScene(const PerspectiveCamera& camera);
        static void BeginScene(const EditorCamera& camera);
        static void BeginScene(const Camera& camera, const glm::mat4& transform);
        static void EndScene();

        // --- Scene views and the physical frame (ADR 0026, issue #1352) ----
        //
        // A VIEW is a camera with its own render graph, pass pipeline, texture
        // histories, Hi-Z pyramid, light grid, shadow maps, exposure and
        // settings. Exactly one view is ACTIVE at a time and every Renderer3D
        // call acts on it: BeginScene / EndScene render it, the settings
        // accessors configure it, OnWindowResize sizes it and
        // ResolveFrameGraphFramebuffer reads its targets. The main view
        // (kMainRenderView) is active unless a ScopedView says otherwise, so a
        // caller that never creates a view sees no difference.
        //
        // A PHYSICAL FRAME is one step of the world. BeginScene outside a
        // BeginFrame / EndFrame bracket is a frame of its own, as it always
        // was. Inside a bracket every BeginScene / EndScene pair renders one
        // view of the SAME frame: the scene's pose history, its GPU Scene
        // records and acceleration structures, the stochastic frame index and
        // the world simulation (wind, snow, wake, precipitation, cloud and fog
        // time) advance once, in the first view begun (the frame's PRIMARY
        // view), and every later view draws that frame's world from its own
        // camera. A view renders at most once per physical frame.
        //
        // CreateView returns kMainRenderView when it is refused (before Init,
        // between BeginScene and EndScene, or for a zero size), and says why in
        // the log: test the result with IsMain().
        [[nodiscard]] static RenderViewId CreateView(const RenderViewDesc& desc);
        // Releases the view's graph, passes, histories and GPU storage. The
        // main view and the active view cannot be destroyed; neither can any
        // view between BeginScene and EndScene, nor a view an open ScopedView
        // will make active again when it closes. No other view is touched.
        // CanDestroyView answers without destroying, logging or asserting.
        static void DestroyView(RenderViewId view);
        [[nodiscard]] static bool CanDestroyView(RenderViewId view);
        [[nodiscard]] static bool IsViewAlive(RenderViewId view);
        [[nodiscard]] static RenderViewId GetActiveView();
        // Live views, the main view included.
        [[nodiscard]] static u32 GetViewCount();
        [[nodiscard]] static TArray<RenderViewInfo> GetViewInfos();
        [[nodiscard]] static RenderViewInfo GetViewInfo(RenderViewId view);
        // What a view keeps from one frame to the next, by identity: its
        // texture histories, its occlusion pyramid and its shadow maps. Read
        // where the view's state is, without activating it, so asking about
        // one view cannot disturb another. A test or a diagnostic compares two
        // of these to say what an operation on ANOTHER view left alone.
        struct ViewRetainedHistory
        {
            TemporalHistoryKey Key{};
            u32 Age = 0;
            bool Valid = false;
            TemporalHistoryInvalidationCause LineageCause = TemporalHistoryInvalidationCause::None;
            // RHI::HashKey of the history texture; 0 for a lineage with none.
            u64 TextureIdentity = 0;
        };
        struct ViewRetainedState
        {
            bool Alive = false;
            TArray<ViewRetainedHistory> Histories;
            bool OcclusionPyramidValid = false;
            u64 OcclusionPyramidIdentity = 0;
            u64 ShadowCascadeIdentity = 0;
            u64 ShadowAtlasIdentity = 0;
        };
        [[nodiscard]] static ViewRetainedState GetViewRetainedState(RenderViewId view);

        // Makes `view` the active view for the scope and puts the previous one
        // back on exit. Not between BeginScene and EndScene. Scopes nest, and
        // the view a scope will return to cannot be destroyed while it is open.
        class ScopedView
        {
          public:
            explicit ScopedView(RenderViewId view);
            ~ScopedView();
            ScopedView(const ScopedView&) = delete;
            ScopedView& operator=(const ScopedView&) = delete;
            ScopedView(ScopedView&&) = delete;
            ScopedView& operator=(ScopedView&&) = delete;

          private:
            RenderViewId m_Previous{};
            bool m_Switched = false;
        };

        // The explicit physical-frame bracket. Brackets do not nest.
        static void BeginFrame();
        static void EndFrame();
        class ScopedFrame
        {
          public:
            ScopedFrame()
            {
                BeginFrame();
            }
            ~ScopedFrame()
            {
                EndFrame();
            }
            ScopedFrame(const ScopedFrame&) = delete;
            ScopedFrame& operator=(const ScopedFrame&) = delete;
            ScopedFrame(ScopedFrame&&) = delete;
            ScopedFrame& operator=(ScopedFrame&&) = delete;
        };
        // True from BeginFrame to EndFrame.
        [[nodiscard]] static bool IsFrameOpen();
        // Counts physical frames since Init; 0 before the first one.
        [[nodiscard]] static u64 GetPhysicalFrameSerial();
        // Physical frame in which the primary view last discarded object motion history.
        [[nodiscard]] static u64 GetLastPoseHistoryResetFrame();
        // Translate the GPU Scene instance, crowd and camera
        // previous-frame pose histories by `shift` when `sceneOwnerToken` owns the
        // live GPU Scene, so the frame after Scene::RebaseOrigin carries no
        // shift-sized velocity (issue #2039).
        static void ShiftOriginPoseHistory(u64 sceneOwnerToken, const glm::vec3& shift);
        // Between BeginScene and EndScene: whether the view being rendered is
        // its physical frame's primary view. A pass or a scene traversal asks
        // this before it advances anything the world owns.
        [[nodiscard]] static bool IsPrimaryViewFrame();
        // How often the once-per-frame scene steps have run since Init. With
        // any number of views a physical frame adds exactly one to each.
        struct SceneAdvanceCounters
        {
            u64 PhysicalFrames = 0;
            u64 ViewFrames = 0;
            u64 PoseHistoryRotations = 0;
            u64 SceneExtractions = 0;
            u64 WorldSimulationSteps = 0;
            u64 StochasticIndexSteps = 0;
            // The scene's own once-per-frame steps, reported by the scene
            // (CountSceneAdvance): its animation clock, and one per foliage
            // system whose placement and residency it advanced.
            u64 SceneClockSteps = 0;
            u64 FoliageWorldSteps = 0;
        };
        [[nodiscard]] static SceneAdvanceCounters GetSceneAdvanceCounters();
        // A step of the world the SCENE performs during its render traversal,
        // counted beside the renderer's own so one place says how often the
        // world advanced.
        enum class SceneAdvanceStep : u8
        {
            SceneClock,
            FoliageWorld,
        };
        static void CountSceneAdvance(SceneAdvanceStep step);

        // GPU-scene extraction is owned by the scene/view traversal and
        // committed once before render-graph configuration in EndScene().
        static void BeginGPUSceneExtraction(u64 ownerToken);
        static void StageVirtualSourceRanges(u64 stableEntityId, AssetHandle mesh, const MeshSource& source,
                                             const glm::mat4& worldTransform);
        [[nodiscard]] static u32 ExtractGPUSceneRasterGeometry(u64 stableEntityId, const GPUSceneRasterGeometry& geometry,
                                                               const glm::mat4& worldTransform,
                                                               GPUSceneDrawLinkRequest linkRequest = GPUSceneDrawLinkRequest::Link);
        // The canonical material key for a submesh's resolved material, from
        // the same SubmeshMaterialResolve.h decision that picks the drawn
        // material: override, imported, default. A null mesh source (the
        // instanced path, which never consults the imported materials) yields
        // override-or-default; the lane says which component supplied the
        // override, since an entity can carry both.
        [[nodiscard]] static GPUSceneMaterialKey ResolveGPUSceneMaterialKey(
            const Material* overrideMaterial, u64 stableEntityId, const Ref<MeshSource>& meshSource,
            u32 submeshIndex,
            GPUSceneMaterialOverrideLane overrideLane = GPUSceneMaterialOverrideLane::MaterialComponent);
        // Same key, for a path whose imported-material table does NOT live on
        // the mesh source (issue #1065). A ModelComponent keeps its materials on
        // the Model and its submeshes' m_MaterialIndex addresses THAT table, so
        // the caller hands the resolved imported material and its slot in
        // directly; the owner half of the key still comes from the mesh source,
        // so two entities sharing one model share one material record.
        // `importedMaterial == nullptr` means "this submesh imported none" and
        // falls through to override-or-default exactly as above.
        [[nodiscard]] static GPUSceneMaterialKey ResolveGPUSceneMaterialKey(
            const Material* overrideMaterial, u64 stableEntityId, const Ref<MeshSource>& meshSource,
            const Material* importedMaterial, u32 importedSlot,
            GPUSceneMaterialOverrideLane overrideLane = GPUSceneMaterialOverrideLane::MaterialComponent);
        // The full key, with the entity's PATCH of the imported material in the
        // precedence (MaterialOverridesComponent, issue #1533): override ->
        // patched -> imported -> default. `patchedMaterial` is what
        // ResolveMaterialPatch returned for `importedMaterial`; a patched submesh
        // gets an EntityPatch key (entity, slot), so the record names the copy
        // the draw shades with and the shared Imported record is left alone.
        // The two overloads above are this one with no patch.
        [[nodiscard]] static GPUSceneMaterialKey ResolveGPUSceneMaterialKey(
            const Material* overrideMaterial, const Material* patchedMaterial, u64 stableEntityId,
            const Ref<MeshSource>& meshSource, const Material* importedMaterial, u32 importedSlot,
            GPUSceneMaterialOverrideLane overrideLane = GPUSceneMaterialOverrideLane::MaterialComponent);
        // Visits a material once per frame: the first call for a key builds the
        // record input (factors, flags, RHI texture identities and their
        // persistent heap offsets); later calls with the same key are no-ops.
        static void ExtractGPUSceneMaterial(const GPUSceneMaterialKey& key, const Material& material);
        // Stages the submesh as a GPU Scene instance and returns the DRAW LINK
        // the caller hands to DrawMesh, or GPUSceneDrawLinkNone when the source
        // is not extractable (no vertex array, no GPU buffers, submesh out of
        // range). The link is a position in this frame's link table, not a
        // slot: slots only exist after EndExtraction commits.
        // Contract and ordering: GPUScene/GPUSceneDrawLink.h.
        //
        // `animatedSurface` (issue #1228) carries the deformation revisions of
        // an animated surface. Left default it means "rigid", which is what
        // every caller before #1228 meant; an animated caller must pass it, and
        // passing it is what makes the record's Animated flag and its revision
        // lanes honest.
        //
        // `tint` (issue #1691) is the instance's own multiplier on its
        // material's base colour, GPUSceneInstance::Tint. A producer that draws
        // with a per-instance colour passes the same value here, or a ray that
        // hits the instance shades it with the untinted material.
        [[nodiscard]] static u32 ExtractGPUSceneMesh(
            u64 stableEntityId, u64 stableInstanceId, const Ref<MeshSource>& meshSource, u32 submeshIndex,
            const glm::mat4& worldTransform, const GPUSceneMaterialKey& materialKey,
            GPUSceneDrawLinkRequest linkRequest = GPUSceneDrawLinkRequest::Link,
            const GPUSceneAnimatedSurface& animatedSurface = {},
            const glm::vec3& tint = glm::vec3(1.0f), u32 visibilityMask = std::numeric_limits<u32>::max());
        // A static entity's records, kept from the previous extraction instead of
        // staged again (GPUScene::BeginStaticGroup, #2106). Between Begin and End
        // every ExtractGPUSceneMesh belongs to the entity's group. Retain appends
        // one draw link per key to `outLinks` and returns true, or changes nothing
        // and returns false: when no extraction is running (a later view links
        // through ExtractGPUSceneMesh), when the path tracer gathers emissive
        // submeshes from the staging calls, or when the group is not one the last
        // extraction had.
        static void BeginGPUSceneStaticGroup(u64 stableEntityId);
        static void EndGPUSceneStaticGroup();
        [[nodiscard]] static bool RetainGPUSceneStaticGroup(u64 stableEntityId, std::span<const GPUSceneInstanceKey> keys,
                                                            TArray<u32>& outLinks);
        // The key of a link this frame's staging returned. For keeping it, not for
        // reading the record: that is GetGPUSceneDrawLink, after the commit.
        [[nodiscard]] static const GPUSceneInstanceKey& GetStagedGPUSceneInstanceKey(u32 link);
        // Stages a virtual-geometry RAY-TRACING PROXY as a GPU Scene instance
        // (issue #1144): an ordinary rigid geometry + instance pair built from
        // the coarsest DAG cut, so a virtualized entity is present in the TLAS
        // instead of missing from every ray-traced effect.
        //
        // Deliberately NOT an ExtractGPUSceneMesh call with a synthetic
        // MeshSource: there is no MeshSource here — the proxy is a pair of
        // buffers the virtual-mesh registry owns — and inventing one would put
        // a fake submesh table in the asset system to satisfy a signature.
        //
        // Never returns a draw link, and could not usefully: nothing rasterizes
        // the proxy. The cluster pipeline draws the real cut, and a proxy that
        // could be drawn would be a second, coarser copy of the same surface
        // fighting it for depth.
        //
        // Returns false when the record could not be staged, which the caller
        // must COUNT — the rejection is reported as
        // GPUSceneUnsupportedCategory::Virtualized so a part that cannot be
        // traced stays a named, countable state rather than a quiet absence.
        //
        // `castsShadow` is the entity's VirtualMeshComponent::m_CastShadows, and
        // it reaches the record as an instance-mask lane rather than as a new
        // record field: a proxy that does not cast clears
        // RayTracing::kInstanceMaskShadowCaster, so shadow rays cull it while
        // reflections and the path tracer — which trace with the full mask —
        // still see it. Dropping the proxy instead would make a
        // non-shadow-casting mesh vanish from every reflection too.
        [[nodiscard]] static bool ExtractGPUSceneVirtualProxy(u64 stableEntityId, u32 partIndex,
                                                              const Ref<VertexBuffer>& vertexBuffer,
                                                              const Ref<IndexBuffer>& indexBuffer, u32 indexCount,
                                                              u32 vertexCount, const glm::mat4& worldTransform,
                                                              const GPUSceneMaterialKey& materialKey,
                                                              bool castsShadow);
        static void ExtractGPUSceneLight(const GPUSceneLightKey& key, const GPUSceneLightInput& input);
        // The environment record's home is the renderer's published global IBL
        // (SetGlobalIBL / OverrideGlobalIrradiance / ClearGlobalIBL). EndScene
        // extracts it once per frame, just before the registry commits.
        static void ExtractGPUSceneEnvironment();
        static void ReportUnsupportedGPUScene(GPUSceneUnsupportedCategory category, u32 count = 1);
        static void ExtractGPUSceneFoliage(u64 owner, const glm::mat4& world, const Ref<StorageBuffer>& parent, bool newPublication);
        // Foliage's per-instance representation census (issue #1230): how much
        // foliage has canonical identity, how it is represented, and what the
        // raster path cannot draw. Reported once per FoliageComponent.
        static void ReportFoliageCensusGPUScene(const GPUSceneFoliageStats& census);
        // Issue #1228 — see GPUScene::ReportAnimatedCensus. Additive per frame.
        static void ReportAnimatedCensusGPUScene(const GPUSceneAnimatedStats& census);
        // Explicit discontinuity seam for editor/runtime camera teleports and scene
        // transitions. Resize and render-scale changes are detected by RenderGraph.
        static u32 InvalidateTemporalHistories(
            TemporalHistoryInvalidationCause cause,
            std::optional<TemporalHistoryEffect> effect = std::nullopt);
        // The same explicit reset for a change in what the WORLD draws that no
        // history can reproject across: a streaming tier switched, foliage was
        // regenerated, a coat changed representation. It happened to every
        // view that draws the world, so it reaches every view's histories (and,
        // unscoped, every view's temporal upscaler), whichever view was active
        // when the world noticed (ADR 0026). A camera's own discontinuity goes
        // through InvalidateTemporalHistories with that view active.
        static u32 InvalidateWorldTemporalHistories(std::optional<TemporalHistoryEffect> effect = std::nullopt);
        // Restart every per-frame sampling sequence at the values a freshly
        // initialised renderer starts from, and drop EVERY temporal history,
        // each of which was accumulated on the old sequence. That is the
        // stochastic, TAA jitter, FSR2 phase, cloud and fog frame indices here,
        // and each pass's own (RenderGraphNode::ResetFrameSequence: the froxel
        // fog's index and history, GTAO's noise index, DDGI's ray rotation and
        // capture schedule, ReSTIR GI's previous frame, ReSTIR PT's lineage).
        // The indices are process-global and never reset otherwise, so without
        // this a render depends on how many frames ran before it: the test
        // harness calls it per test so a visual test renders the same frames
        // whether it runs first in its process or after 800 others.
        //
        // `sequenceSeed` selects an independent run (#1348), 0..15. Seed 0 is
        // the fresh renderer. Seed k starts the stochastic index k strides of
        // 2^16 frames in, so runs shorter than 65 536 frames draw disjoint index
        // ranges of the hashed and blue-noise sequences; it starts the TAA
        // jitter at phase k, the cloud and fog indices at 64k (they wrap at
        // 1024), and every pass's own index (ResetFrameSequence) from k too.
        // Two arms of a paired A/B use the SAME seed; independent repeats of a
        // claim use different seeds. Sixteen is the ceiling: seed 16 would
        // start where seed 0 does, and the call asserts. The TAA jitter has
        // eight phases, so seeds 8..15 also shift it by a seed-dependent
        // toroidal offset: seed k and k+8 do not repeat each other's jitter.
        // It also restarts the renderer's clocks (cloud advection, fog noise)
        // and makes the next frame its own motion history: camera,
        // entity and GPU Scene instance velocity are zero on it, as on a fresh
        // renderer's first frame. Scene-held state (animation clocks, the wind's
        // among them, bone palettes, simulation) is the caller's to replay.
        static constexpr u32 kSequenceSeedStride = 1u << 16u;
        static void ResetFrameSequences(u32 sequenceSeed = 0);

        // Every input a rendered frame's stochastic sampling depends on, as of
        // now (#1348). Two arms of a paired replay are only paired if they start
        // from equal contexts; compare Fingerprint(), not the fields, so a
        // dimension added later cannot be left out of the comparison by a test
        // written earlier.
        struct FrameSamplingContext
        {
            u32 SequenceSeed = 0;
            u32 StochasticFrameIndex = 0;
            u32 TAAJitterFrameIndex = 0;
            u32 TemporalUpscalePhaseIndex = 0;
            u32 CloudFrameIndex = 0;
            u32 FogFrameIndex = 0;
            glm::vec2 CurrJitterUV{ 0.0f };
            glm::vec2 PrevJitterUV{ 0.0f };
            // The seed's toroidal shift of the 8-phase TAA jitter.
            glm::vec2 TAAJitterRotation{ 0.0f };
            // The renderer-side clocks: cloud advection, fog noise, wind gusts.
            glm::vec2 CloudWindOffset{ 0.0f };
            f32 CloudTime = 0.0f;
            f32 FogTime = 0.0f;
            f32 WindTime = 0.0f;
            // Whether the next frame computes motion against itself.
            bool MotionHistoryResetPending = false;
            // Folded RenderGraphNode::GetFrameSequenceState of every pass.
            u64 PassSequenceState = 0;
            // Every registry history's key, validity and age.
            u64 HistoryLineage = 0;
            // The clock every renderer-side accumulator and the scene's
            // animation read under Time::SetMockTime.
            bool MockTimeActive = false;
            f32 MockTime = 0.0f;

            [[nodiscard]] u64 Fingerprint() const;
        };
        [[nodiscard]] static FrameSamplingContext GetFrameSamplingContext();
        // Put the view (ADR 0025: render and culling camera, the render origin,
        // the LOD inputs, camera history, jitter and upscale state) back to what
        // it is before any scene has rendered, and invalidate its texture
        // histories. BeginScene overwrites the camera, so only code that drives a
        // pass WITHOUT a scene needs this: a Vulkan pass-suite tenant run after a
        // GL test inherited that scene's render origin of (-1024, 0, 0), and the
        // groom pass shifted its strands off screen by it (#1484). The observer
        // camera's freeze is re-derived from the settings at the next BeginScene.
        // Scene state and the frame clock are not touched.
        static void ResetFrameCamera();
        // Drop what the previous world left in the renderer: object pose
        // history, environment identities, the scene's render settings (fog,
        // wind, snow, weather, skin diffusion, water; #1689), the skin and leaf
        // profile slots, the scene's texture histories, and every world cache a
        // pass built from the previous world's content (the DDGI probe field,
        // the VSM pages, the snow depth field, the groom pass's caches; #1665,
        // #2108), the last frame's groom submissions, and the GPU Scene records
        // with the ray-traced proxies built over them (ResetGPUScene). Call when
        // the world a renderer draws is replaced, then publish the incoming
        // scene's settings (SceneTransition). Leaves the view's configuration and
        // the frame clock alone.
        static void ResetSceneState();
        // Whether any pass on any view still holds a world cache
        // (RenderGraphNode::HoldsWorldCache), or MountainShadeMap does. False right after ResetSceneState.
        [[nodiscard]] static bool HoldsWorldCache();
        static void ResetGPUScene();
        [[nodiscard]] static const GPUSceneFrameStats& GetGPUSceneStats();

        // --- Ray tracing (issue #978) ------------------------------------
        //
        // The acceleration-structure scene lives here because it CONSUMES the
        // GPU Scene above and has exactly its lifetime. Both are exposed as
        // const references rather than by value: the RayTracingScenePass
        // borrows them at renderer init and holds the pointers for the
        // session, and the editor panel and the MCP diagnostic read the stats
        // through the same accessor.
        [[nodiscard]] static const GPUScene& GetGPUScene();
        [[nodiscard]] static const MaterialShaderHeapTable& GetMaterialShaderHeapTable();
        [[nodiscard]] static RayTracing::RayTracingScene& GetRayTracingScene();
        // Who traces rays, and so which ray-only data exists (#2167). Decided
        // when a scene is extracted, from every view's settings, the lights'
        // shadow requests, the probe and the open ScopedRayTracingRequests, and
        // constant until the next extraction: a frame that extracts nothing keeps
        // the last answer with the last records.
        [[nodiscard]] static const RayTracing::Demand& GetRayTracingDemand();
        // Makes every extraction in its scope write the ray-only records and the
        // frame build its structures, for code that reads them without being a
        // renderer feature (tests, measurements). It also counts where nothing
        // can trace: the records are written, and only the structures are
        // missing. Vegetation and coat proxies still need their own consumers.
        class ScopedRayTracingRequest
        {
          public:
            ScopedRayTracingRequest();
            ~ScopedRayTracingRequest();
            ScopedRayTracingRequest(const ScopedRayTracingRequest&) = delete;
            ScopedRayTracingRequest& operator=(const ScopedRayTracingRequest&) = delete;
            ScopedRayTracingRequest(ScopedRayTracingRequest&&) = delete;
            ScopedRayTracingRequest& operator=(ScopedRayTracingRequest&&) = delete;
        };
        // The live-frame ray probe (#607). Mutable: the MCP tool SUBMITS a
        // batch through it between frames and reads the answer back later.
        [[nodiscard]] static RayTracing::RayTracingProbe& GetRayTracingProbe();
        // The deformed-vertex producer behind the animated BLASes (#1229).
        [[nodiscard]] static RayTracing::DeformedSurfaceCache& GetDeformedSurfaceCache();
        [[nodiscard]] static RayTracing::VegetationSurfaceCache& GetVegetationSurfaceCache();
        [[nodiscard]] static bool WantsRayTracingVegetation();
        // The groom coats' ray-space proxies (#1253).
        [[nodiscard]] static RayTracing::GroomSurfaceCache& GetGroomSurfaceCache();
        // Whether this frame's extraction writes the records only rays read: the
        // crowd's proxies and the virtual meshes' (#2167).
        [[nodiscard]] static bool WantsRayTracingRecords();
        // True when a ray-traced consumer would read a groom proxy this frame.
        // The twin of WantsRayTracingVegetation and gated identically: both
        // hybrid consumers (the RT shadow tier and RT reflections) only run on
        // the DEFERRED path, so on Forward and Forward+ there is nothing to
        // put a coat into and building one would be work no ray reads.
        [[nodiscard]] static bool WantsRayTracingGrooms();
        [[nodiscard]] static const RayTracing::SceneStats& GetRayTracingStats();
        // Turns every link staged this frame into the record it names. Called
        // once, from EndScene, after EndExtraction and Upload; a consumer that
        // reads a link before this ran sees "unresolved" and falls back.
        static void ResolveGPUSceneDrawLinks();
        // The resolved link, or nullptr for GPUSceneDrawLinkNone / an index
        // this frame's table does not hold. Command dispatch reads links only
        // through this: it must never resolve a key itself.
        [[nodiscard]] static const GPUSceneDrawLink* GetGPUSceneDrawLink(u32 link);
        // How many of this frame's draw links RESOLVED to a committed record and
        // how many did not. This measures extraction health, not consumption: a
        // resolved link is still dropped when CommandBucket auto-batches the
        // draw. What actually rendered through the records is
        // CommandDispatch::GetGPUSceneConsumedDrawCount().
        [[nodiscard]] static u32 GetGPUSceneLinkedDrawCount();
        [[nodiscard]] static u32 GetGPUSceneUnlinkedDrawCount();
        // Takes the canonical material table on its aliased slot, immediately
        // before the draw that reads it (GPUScene.h). Only that one kind: the
        // per-draw InstanceData stream still owns the instance slot.
        //
        // Returns false when there was nothing to bind, which the caller must
        // NOT cache as "bound": slot 17 then still holds whatever the instance
        // cull left there, and a draw that read it as a material record would
        // be reading draw-indirect commands.
        [[nodiscard]] static bool BindGPUSceneMaterials();
        // `gpuSceneDrawLink` is the value ExtractGPUSceneMesh returned for this
        // submesh (issue #994). A draw that passes it renders through the
        // canonical instance record — transforms, and the material slot the
        // shader reads — instead of the copies assembled here. The default,
        // GPUSceneDrawLinkNone, is the legacy adapter behaviour and is what
        // every unmigrated caller keeps.
        static CommandPacket* DrawMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, bool isStatic = true, i32 entityID = -1, const LODGroup* lodGroup = nullptr, u32 gpuSceneDrawLink = GPUSceneDrawLinkNone);
        // Virtualized geometry (issue #629): queues a cluster-LOD-DAG instance
        // for the GPU-driven VirtualGeometryPass. Builds + registers the DAG for
        // the mesh source on first sight (synchronous for now; the cook slice
        // moves this offline). Rendered by the Deferred path only.
        // overrideMaterial: an explicit MaterialComponent, or nullptr to shade each submesh
        // with the material it was imported with. defaultMaterial is the last resort for a
        // submesh that carries none.
        // Returns true when the mesh was actually queued. It is dropped — silently, from the
        // caller's point of view — when the cluster DAG will not build, and this function is
        // the only place that knows that. Scene's submission loop needs the answer to report
        // a scene that draws no virtual geometry at all (issue #864).
        //
        // `stableEntityId` is the entity's canonical GPU Scene identity (the
        // same one the classic path passes), needed here because each part is
        // also staged as a ray-tracing proxy instance keyed by it.
        //
        // `boneMatrices` / `prevBoneMatrices` make the instance SKINNED (issue
        // #1150): the same model-space palette DrawAnimatedMesh takes for the
        // classic path, forwarded unchanged so both renderers pose the character
        // from one set of matrices. Empty for a rigid mesh, which is every
        // caller that predates skinned virtual geometry.
        //
        // `materialPatches` is the entity's MaterialOverridesComponent patches
        // (Scene::PrepareMaterialOverrides for this mesh source, issue #1533), or
        // null: a part whose imported material the entity patches shades with,
        // and stages its proxy record under, the patched copy.
        [[nodiscard]] static bool SubmitVirtualMesh(AssetHandle meshHandle, const Ref<MeshSource>& meshSource,
                                                    const glm::mat4& modelMatrix, const Material* overrideMaterial,
                                                    const Material& defaultMaterial, i32 entityID,
                                                    u64 stableEntityId, f32 errorThresholdPixels, bool castShadows,
                                                    const glm::vec4& lightmapScaleOffset = glm::vec4(0.0f),
                                                    std::span<const glm::mat4> boneMatrices = {},
                                                    std::span<const glm::mat4> prevBoneMatrices = {},
                                                    const MaterialOverrideCache* materialPatches = nullptr);
        // Flatten a Material into the exact POD record the frame material table
        // uploads for a draw (factors, alpha mode/cutoff, and the resolved GL
        // texture id per slot, incl. the global-IBL fallback). Public because it
        // is the single source of truth for "what the GPU was actually given" —
        // olo_material_get (MCP, issue #607) reports it verbatim rather than
        // re-deriving the resolution and risking a confidently wrong answer.
        static auto CreatePODMaterialDataForMaterial(const Material& material, RHI::ResourceHandle shaderRendererID) -> PODMaterialData;
        // Animated drawing commands
        static CommandPacket* DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, bool isStatic = false, i32 entityID = -1, u32 gpuSceneDrawLink = GPUSceneDrawLinkNone);
        // Same as DrawAnimatedMesh but also carries the previous-frame bone matrices used by the
        // Deferred G-Buffer path to compute per-bone motion vectors. Pass empty prevBoneMatrices
        // (or the same data as boneMatrices) to indicate zero per-bone motion.
        // `gpuSceneDrawLink` is the value ExtractGPUSceneMesh returned for this
        // animated submesh (issue #1228), or GPUSceneDrawLinkNone. It reaches
        // exactly the same choke point a rigid DrawMesh link reaches
        // (CommandDispatch::UploadModelInstance), so a linked animated draw
        // takes its poses and material from the resolved link. Each submesh
        // retains its own history even when several share an entity ID.
        static CommandPacket* DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, std::span<const glm::mat4> prevBoneMatrices, bool isStatic = false, i32 entityID = -1, u32 gpuSceneDrawLink = GPUSceneDrawLinkNone);
        static CommandPacket* DrawAnimatedMesh(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, const Material& material, std::span<const glm::mat4> boneMatrices, std::span<const glm::mat4> prevBoneMatrices, bool isStatic, i32 entityID, u32 gpuSceneDrawLink, const InstanceData* member);
        static CommandPacket* DrawQuad(const glm::mat4& modelMatrix, const Ref<Texture2D>& texture);
        [[nodiscard]] static bool UsesGPUInstanceCull(sizet instanceCount, bool isStatic);

        // Raw matrices have no authored IDs. A stable owner and source order
        // identify them within their submesh before any visibility filtering.
        static CommandPacket* DrawMeshInstanced(const Ref<Mesh>& mesh, std::span<const glm::mat4> transforms, const Material& material, bool isStatic = true, u64 ownerKey = 0);

        // InstanceData overload — propagates per-instance Color, Custom, and
        // EntityID through FrameDataBuffer's parallel streams so shaders that
        // read `instances[gl_InstanceIndex].Color` etc. (see
        // InstanceBlock_Vertex.glsl) get the values the caller supplied.
        // Used by Scene's InstancedMeshComponent loop to plumb authored
        // per-instance tints + free-float data end-to-end. When supplied,
        // drawLinks names one GPU Scene record per source before culling.
        // frustumCull false draws every instance, on the CPU and the GPU route.
        static CommandPacket* DrawMeshInstanced(const Ref<Mesh>& mesh, std::span<const InstanceData> instances, const Material& material, bool isStatic = true, u64 ownerKey = 0,
                                                std::span<const u32> drawLinks = {}, bool frustumCull = true);
        static bool SubmitCrowdTiers(const std::array<Ref<Mesh>, 3>& meshes, const Material& material,
                                     u32 memberCount, const CrowdCull& cull);
        static std::span<const InstanceData> CommitCrowdRaster(u64 owner, std::span<const InstanceData> placements,
                                                               sizet inlineCount, i32 pickingID, bool reset);
        // Link a conventional skinned draw to its already committed crowd row.
        static u32 LinkCrowdRaster(u32 surface, u64 owner, const InstanceData& member);
        // A rigid ray proxy per occupied tier and pose, written only while
        // something traces rays (#2167). The member order is
        // also the order of the path tracer's emissive triangle gather.
        static void ExtractGPUSceneCrowdPart(u64 owner, u32 part, const GPUSceneMaterialKey& material, u32 visibilityMask,
                                             std::span<const InstanceData> members, std::span<const u32> proxyIndices,
                                             std::span<const Ref<MeshSource>> proxies);
        static CommandPacket* DrawLightCube(const glm::mat4& modelMatrix);
        static CommandPacket* DrawCube(const glm::mat4& modelMatrix, const Material& material, bool isStatic = true);
        static CommandPacket* DrawSkybox(const Ref<TextureCubemap>& skyboxTexture);

        // Grid rendering (returns command packet for deferred execution)
        static CommandPacket* DrawInfiniteGrid(f32 gridScale = 1.0f);

        // Terrain/Voxel rendering (returns command packets for sorted execution)
        static CommandPacket* DrawTerrainPatch(
            RHI::ResourceHandle vaoID, u32 indexCount, u32 patchVertexCount,
            const Ref<Shader>& shader,
            RHI::ResourceHandle heightmapID, RHI::ResourceHandle splatmapID, RHI::ResourceHandle splatmap1ID,
            RHI::ResourceHandle albedoArrayID, RHI::ResourceHandle normalArrayID, RHI::ResourceHandle armArrayID,
            const glm::mat4& transform,
            const ShaderBindingLayout::TerrainUBO& terrainUBO,
            i32 entityID = -1,
            // GPU-driven LOD (issue #714). Supply both to draw the shared unit
            // patch grid instanced from the GPU-built visible-node list; leave
            // both null for a chunk-geometry draw.
            RHI::ResourceHandle terrainIndirectArgsID = {},
            RHI::ResourceHandle terrainVisibleNodesID = {},
            // Terrain virtual texturing (issue #715). Default-constructed means
            // "VT off for this draw"; a partially-filled set is rejected.
            const TerrainVTBindings& virtualTexture = {},
            // The terrain's macro map (issue #1721); null for a terrain
            // without one. The caller sets TerrainUBO::MacroParams to match.
            RHI::ResourceHandle macroMapID = {},
            // The terrain's form (issue #2173), with TerrainUBO::ReliefParams and OpenGround.
            const TerrainFormBindings& form = {});

        static CommandPacket* DrawVoxelMesh(
            RHI::ResourceHandle vaoID, u32 indexCount,
            const Ref<Shader>& shader,
            RHI::ResourceHandle albedoArrayID, RHI::ResourceHandle normalArrayID, RHI::ResourceHandle armArrayID,
            const glm::mat4& transform,
            i32 entityID = -1,
            // Binary greedy meshing (issue #727). Non-zero draws `indexCount`
            // indices of the shared unit quad once per merged packed quad;
            // zero keeps the marching-cubes indexed triangle-soup draw.
            u32 instanceCount = 0,
            // The terrain-UBO values the voxel shaders read (issue #1336).
            const VoxelTerrainSurface& surface = {});

        // Skeleton visualization
        static void DrawSkeleton(const Skeleton& skeleton, const glm::mat4& modelMatrix,
                                 bool showBones = true, bool showJoints = true,
                                 f32 jointSize = 0.02f, f32 boneThickness = 2.0f);
        static CommandPacket* DrawLine(const glm::vec3& start, const glm::vec3& end,
                                       const glm::vec3& color = glm::vec3(1.0f), f32 thickness = 1.0f);
        static CommandPacket* DrawSphere(const glm::vec3& position, f32 radius,
                                         const glm::vec3& color = glm::vec3(1.0f));

        // Gizmo visualization for scene cameras
        /**
         * @brief Draw a wireframe frustum visualization for a scene camera
         *
         * Draws the near plane, far plane, and connecting edges of a camera's view frustum.
         * Also draws a small camera icon indicator at the camera position.
         *
         * @param cameraTransform World transform of the camera entity
         * @param fov Vertical field of view in radians (for perspective cameras)
         * @param aspectRatio Camera aspect ratio (width/height)
         * @param nearClip Near clipping plane distance
         * @param farClip Far clipping plane distance (clamped for visualization)
         * @param color Frustum line color
         * @param isPerspective True for perspective, false for orthographic
         * @param orthoSize Orthographic size (half-height, used when !isPerspective)
         */
        static void DrawCameraFrustum(const glm::mat4& cameraTransform,
                                      f32 fov, f32 aspectRatio,
                                      f32 nearClip, f32 farClip,
                                      const glm::vec3& color = glm::vec3(0.9f, 0.9f, 0.3f),
                                      bool isPerspective = true,
                                      f32 orthoSize = 10.0f);

        // Light gizmo visualization
        /**
         * @brief Draw a directional light gizmo (arrow indicating direction)
         * @param position World position of the light
         * @param direction Normalized direction vector the light points
         * @param color Light color for the gizmo
         * @param intensity Light intensity (affects gizmo brightness)
         */
        static void DrawDirectionalLightGizmo(const glm::vec3& position,
                                              const glm::vec3& direction,
                                              const glm::vec3& color = glm::vec3(1.0f, 0.9f, 0.3f),
                                              f32 intensity = 1.0f);

        /**
         * @brief Draw a point light gizmo (sphere showing range)
         * @param position World position of the light
         * @param range Light falloff range
         * @param color Light color for the gizmo
         * @param showRangeSphere Whether to draw the range sphere
         */
        static void DrawPointLightGizmo(const glm::vec3& position,
                                        f32 range,
                                        const glm::vec3& color = glm::vec3(1.0f, 0.8f, 0.2f),
                                        bool showRangeSphere = true);

        /**
         * @brief Draw a spot light gizmo (cone showing direction and angle)
         * @param position World position of the light
         * @param direction Normalized direction vector
         * @param range Light range
         * @param innerCutoff Inner cone angle in degrees
         * @param outerCutoff Outer cone angle in degrees
         * @param color Light color for the gizmo
         */
        static void DrawSpotLightGizmo(const glm::vec3& position,
                                       const glm::vec3& direction,
                                       f32 range,
                                       f32 innerCutoff,
                                       f32 outerCutoff,
                                       const glm::vec3& color = glm::vec3(1.0f, 0.8f, 0.2f));

        /**
         * @brief Draw a sphere area light gizmo (emissive sphere at radius + wireframe range sphere)
         * @param position World position of the light
         * @param radius Emitter sphere radius
         * @param range Falloff range
         * @param color Light color
         * @param intensity Light intensity (drives emissive brightness on the icon)
         */
        static void DrawSphereAreaLightGizmo(const glm::vec3& position,
                                             f32 radius,
                                             f32 range,
                                             const glm::vec3& color = glm::vec3(1.0f, 0.8f, 0.2f),
                                             f32 intensity = 1.0f);

        /**
         * @brief Draw an audio source range gizmo (spheres showing min/max distance)
         * @param position World position of the audio source
         * @param minDistance Minimum attenuation distance
         * @param maxDistance Maximum attenuation distance
         * @param color Gizmo color
         */
        static void DrawAudioSourceGizmo(const glm::vec3& position,
                                         f32 minDistance,
                                         f32 maxDistance,
                                         const glm::vec3& color = glm::vec3(0.2f, 0.6f, 1.0f));

        /**
         * @brief Draw world axis helper at origin
         * @param axisLength Length of each axis line
         */
        static void DrawWorldAxisHelper(f32 axisLength = 5.0f);

        // ====================================================================
        // 3D Collider Gizmo Visualization
        // ====================================================================

        /**
         * @brief Draw a wireframe box collider gizmo
         * @param position World position (center of the box)
         * @param halfExtents Half-size of the box in each axis
         * @param rotation Rotation quaternion
         * @param color Wireframe color
         */
        static void DrawBoxColliderGizmo(const glm::vec3& position,
                                         const glm::vec3& halfExtents,
                                         const glm::quat& rotation = glm::quat(1, 0, 0, 0),
                                         const glm::vec3& color = glm::vec3(0.0f, 1.0f, 0.0f));

        /**
         * @brief Draw a wireframe sphere collider gizmo
         * @param position World position (center of the sphere)
         * @param radius Sphere radius
         * @param color Wireframe color
         */
        static void DrawSphereColliderGizmo(const glm::vec3& position,
                                            f32 radius,
                                            const glm::vec3& color = glm::vec3(0.0f, 1.0f, 0.0f));

        /**
         * @brief Draw a wireframe capsule collider gizmo
         * @param position World position (center of the capsule)
         * @param radius Capsule radius
         * @param halfHeight Half-height of the cylindrical section
         * @param rotation Rotation quaternion (capsule aligned with local Y axis)
         * @param color Wireframe color
         */
        static void DrawCapsuleColliderGizmo(const glm::vec3& position,
                                             f32 radius,
                                             f32 halfHeight,
                                             const glm::quat& rotation = glm::quat(1, 0, 0, 0),
                                             const glm::vec3& color = glm::vec3(0.0f, 1.0f, 0.0f));

        // ====================================================================
        // Parallel Command Generation API
        // ====================================================================

        /**
         * @brief Begin parallel command submission mode
         *
         * Prepares internal state for parallel command generation.
         * Must be called after BeginScene() and before any parallel submission.
         */
        // `expectedPackets`: an upper bound on the packets the workers will
        // submit, which sizes the geometry bucket's slot array for the region.
        static void BeginParallelSubmission(u32 expectedPackets);

        /**
         * @brief End parallel command submission mode
         *
         * Merges all worker commands and prepares for sorting/dispatch.
         * Must be called before EndScene() and after all workers complete.
         */
        static void EndParallelSubmission();

        /**
         * @brief Check if currently in parallel submission mode
         */
        static bool IsParallelSubmissionActive();

        // One mesh of a batch (Renderer/MeshSubmission.h).
        using MeshSubmitDesc = OloEngine::MeshSubmitDesc;

        /**
         * @brief Submit a batch of meshes, on the task system when it is large enough
         *
         * Runs the same steps as DrawMesh for every descriptor. From
         * `2 * minBatchSize` descriptors the LOD selection, the frustum test and
         * the packet assembly run on worker threads; everything that touches
         * shared state (occlusion state, the frame's material table, statistics)
         * runs on the calling thread between them. The packets reach their
         * buckets in descriptor order whichever way the batch ran, so a frame
         * does not depend on how the scheduler split it (#2106).
         *
         * Pass every mesh of a scene block in ONE call: a batch per model stays
         * under the threshold, and a material shared by many descriptors is
         * resolved once per call.
         *
         * @param meshes Array of mesh descriptors to submit
         * @param minBatchSize Minimum number of meshes per batch (default: 16)
         * @return Number of packets submitted to the geometry stream
         */
        static u32 SubmitMeshesParallel(std::span<const MeshSubmitDesc> meshes,
                                        i32 minBatchSize = 16);

        static void SetViewPosition(const glm::vec3& position);
        // Direction of the scene's primary directional light, consumed by the
        // fog / atmospheric sun-direction derivation. Set once per frame from
        // Scene::ProcessScene3DSharedLogic; replaces the retired single-light
        // SceneLight as the sun-direction source.
        static void SetPrimaryDirectionalLightDirection(const glm::vec3& direction);
        // The same light's RADIANCE (colour * intensity), published alongside
        // the direction from the same capture site so the two can never
        // describe different lights. The ray-query reflection tier (#1057)
        // shades its hits with it: a reflected surface lit by a guessed sun
        // colour would disagree with the same surface seen directly, which is
        // exactly the "reflections change character" artefact the tier exists
        // to remove. Zero when the scene has no directional light.
        static void SetPrimaryDirectionalLightRadiance(const glm::vec3& radiance);
        // The direction set above (travel direction of the sun's light). Consumed
        // by the underwater caustics term to fade caustics as the sun drops toward
        // the horizon (§7.1). Defaults to straight down before any light is seen.
        [[nodiscard]] static const glm::vec3& GetPrimaryDirectionalLightDirection()
        {
            return s_Data.Scene.PrimaryDirectionalLightDir;
        }
        [[nodiscard]] static const glm::vec3& GetPrimaryDirectionalLightRadiance()
        {
            return s_Data.Scene.PrimaryDirectionalLightRadiance;
        }
        static void SetCameraClipPlanes(f32 nearClip, f32 farClip);

        // The frame's ray-traced-shadow candidates (issue #1056), in the order
        // the scene's light setup found them. Published here rather than read
        // out of the ECS by the pass because the identity that matters — the
        // index into the multi-light UBO — only exists inside that loop, and it
        // is what the lighting shader matches the mask routing against.
        //
        // Publishing a CANDIDATE list, not a decision: RayTracedShadowPass is
        // the only place that knows whether the trace actually ran, so it is
        // the only place allowed to turn the routing on. See ShadowTechnique.h.
        //
        // Call it before anything only rays read is extracted: a request makes an
        // armed shadow tier a consumer of the frame (RayTracing::Demand, #2167).
        static void SetRayTracedShadowLightRequests(std::span<const RayTracedShadowLightRequest> requests);

        // This frame's grooms (issue #1246). Published by Scene, which is the
        // only place that holds the component AND the resolved GroomAsset;
        // GroomRenderPass decides what each one actually gets, because it is
        // the only place that knows what the frame resolved. Same
        // producer/transport/consumer split as the ray-traced shadow
        // candidates above, and for the same reason.
        static void SetGroomStrandRequests(std::span<const GroomStrandRequest> requests);
        static void SetGroomStrandRequests(TArray64<GroomStrandRequest>&& requests) noexcept;
        // Cleared at BeginScene, so an empty list means "no groom was
        // submitted this frame", never "last frame's is still here".
        [[nodiscard]] static const TArray64<GroomStrandRequest>& GetGroomStrandRequests()
        {
            return s_Data.Frame.GroomStrandRequests;
        }
        // Hands `storage` a root-transform ALLOCATION from the frame before
        // (#1533 E1), when it has none big enough and one is pooled. BeginScene
        // keeps the drawn frame's arrays instead of freeing them: a bound coat's
        // array is one record per strand (~18 MB for the showcase dog), and the
        // producer swaps it into its request, so without the pool every frame
        // allocated it afresh and paid for every page of it. Contents are NOT
        // carried -- EvaluateGroomRootTransforms rewrites every record -- so
        // which groom an array came from does not matter.
        static void TakePooledGroomRootTransforms(TArray<GroomRootTransform>& storage, u32 needed) noexcept;
        // When a bound coat's self-shadow volume is rebaked from its drawn pose
        // (issue #1426). Held here and handed to GroomRenderPass every frame
        // with its frame state, so it survives a pipeline rebuild. A budget, not
        // an authored look -- which is why it is not a component field.
        static void SetGroomCoatRebakePolicy(const GroomCoatShadow::CoatRebakePolicy& policy) noexcept
        {
            s_Data.GroomCoatRebakePolicy = GroomCoatShadow::SanitizeCoatRebakePolicy(policy);
        }
        [[nodiscard]] static const GroomCoatShadow::CoatRebakePolicy& GetGroomCoatRebakePolicy() noexcept
        {
            return s_Data.GroomCoatRebakePolicy;
        }

        // A scene's request for a temporal resolve (issue #1429). Scene calls it
        // BEFORE BeginScene, every frame, with the number of grooms it holds on
        // GroomCompositionMode::StochasticAlpha: that mode is refused without a
        // resolve, and its fallback draws no sub-pixel hair, so without this the
        // coat renders bald until someone ticks TAA by hand.
        //
        // Consumed by the next BeginScene, which is where the jitter for the
        // frame is decided — so a frame that did not ask (a thumbnail, a capture
        // with no Scene, a scene whose last stochastic groom was deleted) runs
        // exactly the user's setting. Nothing is written to the scene file, so
        // the request cannot go stale.
        static void RequestSceneTemporalResolve(u32 stochasticGrooms) noexcept
        {
            s_Data.Frame.PendingSceneTemporalResolveGrooms = stochasticGrooms;
        }
        // What THIS frame's scene asked for, latched at BeginScene. Non-zero
        // with the user's TAAEnabled off means TAA is running on the scene's
        // behalf — the editor says so next to the TAA checkbox.
        [[nodiscard]] static u32 GetSceneTemporalResolveGrooms() noexcept
        {
            return s_Data.Frame.SceneTemporalResolveGrooms;
        }
        // Whether engine TAA is wanted this frame: the user's setting OR an
        // honoured scene request, latched at BeginScene. Every pipeline site that
        // used to read PostProcess.TAAEnabled reads this, so the jitter, the
        // resolved velocity, the TAA pass and the groom's composition decision
        // cannot disagree about whether a resolve runs. FSR2 still subsumes it:
        // gate a pass on TemporalUpscalePolicy::ShouldRunEngineTAA(this, ...).
        [[nodiscard]] static bool IsEngineTAAWanted() noexcept
        {
            return s_Data.Frame.EngineTAAWanted;
        }
        // Whether FSR2 owns this frame (see TemporalUpscaleActive). Exposed so a
        // caller explaining the resolve can tell "engine TAA runs" from "FSR2
        // runs instead", which IsEngineTAAWanted alone cannot.
        [[nodiscard]] static bool IsTemporalUpscaleActive() noexcept
        {
            return s_Data.View.TemporalUpscaleActive;
        }
        // The engine-wide stochastic frame counter (#706), for a draw that folds
        // it into a per-pixel pattern a temporal resolve accumulates. Whether to
        // sample with it is the caller's decision (see the foliage dither in
        // CommandDispatch::DrawFoliageLayer, which freezes it without a resolve).
        [[nodiscard]] static u32 GetStochasticFrameIndex() noexcept
        {
            return s_Data.Clock.StochasticFrameIndex;
        }
        // What reconstructed the LAST PREPARED frame and, when a temporal request
        // fell back, why. Latched beside TemporalUpscaleActive from the same
        // inputs, so a caller reporting "resolved" reads the pipeline's answer
        // rather than re-deriving it. Stale until a frame has been prepared
        // since the setting changed.
        struct UpscaleResolutionState
        {
            TemporalUpscalePolicy::Resolution Result;
            TemporalUpscalerStatus UpscalerStatus = TemporalUpscalerStatus::NotConfigured;
            u32 SceneSampleCount = 1u;
            // The request this was resolved FROM. A reader compares these with
            // the live settings: a mismatch means no frame has been prepared
            // since the change, so Result answers an older question.
            UpscaleMode Mode = UpscaleMode::Off;
            UpscalerTechnique Technique = UpscalerTechnique::Spatial;
            RenderingPath Path = RenderingPath::Forward;
            u32 DeferredMSAASampleCount = 1u; // the setting, which on Deferred IS the sample count
            bool Latched = false;             // false until the first PrepareFrame
        };
        [[nodiscard]] static const UpscaleResolutionState& GetUpscaleResolution() noexcept
        {
            return s_Data.View.UpscaleResolution;
        }

        // --- Memory admission (issue #1343) ---------------------------------
        // Requested against realized quality under the device's memory budget,
        // and why: the record every surface that reports quality reads. The
        // settings accessors above return the REQUEST; what a frame actually
        // rendered with is here.
        [[nodiscard]] static const MemoryAdmissionSnapshot& GetMemoryAdmission();
        // The pressure-injection seam: a budget that replaces whatever the
        // device reports (nullopt gives the device's back). Tests and
        // olo_memory_budget_set drive admission through it.
        static void SetMemoryBudgetOverride(std::optional<u64> bytes);
        [[nodiscard]] static std::optional<u64> GetMemoryBudgetOverride();
        static void SetMemoryAdmissionPolicy(const MemoryAdmissionPolicy& policy);
        [[nodiscard]] static const MemoryAdmissionPolicy& GetMemoryAdmissionPolicy();
        // Forget the governor's level, clocks and counters. The override and
        // the policy stay, and so does what each view's resources were built for.
        static void ResetMemoryAdmission();
        // RendererMemoryTracker's admission reporter (RendererMemoryOwners installs it).
        [[nodiscard]] static bool ReportMemoryAdmission(MemoryAdmissionSnapshot& out);
        // Price both the peak overlap and the steady state of a renderer
        // allocation whose existing storage retires after the replacement.
        [[nodiscard]] static bool CanAllocateReplacement(u64 newBytes, u64 retiringBytes, u64 stagingBytes);
        // Texture hot reload under the budget (#1764). Replace `texture`'s contents with
        // `image` now when the replacement fits; otherwise queue it, charge it to the
        // governor so it makes room, keep the old contents on screen, and upload on the
        // first frame it fits (or at the floor, where nothing more can be given back).
        // Returns true when applied or queued. An invalid image cancels the
        // previous pending replacement for this texture and returns false.
        static bool ReplaceTextureContents(Ref<Texture2D> texture, Texture2D::DecodedImage image);
        // Reloads waiting for room, and how many were applied late or at the floor.
        struct DeferredReloadStats
        {
            u32 Pending = 0;
            u64 PendingNewBytes = 0;
            u64 AppliedImmediately = 0;
            u64 AppliedDeferred = 0;
            u64 AppliedAtFloor = 0;
        };
        [[nodiscard]] static DeferredReloadStats GetDeferredReloadStats();
        // Cleared at BeginScene, so an empty list means "no light asked this
        // frame", never "the last frame's list is still here".
        [[nodiscard]] static std::span<const RayTracedShadowLightRequest> GetRayTracedShadowLightRequests()
        {
            return { s_Data.Frame.RayTracedShadowLightRequests.GetData(), static_cast<sizet>(s_Data.Frame.RayTracedShadowLightRequests.Num()) };
        }

        // Upload multi-light UBO data for the current frame (partial: only header + activeLightCount lights)
        static void UploadMultiLightUBO(const UBOStructures::MultiLightUBO& data, i32 activeLightCount);

        // Upload light probe volume parameters and SH coefficient data
        static void UploadLightProbeData(const ShaderBindingLayout::LightProbeVolumeUBO& uboData,
                                         const void* shData, u32 shDataSize);

        // Upload the scene lightmap parameters (UBO_LIGHTMAP) and publish the
        // atlas at TEX_LIGHTMAP (issue #439). The atlas is a Texture2DArray with
        // one layer per page since issue #868. A null atlas publishes the 1x1x1
        // white placeholder array — the sampler stays valid but uboData.Enabled
        // must be 0 then, which is the caller's staleness/absence kill switch.
        static void UploadLightmapData(const ShaderBindingLayout::LightmapUBO& uboData,
                                       const Ref<Texture2DArray>& atlas);

        // Set global IBL textures from the scene's EnvironmentMap.
        // These are used as fallbacks when individual materials don't have IBL configured.
        // Takes BOTH currencies for the three graph-imported maps, from the one
        // call site that has the Ref<Texture> in hand — deriving one from the
        // other later is impossible in Renderer/ (native -> handle is not
        // recoverable, and handle -> native may only happen in Platform/).
        // One currency. The native trio this used to carry alongside the
        // identities existed only so RenderPipeline could ImportTexture() the
        // maps into the frame graph; ImportTextureHandle does that now
        // (issue #691).
        static void SetGlobalIBL(RHI::ResourceHandle irradianceMap, RHI::ResourceHandle prefilterMap,
                                 RHI::ResourceHandle brdfLutMap, RHI::ResourceHandle environmentMap,
                                 f32 iblIntensity = 1.0f);
        static void ClearGlobalIBL();
        // Replace only the diffuse irradiance source (+ intensity), keeping
        // the sky's prefilter / BRDF LUT / environment intact. The dominant
        // reflection probe's diffuse override (issue #705): its specular half
        // moved to the per-pixel probe arrays, and overriding the prefilter
        // map too would turn the probe-miss sky fallback into the dominant
        // probe's own radiance.
        static void OverrideGlobalIrradiance(RHI::ResourceHandle irradianceMap, f32 iblIntensity);
        // Identity forms — what the command layer's bind cache consumes.
        [[nodiscard]] static RHI::ResourceHandle GetGlobalIrradianceMapHandle()
        {
            return s_Data.Scene.GlobalIrradianceMapID;
        }
        [[nodiscard]] static RHI::ResourceHandle GetGlobalPrefilterMapHandle()
        {
            return s_Data.Scene.GlobalPrefilterMapID;
        }
        [[nodiscard]] static RHI::ResourceHandle GetGlobalBRDFLutMapHandle()
        {
            return s_Data.Scene.GlobalBRDFLutMapID;
        }
        [[nodiscard]] static RHI::ResourceHandle GetGlobalEnvironmentMapHandle()
        {
            return s_Data.Scene.GlobalEnvironmentMapID;
        }

        // Native forms — what RenderPipeline's graph IMPORT consumes, and only
        // that. These cannot migrate with the rest: DeferredLightingPass reads
        // the imported IBL resources back through context.ResolveTexture, which
        // answers 0 for anything imported by handle (see
        // docs/agent-rules/rhi-abstraction-boundary.md). Moving the import
        // without moving that reader would silently drop IBL from the deferred
        // path — lit scene, no ambient, no error.
        // Nearest wavy water-surface depth captured by WaterRenderPass this frame
        // (0 when no water rendered). Consumed by the underwater-fog stage in the
        // ToneMap pass to find the per-pixel water boundary. See §7.2.
        static void SetWaterSurfaceDepthTextureID(RHI::ResourceHandle id)
        {
            s_Data.Frame.WaterSurfaceDepthTextureID = id;
        }
        [[nodiscard]] static RHI::ResourceHandle GetWaterSurfaceDepthTextureID()
        {
            return s_Data.Frame.WaterSurfaceDepthTextureID;
        }
        // Planar-reflection colour texture published by PlanarReflectionRenderPass
        // each frame (0 when reflection is disabled / unavailable). Sampled by
        // WaterRenderPass at TEX_WATER_PLANAR_REFLECTION.
        static void SetPlanarReflectionTextureID(RHI::ResourceHandle id)
        {
            s_Data.Frame.PlanarReflectionTextureID = id;
        }
        [[nodiscard]] static RHI::ResourceHandle GetPlanarReflectionTextureID()
        {
            return s_Data.Frame.PlanarReflectionTextureID;
        }
        // Per-frame planar-reflection state, pushed from Scene.cpp during water
        // submission and forwarded to PlanarReflectionRenderPass at EndScene.
        // `plane` is the world-space reflection plane vec4(n.xyz, d); `enabled`
        // is the combined gate (a reflective water surface exists AND the active
        // path supports the replay).
        static void SetPlanarReflectionState(const glm::vec4& plane, bool enabled, f32 intensity, f32 distortion)
        {
            s_Data.Frame.PlanarReflectionPlane = plane;
            s_Data.Frame.PlanarReflectionEnabled = enabled;
            s_Data.Frame.PlanarReflectionIntensity = intensity;
            s_Data.Frame.PlanarReflectionDistortion = distortion;
        }
        [[nodiscard]] static f32 GetGlobalIBLIntensity()
        {
            return s_Data.Scene.GlobalIBLIntensity;
        }

        // AssetHandle -> the three-bit slot the G-Buffer names a skin profile by
        // (issue #1231). One table per renderer so the G-Buffer writer, the
        // deferred lighting pass and the editor's profile-id debug view cannot
        // disagree about what a slot means. Reset by Renderer3D::Shutdown and by
        // a scene load — see SkinProfileTable.h for why slots are sticky.
        [[nodiscard]] static SkinProfileTable& GetSkinProfileTable()
        {
            return s_Data.SkinProfiles;
        }

        // The SECOND tenant of that same three-bit G-Buffer field (issue
        // #1234): a leaf material -> slot, read only under
        // MaterialKind::Foliage exactly as the skin table above is read only
        // under MaterialKind::Skin. A pixel has one kind, so the two can never
        // both claim a pixel's slot bits. Reset alongside the skin table, for
        // the same reason.
        [[nodiscard]] static FoliageLeafProfileTable& GetFoliageLeafProfileTable()
        {
            return s_Data.FoliageLeafProfiles;
        }

        // (The ephemeral MCP sun-direction override from #316 was
        // retired by issue #633: olo_scene_set_time_of_day / set_sun_angle now
        // write the scene's TimeOfDayComponent — a real, serialized clock —
        // and TimeOfDaySystem drives the directional light + sky from it.)

        // Culling methods
        static void EnableFrustumCulling(bool enable);
        static bool IsFrustumCullingEnabled();
        static void EnableDynamicCulling(bool enable);
        static bool IsDynamicCullingEnabled();
        static const Frustum& GetViewFrustum();
        static bool IsVisibleInFrustum(const Ref<Mesh>& mesh, const glm::mat4& transform);
        static bool IsVisibleInFrustum(const BoundingSphere& sphere);
        static bool IsVisibleInFrustum(const BoundingBox& box);

        // ---- Observer camera / frozen culling camera (issue #726) ----------
        //
        // THE ONE RULE: everything that DECIDES WHAT IS DRAWN reads the
        // *culling* camera; everything that decides HOW IT LOOKS ON SCREEN
        // reads the *render* camera. They are the same matrices until the
        // freeze is toggled on, at which point the culling camera stops
        // following the render camera and the viewport becomes a free-flying
        // observer looking at the frozen cut from outside.
        //
        // The property that makes this a diagnostic instead of a curiosity:
        // anything the frozen camera culled STAYS culled, so it is visibly
        // missing when you fly around it. Every site that quietly reads "the
        // camera" without saying which one is therefore a latent lie — the
        // enumeration of what is frozen and what deliberately is not lives in
        // docs/agent-rules/observer-camera.md.
        static void SetCullingCameraFrozen(bool frozen);
        [[nodiscard]] static bool IsCullingCameraFrozen();
        // World-space culling camera. Equal to the render camera's matrices
        // while unfrozen; pinned to the freeze-time values while frozen.
        [[nodiscard]] static const glm::mat4& GetCullViewMatrix();
        [[nodiscard]] static const glm::mat4& GetCullProjectionMatrix();
        [[nodiscard]] static const glm::mat4& GetCullViewProjectionMatrix();
        [[nodiscard]] static const glm::vec3& GetCullViewPosition();
        // Mesh-LOD selection inputs for this frame, derived in PrepareFrame from
        // the culling camera. Exposed so Scene can resolve the ANIMATED surface's
        // level at the frame boundary, ahead of the deformation pass that has to
        // write to whichever mesh the renderer will draw (#1227).
        [[nodiscard]] static const LODViewParams& GetLODViewParams();
        // How many pixels something one metre tall covers one metre in front of the culling
        // camera. 0 for an orthographic view, where that does not depend on the distance.
        [[nodiscard]] static f32 GetCullPixelScale();
        [[nodiscard]] static f32 GetCullNearClip();
        [[nodiscard]] static f32 GetCullFarClip();
        // Render-origin-relative forms, for the GPU cull dispatches (which read
        // render-relative instance transforms). Valid from PrepareFrame onward.
        [[nodiscard]] static const glm::mat4& GetCullViewProjectionRelative();
        [[nodiscard]] static const glm::vec3& GetCullViewPositionRelative();
        // x = |cull projection[1][1]|, y = cull near-plane distance.
        [[nodiscard]] static const glm::vec2& GetCullProjParams();
        // The eight world-space corners of a view-projection's frustum, indexed
        // by the ShaderDebugDrawBox corner convention (bit0 = +x, bit1 = +y,
        // bit2 = +z in NDC) so the debug-draw expansion recovers the 12 edges as
        // "every pair differing in exactly one bit". Unprojects the GL-convention
        // NDC cube through inverse(viewProjection), so it is exact for
        // perspective and orthographic alike rather than re-deriving from a
        // fov/aspect the projection may not have come from.
        [[nodiscard]] static std::array<glm::vec3, 8> ComputeFrustumCorners(const glm::mat4& viewProjection);
        // Draw a view-projection's frustum as a wireframe box through the
        // shader-debug-draw channel (issue #725). Requires
        // RendererSettings::ShaderDebugDrawEnabled — the pass that consumes the
        // channel is not declared otherwise.
        static void DrawFrustumWireframe(const glm::mat4& viewProjection,
                                         const glm::vec3& color = glm::vec3(1.0f, 0.85f, 0.2f));

        // Debug culling methods
        static void SetForceDisableCulling(bool disable);
        static bool IsForceDisableCulling();

        // Depth prepass control
        static void EnableDepthPrepass(bool enable);
        static bool IsDepthPrepassEnabled();
        // Session-scoped A/B lever for issue #722. Disabling this leaves the
        // depth prepass itself unchanged and selects the fixed-grid cull, so
        // image/performance comparisons isolate culling rather than raster state.
        static void EnableDepthAwareClusterCulling(bool enable);
        static bool IsDepthAwareClusterCullingEnabled();
        // The depth-prepass value ApplyRendererSettings derives from the current
        // RendererSettings (the "auto" state): the user toggle OR'd with the
        // paths that require the prepass depth for tile culling (Forward+,
        // Deferred, Forward with auto-switch). Exposed so the MCP depthprepass
        // lever's 'auto' token resolves through the same single derivation.
        static bool ComputeSettingsDerivedDepthPrepass();

        // Occlusion culling control (legacy CPU hardware-query path).
        static void EnableOcclusionCulling(bool enable);
        static bool IsOcclusionCullingEnabled();

        // GPU Hi-Z occlusion culling for instanced static geometry (#431).
        // Independent of the legacy query path above: this drives the compute
        // cull's HZB occlusion test against the previous frame's retained depth
        // pyramid. Off by default. SetHZBOcclusionDepthBias tunes the device-Z
        // slack (larger = more conservative, fewer false culls).
        static void EnableHZBOcclusionCulling(bool enable);
        static bool IsHZBOcclusionCullingEnabled();
        static void SetHZBOcclusionDepthBias(f32 bias);

        // Forward+ light culling control
        static TiledForwardPlus& GetForwardPlus()
        {
            return *s_Data.ForwardPlus;
        }
        // Distance-impostor reflection probe arrays (issue #705)
        static ReflectionProbeArray& GetReflectionProbes()
        {
            return s_Data.ReflectionProbes;
        }
        static bool IsForwardPlusActive()
        {
            return s_Data.ForwardPlus->IsActive();
        }
        static Ref<VertexArray> GetFullscreenQuadVAO()
        {
            return s_Data.FullscreenQuadVAO;
        }
        static Ref<Shader> GetForwardPlusDebugShader()
        {
            return s_Data.ForwardPlusDebugShader;
        }
        static const glm::mat4& GetViewMatrix()
        {
            return s_Data.View.ViewMatrix;
        }
        static const glm::mat4& GetProjectionMatrix()
        {
            return s_Data.View.ProjectionMatrix;
        }

        // Per-frame camera-relative render origin (issue #429). Every world
        // position/matrix is uploaded to the GPU relative to this point so the
        // GPU works with small coordinates far from the world origin. It is the
        // camera position snapped to a coarse grid (see ComputeRenderOrigin),
        // so it is exactly (0,0,0) within the first cell — making the whole
        // feature a no-op near origin — and only changes on cell crossings.
        // Shadow passes, light uploads, decals, etc. read this to stay in the
        // same relative space as the main camera. Set once per frame in
        // RenderPipeline::PrepareFrame.
        static const glm::vec3& GetPreviousViewPosition()
        {
            return s_Data.View.HasPreviousViewPosition ? s_Data.View.PreviousViewPos : s_Data.View.ViewPos;
        }

        static const glm::vec3& GetRenderOrigin()
        {
            return s_Data.View.RenderOrigin;
        }

        // Debug / bisect lever for camera-relative rendering (issue #429). When
        // disabled, the render origin is forced to (0,0,0) every frame, which
        // makes every origin-relative upload site fall back to the exact
        // pre-#429 world-space behaviour (large coordinates jitter far from
        // origin). Default on. Mirrors OLO_GAMEPLAY_SCHEDULER_SEQUENTIAL: it
        // exists to A/B the feature (e.g. capture before/after visual evidence)
        // and to isolate a regression, not as a user-facing setting.
        static void SetCameraRelativeEnabled(bool enabled)
        {
            s_Data.CameraRelativeEnabled = enabled;
        }
        static bool IsCameraRelativeEnabled()
        {
            return s_Data.CameraRelativeEnabled;
        }

        // Global renderer settings (rendering path, culling, debug overlays)
        static RendererSettings& GetRendererSettings()
        {
            return s_Data.Settings;
        }
        static void ApplyRendererSettings();
        // Force the next frame to repopulate the render blackboard and rerun
        // every pass Setup callback even when its computed fingerprint matches
        // the previous frame. Call this after an external settings write changes
        // which per-frame resources or passes are declared.
        static void RequestRenderGraphRebuild();

        // Statistics and debug methods
        static Statistics& GetStats();
        static void ResetStats();

        // Global resource management for scene-wide resources
        static ShaderResourceRegistry& GetGlobalResourceRegistry()
        {
            return s_Data.GlobalResourceRegistry;
        }
        template<typename T>
        static bool SetGlobalResource(const std::string& name, const Ref<T>& resource)
        {
            return s_Data.GlobalResourceRegistry.SetResource(name, resource);
        }

        static bool IsShadowPassAvailable();

        // Window resize handling
        static void OnWindowResize(u32 width, u32 height);

        // How the render-graph declaration cache has behaved since the last
        // reset (issue #1333): compiles, cache hits, redundant compiles, and
        // under OLO_RG_VERIFY_DECLARATION_CACHE the stale-cache detections.
        [[nodiscard]] static FrameGraphDeclarationStats GetFrameGraphDeclarationStats();
        static void ResetFrameGraphDeclarationStats();

        static Ref<Framebuffer> ResolveFrameGraphFramebuffer(std::string_view resourceName)
        {
            if (!s_Data.RGraph)
            {
                return nullptr;
            }

            return s_Data.RGraph->ResolveFramebuffer(s_Data.RGraph->GetFramebufferHandle(resourceName));
        }

        static u32 ResolveFrameGraphTexture(std::string_view resourceName)
        {
            if (!s_Data.RGraph)
            {
                return 0;
            }

            return s_Data.RGraph->ResolveTexture(s_Data.RGraph->GetTextureHandle(resourceName));
        }

        // Identity sibling of the above (issue #691). NOT interchangeable
        // with it: `textureID` and `identity` are ALTERNATIVES on a
        // PhysicalTexture, so a resource imported through ImportTextureHandle
        // has an identity and NO native id — ResolveTexture answers 0 for it —
        // while a natively-imported one is the other way round. A caller that
        // wants "whichever this resource happens to carry" must try both; the
        // MCP diagnostics do exactly that, and must, or migrating an import
        // silently deletes the resource from olo_render_capture_target.
        static RHI::ResourceHandle ResolveFrameGraphTextureHandle(std::string_view resourceName)
        {
            if (!s_Data.RGraph)
            {
                return RHI::NullResource;
            }

            return s_Data.RGraph->ResolveTextureHandle(s_Data.RGraph->GetTextureHandle(resourceName));
        }

        // Dynamic Resolution Scaling.
        // scale is clamped to [0.25, 1.0]; use 1.0 to disable DRS.
        // The render graph forwards the scale to all registered render passes
        // via ApplyRenderViewport, and the DRS UBO (binding 33) is updated
        // each frame during `RenderPipeline::PrepareFrame(...)` so shaders can
        // clamp screen-space UVs.
        static void SetRenderScale(f32 scale);
        static f32 GetRenderScale()
        {
            return s_Data.RGraph ? s_Data.RGraph->GetRenderScale() : 1.0f;
        }

        // Driver-advertised max MSAA samples (min of colour/depth texture
        // caps). Zero until Renderer3D::Init has queried the GL limits.
        // The editor settings panel uses this to disable combo entries
        // the GPU can't support.
        static u32 GetMaxMSAASamples()
        {
            if (s_Data.MaxMSAASamplesColor == 0 || s_Data.MaxMSAASamplesDepth == 0)
                return 0;
            return std::min(s_Data.MaxMSAASamplesColor, s_Data.MaxMSAASamplesDepth);
        }

        static void SetParticleRenderCallback(RenderCallback callback);
        // Inside the particle render callback: the depth a soft-particle fade
        // samples, or NullResource on the frame a system first asks
        // (ParticleRenderPass::AcquireSceneDepth).
        static RHI::ResourceHandle AcquireSoftParticleDepth();

        /// Queue one fluid domain's screen-space draw for this frame (issue
        /// #630). Consumed by FluidIntermediatesPass/FluidCompositePass; the
        /// list clears every frame like the particle render callback.
        static void SubmitFluidDraw(const FluidRenderData& draw);

        static void SetUICompositeRenderCallback(RenderCallback callback);

        static void SetSelectionOutlineEnabled(bool enabled)
        {
            s_Data.EnableSelectionOutline = enabled;
        }

        static void SetSelectionOutlineEntityIDs(std::span<const i32> ids);

        static bool IsSelectionOutlineEnabled()
        {
            return s_Data.EnableSelectionOutline;
        }

        static ShadowMap& GetShadowMap()
        {
            return *s_Data.Shadow;
        }

        static void AddMeshShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                        RHI::ResourceHandle shadowVaoID = {}, const BoundingBox& worldBounds = NoBounds,
                                        bool twoSided = false, u8 cascadeMask = 0xFFu, bool deforming = false, u32 drawLink = GPUSceneDrawLinkNone,
                                        bool cascadesOnly = false);

        static void AddSkinnedShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 baseIndex, const glm::mat4& transform,
                                           u32 boneBufferOffset, u32 boneCount, const BoundingBox& worldBounds = NoBounds,
                                           u8 cascadeMask = 0xFFu, u32 drawLink = GPUSceneDrawLinkNone);

        // A crowd batch's guests as one GPU-culled caster (#2085): the shadow
        // pass culls them per view on the GPU, so no guest enters the CPU
        // mesh caster list. `worldBounds` bounds every guest's posed envelope;
        // `key` names the batch across frames; `cascadeMask` limits its CSM
        // cascades (bit i = cascade i, #2086), the atlas and VSM ignore it.
        static void AddCrowdShadowCaster(const Ref<CrowdShadowCaster>& caster, const BoundingBox& worldBounds, u64 key,
                                         u8 cascadeMask = 0xFFu);
        // Crowd casters the shadow pass was handed last frame (#2085).
        [[nodiscard]] static u32 GetCrowdShadowCasterCountLastFrame();

        static void AddTerrainShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, u32 patchVertexCount,
                                           const glm::mat4& transform, RHI::ResourceHandle heightmapTextureID,
                                           const ShaderBindingLayout::TerrainUBO& terrainUBO,
                                           const ShadowCasterFootprint& footprint = {},
                                           RHI::ResourceHandle splatmapTextureID = {}, RHI::ResourceHandle splatmap1TextureID = {});
        // Terrain casters the last rendered frame's shadow pass was handed
        // (ShadowRenderPass::GetTerrainCasterCountLastFrame); 0 with no pass.
        [[nodiscard]] static u32 GetTerrainShadowCasterCountLastFrame();
        // What the cached directional cascades did in the last frame the active
        // view's shadow pass executed (#2091; ShadowRenderPass::GetCascadeCacheStats).
        // All zero with no pass.
        [[nodiscard]] static CascadeShadowCache::Stats GetCascadeCacheStats();

        // instanceCount > 0 selects the packed-quad depth shader + instanced
        // draw (issue #727); 0 keeps the marching-cubes triangle-soup path.
        static void AddVoxelShadowCaster(RHI::ResourceHandle vaoID, u32 indexCount, const glm::mat4& transform,
                                         u32 instanceCount = 0, const ShadowCasterFootprint& footprint = {});

        static void AddFoliageShadowCaster(FoliageRenderer* renderer, const Ref<Shader>& depthShader, f32 time);

        // --- Realtime DDGI (#632) ---
        // Scene-side per-frame submission for the active Realtime/Hybrid
        // LightProbeVolumeComponent (called from ProcessScene3DSharedLogic's
        // probe block, before the mesh traversal). No-op when the DDGI pass
        // doesn't exist (renderer not initialized for 3D).
        static void SubmitDDGIVolume(const DDGIVolumeDesc& desc);
        // True while the DDGI pass wants capture geometry this frame — the
        // mesh submission sites gate their AddDDGICaster calls on this so the
        // caster list costs nothing when DDGI is idle.
        [[nodiscard]] static bool IsDDGICollectingCasters();
        static void AddDDGICaster(const DDGIMeshCaster& caster);
        // Something samples the sun's cascades outside the camera's view this
        // frame: a realtime probe volume, or a planar water mirror.
        [[nodiscard]] static bool HasOffscreenShadowReceivers();
        // The view depth up to which the fog's light shafts sample the sun's cascades, the last
        // one beyond its own split too. 0: there are none.
        [[nodiscard]] static f32 GetLightShaftReach();
        // The pass itself, for the editor debug viz + MCP capture accessors
        // (may be null before Init / after Shutdown).
        [[nodiscard]] static DDGIProbeUpdatePass* GetDDGIPass();
        // The ray-traced shadow pass (issue #1056), for the renderer settings
        // panel's fallback counters. Null before Init / after Shutdown, and the
        // panel MUST handle that: on a machine without ray tracing the pass
        // still exists, but before Init there is no pipeline at all.
        [[nodiscard]] static RayTracedShadowPass* GetRayTracedShadowPass();
        // The groom strand pass (issue #1246), for the Groom inspector's
        // "Active: <mode> - <reason>" line. Same null contract as above: the
        // panel must handle a null return, because before Init there is no
        // pipeline at all. Const because the panel only ASKS the seam what it
        // would decide — a panel that could set pass state would be a second
        // place the technique gets chosen.
        [[nodiscard]] static GroomRenderPass* GetGroomRenderPass();
        // The strand-cache budget (#1431). Returns the budget it replaced, or 0
        // with no pipeline, so a caller that shrinks it can put it back.
        static u64 SetGroomCacheBudgetBytes(u64 bytes);
        // The ray-query reflection tier (issue #1057), for the post-process
        // panel's fallback and ray counters. Same null contract as above —
        // and the same reason the counters exist at all: both of this slice's
        // quality limits are invisible in a still frame, so a number is the
        // only way a user learns about them without reading the source.
        [[nodiscard]] static RayTracedReflectionPass* GetRayTracedReflectionPass();
        // The GPU reference path tracer (issue #1055), for the panel's
        // fallback reason, sample count and ray counters. Same null contract.
        [[nodiscard]] static GpuPathTracerPass* GetGpuPathTracerPass();
        // ReSTIR DI (issue #1140), for the panel's fallback reason, the measured
        // engagement inputs and the reservoir counters. Same null contract — and
        // the same reason the counters exist at all: a resampled estimator's
        // limits are invisible in a still frame, so a number is the only way a
        // user learns about them without reading the source.
        [[nodiscard]] static ReSTIRDIPass* GetReSTIRDIPass();
        // ReSTIR GI (#1169). Null until the pipeline exists, and inert on a
        // device with no ray tracing - the shaders are never created there.
        [[nodiscard]] static ReSTIRGIPass* GetReSTIRGIPass();
        [[nodiscard("Inspect the PT pass state")]] static ReSTIRPTPass* GetReSTIRPTPass();

        // Auxiliary mesh-caster sink (issue #705). While set, the scene's
        // SubmitDDGICasterIfCollecting sites ALSO append to this vector, so a
        // bake path (ReflectionProbeBaker's distance capture) can borrow the
        // DDGI caster enumeration for one RenderScene3D without a DDGI volume
        // being active. Caller owns the vector and MUST clear the sink
        // (nullptr) before it goes out of scope.
        static void SetAuxCasterSink(TArray<DDGIMeshCaster>* sink);

        // Depth-prepass shader swap: while the scene depth prepass is active,
        // CommandDispatch binds these minimal depth-only programs in place of
        // the full PBR forward / G-Buffer shaders so covered fragments never
        // run the expensive lighting fragment shader. Returned as one renderer-
        // ID snapshot (taken per prepass activation) so the per-draw resolve is
        // a handful of integer compares. IDs are 0 while shaders are unloaded,
        // which disables the swap safely.
        // Identities, not driver names (issue #691): these are
        // compared against PODMaterialData::shaderRendererID to decide whether a
        // material's program may be swapped for the depth-only one, and that
        // field is an identity now. Comparing programs by GL name across a
        // shader HOT-RELOAD is also unsound — a relinked program can be handed
        // the name a different program just freed.
        struct DepthPrepassShaderIDs
        {
            // Standard mesh programs eligible for the swap
            RHI::ResourceHandle PBRStatic{};
            RHI::ResourceHandle PBRSkinned{};
            RHI::ResourceHandle GBufferStatic{};
            RHI::ResourceHandle GBufferSkinned{};
            // Replacement depth-only programs (DepthPrepass*.glsl)
            RHI::ResourceHandle DepthStatic{};
            RHI::ResourceHandle DepthSkinned{};
            RHI::ResourceHandle DepthMaskStatic{};
            RHI::ResourceHandle DepthMaskSkinned{};
            // Depth + view-normal programs (DepthNormalPrepass*.glsl) for the
            // FORWARD prepass while screen-space AO is live (issue #1452). Only
            // the forward PBR programs swap to these; the G-Buffer ones keep the
            // depth-only swap, whose attachment 2 is the emissive/flags RT.
            RHI::ResourceHandle DepthNormalStatic{};
            RHI::ResourceHandle DepthNormalSkinned{};
            RHI::ResourceHandle DepthNormalMaskStatic{};
            RHI::ResourceHandle DepthNormalMaskSkinned{};
            // The forward foliage programs and the impostor's depth +
            // view-normal prepass twin (issue #1474). The instanced program is
            // its own prepass (#1840; CommandDispatch::DrawFoliageLayer).
            RHI::ResourceHandle FoliageInstance{};
            RHI::ResourceHandle FoliageImpostor{};
            RHI::ResourceHandle FoliageImpostorDepthNormal{};
        };
        static DepthPrepassShaderIDs GetDepthPrepassShaderIDs()
        {
            DepthPrepassShaderIDs ids;
            if (s_Data.PBRMultiLightShader)
                ids.PBRStatic = s_Data.PBRMultiLightShader->GetRHIHandle();
            if (s_Data.PBRMultiLightSkinnedShader)
                ids.PBRSkinned = s_Data.PBRMultiLightSkinnedShader->GetRHIHandle();
            if (s_Data.PBRGBufferShader)
                ids.GBufferStatic = s_Data.PBRGBufferShader->GetRHIHandle();
            if (s_Data.PBRGBufferSkinnedShader)
                ids.GBufferSkinned = s_Data.PBRGBufferSkinnedShader->GetRHIHandle();
            if (s_Data.DepthPrepassShader)
                ids.DepthStatic = s_Data.DepthPrepassShader->GetRHIHandle();
            if (s_Data.DepthPrepassSkinnedShader)
                ids.DepthSkinned = s_Data.DepthPrepassSkinnedShader->GetRHIHandle();
            if (s_Data.DepthPrepassMaskShader)
                ids.DepthMaskStatic = s_Data.DepthPrepassMaskShader->GetRHIHandle();
            if (s_Data.DepthPrepassMaskSkinnedShader)
                ids.DepthMaskSkinned = s_Data.DepthPrepassMaskSkinnedShader->GetRHIHandle();
            if (s_Data.DepthNormalPrepassShader)
                ids.DepthNormalStatic = s_Data.DepthNormalPrepassShader->GetRHIHandle();
            if (s_Data.DepthNormalPrepassSkinnedShader)
                ids.DepthNormalSkinned = s_Data.DepthNormalPrepassSkinnedShader->GetRHIHandle();
            if (s_Data.DepthNormalPrepassMaskShader)
                ids.DepthNormalMaskStatic = s_Data.DepthNormalPrepassMaskShader->GetRHIHandle();
            if (s_Data.DepthNormalPrepassMaskSkinnedShader)
                ids.DepthNormalMaskSkinned = s_Data.DepthNormalPrepassMaskSkinnedShader->GetRHIHandle();
            if (s_Data.FoliageShader)
                ids.FoliageInstance = s_Data.FoliageShader->GetRHIHandle();
            if (s_Data.FoliageImpostorShader)
                ids.FoliageImpostor = s_Data.FoliageImpostorShader->GetRHIHandle();
            if (s_Data.FoliageImpostorDepthNormalShader)
                ids.FoliageImpostorDepthNormal = s_Data.FoliageImpostorDepthNormalShader->GetRHIHandle();
            return ids;
        }

        // Depth-only water program for the surface-depth capture
        // (Water_Depth.glsl). Snapshot per capture in
        // CommandDispatch::SetWaterDepthCaptureActive so shader hot-reloads
        // are picked up — same rationale as the prepass IDs above. Null while
        // shaders are unloaded, which disables the swap safely.
        static RHI::ResourceHandle GetWaterDepthShaderID()
        {
            return s_Data.WaterDepthShader ? s_Data.WaterDepthShader->GetRHIHandle() : RHI::ResourceHandle{};
        }

        static Ref<Shader> GetTerrainPBRShader()
        {
            return s_Data.TerrainPBRShader;
        }
        static Ref<Shader> GetTerrainDepthShader()
        {
            return s_Data.TerrainDepthShader;
        }
        static Ref<Shader> GetVoxelPBRShader()
        {
            return s_Data.VoxelPBRShader;
        }
        static Ref<Shader> GetVoxelDepthShader()
        {
            return s_Data.VoxelDepthShader;
        }
        // Packed-quad (binary greedy meshing) siblings — issue #727.
        static Ref<Shader> GetVoxelGreedyPBRShader()
        {
            return s_Data.VoxelGreedyPBRShader;
        }
        static Ref<Shader> GetVoxelGreedyDepthShader()
        {
            return s_Data.VoxelGreedyDepthShader;
        }
        static Ref<Shader> GetFoliageShader()
        {
            return s_Data.FoliageShader;
        }
        static Ref<Shader> GetFoliageDepthShader()
        {
            return s_Data.FoliageDepthShader;
        }
        // The impostor card's shadow-caster program, which a foliage renderer
        // draws its impostor layers' casters with (#1901: one instance from
        // init, so its pipeline can be requested before a scene's first frame).
        static Ref<Shader> GetFoliageImpostorDepthShader()
        {
            return s_Data.FoliageImpostorDepthShader;
        }
        static Ref<Shader> GetDecalShader()
        {
            return s_Data.DecalShader;
        }
        static Ref<Mesh> GetDecalCubeMesh()
        {
            return s_Data.DecalCubeMesh;
        }
        static Ref<Texture2D> GetWhiteTexture()
        {
            return s_Data.WhiteTexture;
        }
        static Ref<Texture2D> GetFlatNormalTexture()
        {
            return s_Data.FlatNormalTexture;
        }
        // The deferred G-Buffer decal program for a mode: the one DrawDecal
        // submits and DeferredOpaqueDecalPass declares (#1669). A mode whose
        // own variant did not load falls back to the albedo one.
        [[nodiscard]] static Ref<Shader> GetDecalGBufferShader(DrawDecalCommand::DecalMode mode);
        static Ref<UniformBuffer> GetDecalUBO()
        {
            return CommandDispatch::ResolveRecordingUpload(ShaderBindingLayout::UBO_DECAL, s_Data.DecalUBO);
        }
        static Ref<UniformBuffer> GetTerrainUBO()
        {
            return CommandDispatch::ResolveRecordingUpload(ShaderBindingLayout::UBO_TERRAIN, s_Data.TerrainUBO);
        }
        static Ref<UniformBuffer> GetFoliageUBO()
        {
            return CommandDispatch::ResolveRecordingUpload(ShaderBindingLayout::UBO_FOLIAGE, s_Data.FoliageUBO);
        }
        static Ref<UniformBuffer> GetWaterUBO()
        {
            return CommandDispatch::ResolveRecordingUpload(ShaderBindingLayout::UBO_WATER, s_Data.WaterUBO);
        }
        // Per-draw instance data SSBO (binding = 15). Every mesh / shadow /
        // decal / foliage / water shader reads its model transform from here
        // via InstanceBlock.glsl; the legacy ModelMatrixUBO at binding 3 has
        // been retired.
        static Ref<InstanceBuffer> GetModelInstanceBuffer()
        {
            return CommandDispatch::ResolveRecordingInstances(s_Data.ModelInstanceBuffer);
        }

        static PostProcessSettings& GetPostProcessSettings()
        {
            return s_Data.PostProcess;
        }
        // The luminance the active view's automatic exposure is adapted to, or nothing while it is
        // off or has not metered a frame. Waits for the GPU: between frames, never once a frame.
        [[nodiscard]] static std::optional<f32> ReadAdaptedLuminance();

        static SnowSettings& GetSnowSettings()
        {
            return s_Data.Scene.Snow;
        }

        // Skin scattering (issue #1241). Whether the PASS RUNS; whether a given
        // profile is diffused at all is the profile's own EvaluationModel, and
        // nothing here overrides that.
        static SkinDiffusionSettings& GetSkinDiffusionSettings()
        {
            return s_Data.Scene.SkinDiffusion;
        }

        static FogSettings& GetFogSettings()
        {
            return s_Data.Scene.Fog;
        }
        // The environment's textures changed content under the same handles
        // this frame; see RendererSceneState::EnvironmentContentChanged.
        static void NoteEnvironmentContentChanged()
        {
            s_Data.Scene.EnvironmentContentChanged = true;
        }
        // What a computed sky sheds on fog and clouds; see RendererSceneState::Sky.
        static void SetSkyLight(const SkyLightState& light)
        {
            s_Data.Scene.Sky = light;
        }
        // How low the sun stands, for the haze; see RendererSceneState::FogLowSun.
        static void SetFogLowSun(f32 share)
        {
            s_Data.Scene.FogLowSun = std::isfinite(share) ? std::clamp(share, 0.0f, 1.0f) : 0.0f;
        }
        // How closed the sky is, 0 to 1, and towards its brightest part (#2359); 0 without a clock, and
        // in a scene that did not ask for the shade of such a sky (Scene::SetClosedSkyShade).
        static void SetOvercast(f32 closed, const glm::vec3& towardsLight)
        {
            s_Data.Scene.Overcast = std::isfinite(closed) ? std::clamp(closed, 0.0f, 1.0f) * s_Data.Scene.ClosedSkyShade : 0.0f;
            s_Data.Scene.OvercastLight = towardsLight;
        }
        // xyz = towards the sky's brightest part, w = how closed it is: TerrainUBO::Overcast.
        [[nodiscard]] static glm::vec4 GetOvercast()
        {
            return glm::vec4(s_Data.Scene.OvercastLight, s_Data.Scene.Overcast);
        }
        // The share of the soft shade of a closed sky that is drawn: 1, or 0 to compare the
        // picture and its cost with and without it.
        static void SetClosedSkyShade(f32 share)
        {
            s_Data.Scene.ClosedSkyShade = std::isfinite(share) ? std::clamp(share, 0.0f, 1.0f) : 1.0f;
        }
        // What stands on the ground this frame (Scene::SetAmbientOccluders), copied if the sky is closed.
        // Call after SetOvercast, between BeginScene, which forgets the last frame's, and EndScene.
        static void SubmitAmbientOccluders(std::span<const AmbientOccluder> boxes);
        // How much of FogSettings::AirShare the weather leaves; see RendererSceneState::FogAirLeft.
        static void SetFogAirLeft(f32 share)
        {
            s_Data.Scene.FogAirLeft = std::isfinite(share) ? std::clamp(share, 0.0f, 1.0f) : 1.0f;
        }
        [[nodiscard]] static f32 GetFogAirLeft()
        {
            return s_Data.Scene.FogAirLeft;
        }
        [[nodiscard]] static const SkyLightState& GetSkyLight()
        {
            return s_Data.Scene.Sky;
        }

        static void UploadFogVolumes(const FogVolumesUBOData& data);

        // OpenVDB-imported density volume (#724) bound by VolumetricFogPass
        // for FogVolumeShape::Texture3D. First-slice limitation: exactly one
        // texture at a time, chosen by Scene.cpp as the highest-priority
        // enabled Texture3D-shaped FogVolumeComponent with a resolved
        // VolumeAsset; nullptr when none is active this frame.
        static void UploadFogVolumeDensityTexture(const Ref<Texture3D>& texture)
        {
            s_Data.SceneEffectsGPU.FogVolumeDensityTexture = texture;
        }
        [[nodiscard]] static const Ref<Texture3D>& GetFogVolumeDensityTexture()
        {
            return s_Data.SceneEffectsGPU.FogVolumeDensityTexture;
        }

        // Underwater fog — runtime state for the camera-below-water pass
        // (water-ocean.md §7.2). Populated each frame by the
        // scene's water update loop; consumed by `UnderwaterFogRenderPass`.
        static void SetUnderwaterFogState(const UnderwaterFogState& state)
        {
            s_Data.Scene.UnderwaterFog = state;
        }
        [[nodiscard]] static const UnderwaterFogState& GetUnderwaterFogState()
        {
            return s_Data.Scene.UnderwaterFog;
        }
        [[nodiscard]] static Ref<UniformBuffer> GetUnderwaterFogUBO()
        {
            return s_Data.UnderwaterFogBuffer;
        }
        static void UploadUnderwaterFogUBO(const UnderwaterFogUBOData& data);

        // Decal rendering (submits DrawDecalCommand to DecalRenderPass bucket)
        static CommandPacket* DrawDecal(
            const glm::mat4& decalTransform,
            const glm::mat4& inverseDecalTransform,
            const glm::vec4& decalColor,
            const glm::vec4& decalParams,
            RHI::ResourceHandle albedoTextureID,
            i32 entityID = -1);

        // A transparent decal that is a ground mark (Terrain/GroundMark.h): drawn after every
        // other decal, a higher Order over a lower one, because the distance of two projection
        // boxes does not say which picture lies on top. Dye multiplies the lit ground by the
        // mark's premultiplied colour instead of covering it.
        struct DecalMark
        {
            u8 Order = 0;
            bool Dye = false;
            bool Active = false;
        };

        // The one entity a transparent decal covers. For a decal that belongs to its ground: the
        // projection box reaches up through everybody who stands there.
        static void SetDecalReceiver(CommandPacket* packet, i32 receiverEntityID);
        // Leaves out the plants of this terrain, whose crowns stand in the box (#2282). Everything
        // else stays covered unless the decal has a receiver.
        static void SetDecalLeavesOutPlants(CommandPacket* packet, i32 terrainEntityID);

        // Extended decal rendering — mode picks the G-Buffer channel (0=Albedo,
        // 1=Normal, 2=RMA) and the corresponding shader variant. Pass the matching
        // texture for that mode in the relevant slot; unused slots can be 0.
        // `transparent` forces the forward (alpha-blended / WB-OIT) path even
        // when the active RenderingPath is Deferred — the packet is then drained
        // by the graph-scheduled DecalRenderPass::Execute() instead of the
        // in-scene G-Buffer overlay drain.
        static CommandPacket* DrawDecal(
            const glm::mat4& decalTransform,
            const glm::mat4& inverseDecalTransform,
            const glm::vec4& decalColor,
            const glm::vec4& decalParams,
            RHI::ResourceHandle albedoTextureID,
            RHI::ResourceHandle normalTextureID,
            RHI::ResourceHandle rmaTextureID,
            DrawDecalCommand::DecalMode mode,
            bool transparent,
            i32 entityID,
            const DecalMark& mark);
        static CommandPacket* DrawDecal(
            const glm::mat4& decalTransform,
            const glm::mat4& inverseDecalTransform,
            const glm::vec4& decalColor,
            const glm::vec4& decalParams,
            RHI::ResourceHandle albedoTextureID,
            RHI::ResourceHandle normalTextureID,
            RHI::ResourceHandle rmaTextureID,
            DrawDecalCommand::DecalMode mode,
            bool transparent,
            i32 entityID = -1)
        {
            return DrawDecal(decalTransform, inverseDecalTransform, decalColor, decalParams, albedoTextureID, normalTextureID, rmaTextureID, mode,
                             transparent, entityID, DecalMark{});
        }

        // Octahedral impostor parameters for a foliage layer (issue #433).
        // Enabled == false selects the flat-billboard path (all other fields
        // ignored); the atlas texture IDs are the baked octahedral atlases.
        struct FoliageImpostorParams
        {
            bool Enabled = false;
            RHI::ResourceHandle AlbedoAtlasID{};      // rgb + coverage
            RHI::ResourceHandle NormalDepthAtlasID{}; // obj normal + card depth
            u32 FramesPerAxis = 8;
            bool Hemi = true;
            f32 StartDistance = 40.0f;
            f32 TransitionBand = 15.0f;
            f32 Radius = 1.0f;
            glm::vec3 Center{ 0.0f, 0.5f, 0.0f }; // of the baked box, in the mesh's unit-height space
            f32 ParallaxScale = 0.5f;
            f32 HalfWidth = 0.0f;  // the plant's, as a share of Radius (#2093); 0 = draw the whole card
            bool FarLevel = false; // one picture a pixel while the card is small on the screen (#2093)
        };

        // The layer's LEAF MATERIAL (issue #1234) — the per-layer half of the
        // vegetation surface, carried as one struct because it travels as a
        // unit from FoliageRenderer through Scene to the command and on into
        // the FoliageUBO, and because DrawFoliageLayer already takes twenty
        // arguments.
        //
        // Strength 0 means "this layer is not a leaf material". Every path then
        // behaves exactly as it did before #1234: the G-Buffer writes
        // MaterialKind::Generic and no thickness lane, and the forward shader
        // evaluates no transmission lobe. That is what a scene or save authored
        // before this material existed gets, and it is a property of the data
        // rather than of a second code path.
        struct FoliageLeafMaterial
        {
            // Null handles are the "not authored" signal and are what sets the
            // map bitfield the shader reads. A layer that names a map the
            // loader could not open arrives here null, so the shader samples
            // the constant instead of the engine's typed-null black — see
            // FoliageUBO::LeafSurface.w.
            RHI::ResourceHandle NormalTextureID{};
            RHI::ResourceHandle RoughnessTextureID{};
            RHI::ResourceHandle ThicknessTextureID{};

            f32 Roughness = 0.8f;
            f32 NormalStrength = 1.0f;
            f32 Thickness = 0.0f;

            f32 TransmissionStrength = 0.0f; // 0 == not a leaf material
            glm::vec3 TransmissionColor{ 0.42f, 0.62f, 0.18f };
            f32 TransmissionDistortion = 0.35f;
            f32 TransmissionPower = 4.0f;
            f32 TransmissionWrap = 0.5f;
            f32 TransmissionAmbient = 0.35f;

            // Stone, not a plant: snow settles on it by slope (FoliageSnow.glsl).
            bool SnowBySlope = false;

            [[nodiscard]] bool IsLeaf() const noexcept
            {
                return TransmissionStrength > 0.0f;
            }
        };

        // Which rung of a foliage layer's ladder a draw is, and where the rungs hand over
        // (issues #1233, #2093). The bands are the same on every draw of a layer, so
        // the draws split its pixels between them.
        struct FoliageLadder
        {
            f32 Level = 0.0f; // FoliageLod: 0 = card or impostor, 1 = near mesh, 2 = middle mesh
            f32 MiddleStart = 0.0f;
            f32 MiddleEnd = 0.0f; // 0 = no middle mesh
            f32 MeshStart = 0.0f;
            f32 MeshEnd = 0.0f; // 0 = no mesh
            // The far card's normal lane (#1533, FoliageLod::CardNormalLane): 0 for
            // a legacy card, whose +Y normal and instance yaw are untouched;
            // otherwise the card is the layer mesh's bake, faced to the eye.
            f32 CardNormalLane = 0.0f;
            // How far away a plant one metre tall is still drawn, in metres (#2093); 0 = no limit.
            f32 ScreenReach = 0.0f;

            [[nodiscard]] bool IsMesh() const noexcept
            {
                return Level > 0.5f;
            }
        };

        // Foliage rendering. This function owns submission as well as packet
        // allocation so the two operations cannot select different streams.
        static void DrawFoliageLayer(
            RHI::ResourceHandle vertexArrayID, u32 baseIndex, u32 indexCount, u32 instanceCount,
            RHI::ResourceHandle albedoTextureID,
            const glm::mat4& modelTransform,
            f32 time,
            f32 prevTime,
            f32 windStrength, f32 windSpeed,
            f32 viewDistance, f32 fadeStart, f32 alphaCutoff,
            const glm::vec4& baseColor,
            const BoundingBox& layerBounds,
            i32 entityID,
            // Not defaulted: `= {}` would require FoliageImpostorParams's default
            // member initializers inside the enclosing class body, which Clang
            // rejects (MSVC accepts it non-conformingly). The sole caller passes
            // it explicitly.
            const FoliageImpostorParams& impostor,
            // The layer's leaf material (issue #1234). Not defaulted, for the
            // same reason `impostor` is not.
            const FoliageLeafMaterial& leaf,
            // Not defaulted, for the same reason.
            const FoliageLadder& ladder,
            const glm::vec4& windWeights = glm::vec4(0.0f),
            // The layer's answer to the interaction field (issue #1238).
            // Defaulted to 1 rather than 0 because the feature's off switch is
            // the absence of an influence SOURCE, not a per-layer opt-in — see
            // FoliageLayer::InteractionResponse.
            f32 interactionResponse = 1.0f,
            // GPU cull result (issue #1235). A valid buffer makes this an
            // INDIRECT draw: `vertexArrayID` then streams the compacted
            // instances and the command at `indirectOffsetBytes` carries the
            // count, which only the GPU knows. Null keeps the instanced draw of
            // `instanceCount`, which is what an unculled or fallback frame is.
            RHI::ResourceHandle indirectBufferID = {},
            u32 indirectOffsetBytes = 0,
            // LOD transitions + coverage-preserving density (issue #1237),
            // already packed into the two lanes FoliageUBO::LodTransition0/1
            // carries. Packed by the CALLER (FoliageRenderer, through
            // FoliageLod::PackFlags) rather than taken apart here, because
            // Renderer3D must not depend on Terrain/Foliage — the same reason
            // FoliageLeafMaterial above restates the leaf fields as scalars.
            //
            // The defaults are the identity, so every existing caller and test
            // keeps the pre-#1237 ladder.
            const glm::vec4& lodTransition0 = glm::vec4(0.0f, 30.0f, 80.0f, 0.25f),
            const glm::vec4& lodTransition1 = glm::vec4(0.15f, 2.0f, 0.0f, 0.0f),
            RHI::ResourceHandle plantParent = {}, RHI::ResourceHandle plantTable = {},
            // First plant ref of a direct draw; an indirect draw reads its own.
            u32 firstInstance = 0);

        // Water rendering parameters (grouped to avoid 25+ parameter function)
        struct WaterDrawParams
        {
            glm::vec4 waveParams = glm::vec4(0.0f);
            glm::vec4 waveDir0 = glm::vec4(0.0f);
            glm::vec4 waveDir1 = glm::vec4(0.0f);
            glm::vec4 waterColor = glm::vec4(0.0f);
            glm::vec4 waterDeepColor = glm::vec4(0.0f);
            glm::vec4 visualParams = glm::vec4(0.0f);
            glm::vec4 normalMapScroll = glm::vec4(0.0f);
            glm::vec4 normalMapSpeed = glm::vec4(0.0f);
            glm::vec4 lightDirection = glm::vec4(0.0f);
            glm::vec4 depthRefractionParams = glm::vec4(0.0f);
            glm::vec4 refractionColor = glm::vec4(0.0f);
            glm::vec4 foamParams = glm::vec4(0.0f);
            glm::vec4 foamParams2 = glm::vec4(0.0f);
            glm::vec4 sssColor = glm::vec4(0.0f);
            glm::vec4 ssrParams = glm::vec4(0.0f);
            glm::vec4 tessParams = glm::vec4(0.0f);
            // FFT ocean (water-ocean.md §1): x = CASCADE COUNT,
            // y = 1/L0 (the broad tile), z = heightScale, w = horizontalScale.
            // x is a count, not a boolean: 0 = Gerstner (no FFT), 1 = the
            // single-cascade field, 3 = the band-limited preset (issue #969).
            // Every shader-side `x > 0.5` test still reads correctly as "FFT
            // on", which is why the widening needed no shader change.
            glm::vec4 fftParams = glm::vec4(0.0f);
            // Per-cascade tile scales + the mid band's domain rotation; built by
            // Ocean::PackCascadeShaderParams from the field's own preset.
            glm::vec4 fftCascadeParams = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
            // Projected grid (issue #1035). Packing: see
            // UBOStructures::WaterUBO::ProjectedGridParams / ProjectedGridParams2,
            // filled by WaterSurfaceLod::PackProjectedGrid.
            glm::vec4 projectedGridParams = glm::vec4(0.0f);
            glm::vec4 projectedGridParams2 = glm::vec4(0.0f);
            RHI::ResourceHandle normalMap0ID{};
            RHI::ResourceHandle normalMap1ID{};
            RHI::ResourceHandle noiseTextureID{};
            RHI::ResourceHandle foamTextureID{};
            RHI::ResourceHandle fftDisplacementID{}; // rgb = (dx,h,dz), a = foam
            RHI::ResourceHandle fftDerivativesID{};  // rgb = normal, a = jacobian
            bool refractionEnabled = true;
            bool ssrEnabled = true;
            // When true the water plane draws double-sided so it stays visible
            // from below; the fragment shader keeps the correct side per
            // fragment via the waterline discard (§7.2). When false it is
            // single-sided back-culled (original top-down behaviour).
            bool renderFromBelow = true;
        };

        // Water rendering (submits DrawWaterCommand to WaterRenderPass bucket)
        static CommandPacket* DrawWaterSurface(
            RHI::ResourceHandle vertexArrayID, u32 indexCount,
            const glm::mat4& modelTransform,
            f32 time,
            f32 prevTime,
            const WaterDrawParams& params,
            const BoundingBox& bounds,
            i32 entityID = -1);

        /// Publish the frame's one wind from GetWindSettings(), before anything
        /// of the frame reads it: particle simulation, a game module's frame
        /// presentation and the ray-traced foliage all run ahead of the render
        /// graph. Scene::BeginDisplayedFrame calls it. `eye` centres the
        /// turbulence volume; the instants are the scene's animation clock,
        /// which stops while it is paused.
        static void PublishWind(const glm::vec3& eye, f32 time, f32 previousTime);

        /// Pixels one metre covers at one metre from the active view's eye, at
        /// render resolution. 0 for an orthographic view, where a size on
        /// screen does not depend on the distance, and before the first frame.
        [[nodiscard]] static f32 GetViewPixelsPerMetre();
        /// The same for the active view's previous frame.
        [[nodiscard]] static f32 GetPreviousViewPixelsPerMetre();

        // Clouds, their shadows, drifting fog, precipitation, the snow cover, and wakes, foam and
        // spray stand still in the frames submitted from now on; the camera may still move
        // through them (#2281).
        static void SetWeatherPaused(bool paused)
        {
            s_Data.WeatherPaused = paused;
        }

        static WindSettings& GetWindSettings()
        {
            return s_Data.Scene.Wind;
        }

        static SnowAccumulationSettings& GetSnowAccumulationSettings()
        {
            return s_Data.Scene.SnowAccumulation;
        }

        /// Boat / actor wake foam field settings (issue #967). Published by the
        /// scene, consumed by RenderPipeline's disturbance dispatch.
        static WaterDisturbanceSettings& GetWaterDisturbanceSettings()
        {
            return s_Data.Scene.WaterDisturbance;
        }

        /// Boat / actor wake SHAPE settings (issue #968). Published by the
        /// scene, forwarded to WaterWakeSystem by RenderPipeline. The RENDER
        /// half only — the physics half rides on WaterProbe::Volume, so a
        /// headless tick that never reaches this still shapes the surface
        /// buoyancy samples.
        static WaterWakeSettings& GetWaterWakeSettings()
        {
            return s_Data.Scene.WaterWakeShape;
        }

        /// Advected open-ocean foam settings (issue #1034, §2.2). Published by
        /// the scene — which is also where the dominant surface's FFT cascade
        /// handles come from, since the dispatch happens before any draw
        /// command exists to carry them — and consumed by RenderPipeline's
        /// disturbance dispatch.
        static WaterFoam::WaterFoamSettings& GetWaterFoamSettings()
        {
            return s_Data.Scene.WaterFoamAdvection;
        }

        static SnowEjectaSettings& GetSnowEjectaSettings()
        {
            return s_Data.Scene.SnowEjecta;
        }

        static PrecipitationSettings& GetPrecipitationSettings()
        {
            return s_Data.Scene.Precipitation;
        }

        // Per-frame cloudscape / atmosphere state (issue #633). Written by
        // Scene::ProcessScene3DSharedLogic from the first enabled
        // CloudscapeComponent (+ weather director blend + wetness), reset to
        // defaults by BeginScene when the scene stops publishing — consumed by
        // RenderPipeline for the cloud raymarch pass, the cloud-shadow compute
        // and the AtmosphereShadingUBO upload.
        static void SetCloudscapeState(const CloudscapeRenderState& state)
        {
            s_Data.Scene.Cloudscape = state;
        }
        [[nodiscard]] static const CloudscapeRenderState& GetCloudscapeState()
        {
            return s_Data.Scene.Cloudscape;
        }

        // The snow map of the scene being drawn (issue #2165), or null. Written
        // every frame by Scene::ProcessScene3DSharedLogic. It has an effect only
        // while GetSnowSettings().Surface.Enabled.
        static void SetSnowSurface(Ref<SnowSurfaceMap> surface)
        {
            s_Data.Scene.SnowSurface = std::move(surface);
        }
        [[nodiscard]] static const Ref<SnowSurfaceMap>& GetSnowSurface()
        {
            return s_Data.Scene.SnowSurface;
        }
        // The Snow UBO this frame's shading reads. The foliage dispatch copies
        // the map frame from it, so trees and ground cannot disagree.
        [[nodiscard]] static const SnowUBOData& GetSnowGPUData()
        {
            return s_Data.SceneEffectsGPU.SnowData;
        }

        // Shader library access for PBR material shader selection
        static ShaderLibrary& GetShaderLibrary();

        // The filepaths Init() loads into GetShaderLibrary() — exposed (issue
        // #908) so the headless ShaderPack bake enumerates EXACTLY what this
        // library will later try to serve from the pack, with no second list
        // that could drift from the real one. No GL call, no side effect.
        [[nodiscard]] static std::vector<std::string> GetShaderFilepaths();

        template<typename T>
        static CommandPacket* CreateRenderStreamDrawCall(RenderStreamType stream)
        {
            OLO_PROFILE_FUNCTION();

            if (auto* streamNode = GetRenderStreamNode(stream))
                return streamNode->CreateDrawCall<T>();

            OLO_CORE_WARN("Renderer3D::CreateRenderStreamDrawCall: Requested render stream is unavailable!");
            return nullptr;
        }

        static void SubmitRenderStreamPacket(RenderStreamType stream, CommandPacket* packet);

        // --- Pipeline declarations: content (issue #1669) ---------------------
        // The lane a render stream's submitted programs are declared under
        // (PipelineDrawDeclaration.h): `1 << stream`.
        [[nodiscard]] static constexpr DrawContentLane LaneOfStream(const RenderStreamType stream)
        {
            return static_cast<DrawContentLane>(1u << static_cast<u32>(stream));
        }
        // Tell the backend that `shader` is drawn by content submitted to
        // `stream`, so it can be requested against every target a pass replays
        // that stream into. SubmitRenderStreamPacket does this for every packet
        // it takes; a path that fills a bucket another way (the parallel
        // submission workers) calls it itself. Any thread; one thread-local
        // compare for a shader this thread noted last.
        static void NoteStreamContent(RenderStreamType stream, RHI::ResourceHandle shader, u32 patchControlPoints = 0);
        // The program a draw packet binds as submitted, and the patch size it
        // records (0 without tessellation). The null handle for a packet that
        // binds none (state, clears) or whose command type this does not know.
        [[nodiscard]] static RHI::ResourceHandle GetPacketProgram(const CommandPacket& packet, u32& patchControlPoints);
        // Declaration helpers for the passes that replay a bucket with a
        // program the dispatcher swaps in (the engine owns these shaders, the
        // pass only knows its targets). Each tags what it declares with the
        // mesh content it is drawn for, which is what the skip gate reads.
        //  - the depth-only twins of the four standard mesh programs
        //    (ResolveDepthPrepassShader), plus the depth + view-normal twins
        //    the forward prepass uses while screen-space AO is live;
        static void DeclareDepthPrepassDraws(RGBuilder& builder, const DrawTargetSignature& targets, bool withViewNormals);
        //  - the forward foliage programs' depth + view-normal twins
        //    (ResolveFoliageDepthNormalPrepassShader);
        static void DeclareFoliagePrepassDraws(RGBuilder& builder, const DrawTargetSignature& targets);
        //  - Water_Depth, which the water surface-depth capture swaps in.
        static void DeclareWaterDepthDraws(RGBuilder& builder, const DrawTargetSignature& targets);

        // Compile the active view's frame graph for the settings in force and
        // hand its declared draws to the backend, without rendering a frame.
        // ApplyRendererSettings does this; call it after changing a setting
        // that never goes through there.
        static void PredeclarePipelines();
        // The draws the engine makes OUTSIDE the frame graph with shaders of
        // its own: the environment bakes (cubemap conversion, irradiance,
        // prefilter, BRDF table, procedural sky) and the impostor bake. They
        // run once per scene load, into framebuffers whose formats are fixed,
        // so they are declared from those formats with every view's passes.
        static void AppendBakeDeclarations(TArray<PipelineDrawDeclaration>& out);
        // The mesh programs every scene with a mesh draws with (the forward
        // and G-Buffer PBR programs, static and skinned), noted as content
        // before any mesh is submitted: their pipelines are then requested
        // from the first published declarations, not from the first mesh.
        static void NoteEngineContentPrograms();

        // --- Content routes (issue #1886) --------------------------------------
        // The program, stream and patch size a draw of each kind of renderer-
        // owned scene content binds under the settings in force. The draws
        // select through these, and so does the packaged runtime's scene
        // pipeline gate, which notes the routes of the scene it is opening
        // before that scene's first frame: one selection, so the key requested
        // ahead is the key the draw derives. A null Program draws nothing.
        struct ContentRoute
        {
            Ref<Shader> Program;
            RenderStreamType Stream = RenderStreamType::Geometry;
            u32 PatchControlPoints = 0;
        };
        // A terrain patch or voxel mesh drawn with the forward `shader` the
        // scene passes: its G-Buffer sibling on Deferred, or the forward
        // overlay when Deferred has no sibling for it.
        [[nodiscard]] static ContentRoute SelectSurfaceRoute(const Ref<Shader>& shader, u32 patchControlPoints);
        // A foliage layer's draw: the octahedral impostor card when `impostor`,
        // the billboard card or authored mesh otherwise. `impostor` comes back
        // false when the impostor program is missing and the billboard stands
        // in (the draw says so once).
        [[nodiscard]] static ContentRoute SelectFoliageRoute(bool& impostor);
        // A water surface (three control points per patch).
        [[nodiscard]] static ContentRoute SelectWaterRoute();
        // Note a route's program against its stream, as submitting its draw
        // would; nothing for a null Program.
        static void NoteContentRoute(const ContentRoute& route);
        // Note a shadow-caster program a content system hands the shadow pass
        // with its caster (a foliage layer's depth program), as adding the
        // caster would (AddFoliageShadowCaster).
        static void NoteShadowCasterProgram(const Ref<Shader>& program);

        // --- Skip while a pipeline compiles (issue #1651) ---------------------
        // What a mesh component does when a pipeline one of its draws needs is
        // requested and still compiling: the lever OLO_PSO_SKIP_WHILE_COMPILING
        // when it is set, the application's default otherwise (the editor
        // creates synchronously, a packaged runtime skips). A pipeline nobody
        // requested is created synchronously, and counted, under either.
        [[nodiscard]] static PipelineNotReadyPolicy GetPipelineNotReadyPolicy();
        static void SetDefaultPipelineNotReadyPolicy(PipelineNotReadyPolicy policy);
        [[nodiscard]] static PipelineNotReadyPolicy GetDefaultPipelineNotReadyPolicy();

        // The gate one mesh component passes before ANY of its draws is
        // submitted: main pass, shadow casters, GI casters, ray-tracing
        // geometry. Deciding once, for the whole component, before the first
        // submission is what keeps a mesh from appearing with a submesh
        // missing, or with its shadow and without its body: every consumer
        // sees the component or none does.
        //
        //   Renderer3D::MeshPipelineGate gate(entityID, /*skinned=*/false);
        //   for (each submesh) gate.Require(material);
        //   if (gate.ShouldSkip()) continue;   // counted; nothing submitted
        //
        // Under the synchronous policy (the editor's) every call returns at
        // once and ShouldSkip() is false. Under the skip policy, Require notes
        // the shader the material routes to (so it is requested now, ahead of
        // its draw) and asks the backend whether its pipelines are created;
        // the constructor asks the same of the pass-owned pipelines a mesh of
        // this kind is drawn with (shadow casters, the depth prepass).
        class MeshPipelineGate
        {
          public:
            MeshPipelineGate(i32 entityID, bool skinned);
            void Require(const Material& material);
            // True when the component must be left out of this frame. Records
            // the skip; call it once, after every Require.
            [[nodiscard]] bool ShouldSkip();

          private:
            i32 m_EntityID = -1;
            bool m_Skinned = false;
            bool m_Active = false;    ///< The skip policy is in force.
            bool m_Compiling = false; ///< Something this component needs is still compiling.
        };

        // The gate's counters since the last reset, and the policy in force.
        [[nodiscard]] static PipelineSkipStats GetPipelineSkipStats();
        static void ResetPipelineSkipStats();

        // Arms a one-entity decal diagnostic and returns the most recently
        // completed sample for that entity. Receiver intersection and final
        // fragment survival use separate double-buffered ANY_SAMPLES_PASSED
        // queries around a texture-independent diagnostic draw and the real draw.
        [[nodiscard]] static DecalVisibilityObservation ObserveDecalVisibility(i32 entityID);
        // Disarms it: no entity is observed and no earlier sample is kept.
        // It also stops observing by itself after kDecalVisibilityIdleFrames
        // frames with no ObserveDecalVisibility call, since every observed
        // frame adds a diagnostic draw and a blocking query read; the last
        // sample is kept for the caller's next call, which re-arms it.
        static void StopObservingDecalVisibility();
        static constexpr u32 kDecalVisibilityIdleFrames = 600;

        // Command-dispatch hooks for the targeted diagnostic above. They are
        // no-ops unless an MCP caller has armed this exact entity.
        [[nodiscard]] static bool BeginDecalReceiverIntersectionQuery(i32 entityID);
        [[nodiscard]] static bool IsDecalVisibilityObserved(i32 entityID);
        static void EndDecalReceiverIntersectionQuery();
        [[nodiscard]] static bool BeginDecalVisibilityQuery(i32 entityID);
        static void EndDecalVisibilityQuery();

        template<typename T>
        static CommandPacket* CreateDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::Geometry);
        }

        static void SubmitPacket(CommandPacket* packet)
        {
            SubmitRenderStreamPacket(RenderStreamType::Geometry, packet);
        }

        template<typename T>
        static CommandPacket* CreateDecalDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::Decal);
        }

        static void SubmitDecalPacket(CommandPacket* packet)
        {
            SubmitRenderStreamPacket(RenderStreamType::Decal, packet);
        }

        template<typename T>
        static CommandPacket* CreateFoliageDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::Foliage);
        }

        template<typename T>
        static CommandPacket* CreateForwardOverlayDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::ForwardOverlay);
        }

        static void SubmitForwardOverlayPacket(CommandPacket* packet)
        {
            SubmitRenderStreamPacket(RenderStreamType::ForwardOverlay, packet);
        }

        // The see-through debug draws' late bucket (#1533).
        template<typename T>
        static CommandPacket* CreateDebugOverlayDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::DebugOverlay);
        }

        static void SubmitDebugOverlayPacket(CommandPacket* packet)
        {
            SubmitRenderStreamPacket(RenderStreamType::DebugOverlay, packet);
        }

        template<typename T>
        static CommandPacket* CreateWaterDrawCall()
        {
            return CreateRenderStreamDrawCall<T>(RenderStreamType::Water);
        }

        static void SubmitWaterPacket(CommandPacket* packet)
        {
            SubmitRenderStreamPacket(RenderStreamType::Water, packet);
        }

      private:
        static void ObserveTemporalProjection(const glm::mat4& projection);
        // BeginScene's clear of the groom requests, keeping their root-transform
        // arrays for TakePooledGroomRootTransforms (#1533 E1).
        static void RecycleGroomStrandRequests() noexcept;

        struct SceneBindingUBOs
        {
            Ref<UniformBuffer> Camera;
            Ref<UniformBuffer> Material;

            void Reset()
            {
                Camera.Reset();
                Material.Reset();
            }
        };

        struct PostProcessGPUState
        {
            Ref<UniformBuffer> PostProcess;
            Ref<UniformBuffer> MotionBlur;
            Ref<UniformBuffer> SSAO;
            Ref<UniformBuffer> GTAO;
            Ref<UniformBuffer> SSR;
            Ref<UniformBuffer> SSGI;
            Ref<UniformBuffer> ContactShadow;
            // Hybrid ray-traced shadows (issue #1056), at UBO_RAY_TRACING (65).
            // Owned here rather than by the pass so its lifetime matches every
            // other per-pass block, but FILLED inside the pass: half of it —
            // the TLAS device address, the resolved channel routing, whether a
            // history exists — is only known once the graph is executing.
            Ref<UniformBuffer> RayTracedShadow;
            // The ray-query reflection tier (#1057). A SEPARATE buffer from
            // RayTracedShadow even though both bind at UBO_RAY_TRACING (65):
            // the two passes run in the same frame, each rebinding its own
            // buffer before its own draws, so one shared allocation would have
            // whichever uploaded last win.
            Ref<UniformBuffer> RayTracedReflection;
            // The GPU path tracer (#1055): the fourth owner of UBO_RAY_TRACING,
            // separate for the same reason as the two above.
            Ref<UniformBuffer> GpuPathTracer;
            // ReSTIR DI (#1140): the fifth owner of UBO_RAY_TRACING, separate
            // for the same reason as the others — the passes run in the same
            // frame, each rebinding its own buffer before its own draws, so one
            // shared allocation would have whichever uploaded last win.
            Ref<UniformBuffer> ReSTIRDI;
            Ref<UniformBuffer> ReSTIRGI;

            PostProcessUBOData PostProcessData{};
            MotionBlurUBOData MotionBlurData{};
            SSAOUBOData SSAOData{};
            UBOStructures::GTAOUBO GTAOData{};
            SSRUBOData SSRData{};
            SSGIUBOData SSGIData{};
            ContactShadowUBOData ContactShadowData{};

            void Reset()
            {
                PostProcess.Reset();
                MotionBlur.Reset();
                SSAO.Reset();
                GTAO.Reset();
                SSR.Reset();
                SSGI.Reset();
                ContactShadow.Reset();
                // Both ray-tracing UBOs. RayTracedShadow was missing since #1056
                // and RayTracedReflection would have repeated the omission: a Ref
                // left here outlives Shutdown() and is destroyed at static-
                // destruction time, when the GPU services it releases through are
                // already gone. Shutdown runs while they are still alive, which is
                // the only moment this can be done safely.
                RayTracedShadow.Reset();
                RayTracedReflection.Reset();
                GpuPathTracer.Reset();
                // The fifth. This omission has now happened three times in a row
                // on this list, so read the comment above before adding a sixth:
                // the teardown tracker DOES report it ("N GPU allocation(s)
                // survived the renderer"), and 320 bytes of surviving uniform
                // buffer is exactly this one.
                ReSTIRDI.Reset();
                ReSTIRGI.Reset();
            }
        };

        struct SceneEffectsGPUState
        {
            Ref<UniformBuffer> Snow;
            Ref<UniformBuffer> SSS;
            Ref<UniformBuffer> Fog;
            Ref<UniformBuffer> FogVolumes;
            Ref<UniformBuffer> DRS;

            SnowUBOData SnowData{};
            SSSUBOData SSSData{};
            FogUBOData FogData{};
            FogVolumesUBOData FogVolumesData{};
            DRSUBOData DRSData{};

            // OpenVDB-imported density volume (#724) — not a UBO, so it sits
            // outside the Ref<UniformBuffer>/*UBOData pairing above. See
            // UploadFogVolumeDensityTexture/GetFogVolumeDensityTexture.
            Ref<Texture3D> FogVolumeDensityTexture;

            void Reset()
            {
                Snow.Reset();
                SSS.Reset();
                Fog.Reset();
                FogVolumes.Reset();
                DRS.Reset();
                FogVolumeDensityTexture.Reset();
            }
        };

        struct RenderStreamNodes;
        struct PostProcessPassChain;
        struct SceneCompositionPassSet;
        struct FrameCorePassSet;
        struct RenderStreamPassSet;
        struct RenderPipeline;

        static void SetupRenderGraph(u32 width, u32 height);
        // Rebuild the RenderGraph topology (registered passes + edges) for
        // the given rendering path. Called from SetupRenderGraph on startup
        // and from ApplyRendererSettings when the user switches between
        // Forward / Forward+ / Deferred. Passes that are no-ops in the
        // target path (DeferredLightingPass / ForwardOverlayPass in
        // Forward+/Forward) are simply NOT registered in that topology.
        static void FinalizeConfiguredRenderGraph(RenderingPath path);
        static void ConfigureRenderGraph(RenderingPath path);

        // @brief Returns true if `shader` is one of the engine's
        // G-Buffer-writing variants (PBR / Skybox / LightCube / InfiniteGrid
        // / Terrain / Voxel / Foliage / Decal). Used at material-override
        // submission sites to decide whether a `material.GetShader()` can
        // safely run inside the Deferred ScenePass or whether it has to be
        // rerouted to ForwardOverlayPass to avoid aliasing its outputs onto
        // G-Buffer slots.
        static bool IsDeferredCapableShader(const Ref<Shader>& shader);
        static void AdvanceDecalVisibilityFrame();
        static auto ValidateDrawMeshResources(const char* context, RHI::ResourceHandle vertexArray,
                                              RHI::ResourceHandle shader) -> bool;

        // One mesh draw, in steps. DrawMesh runs them in a row and
        // SubmitMeshesParallel runs the same ones over a batch, so the two cannot
        // disagree about culling, routing or the packet (#2106; the batch used to
        // have a second transcription that lost occlusion culling, the debug
        // route, the far-field stage and the cull statistics).
        //
        // What a material resolves to for a draw: the program, the stream the
        // packet goes to and the frame-table indices. The same for every mesh that
        // uses the material in one frame.
        struct MeshDrawMaterial
        {
            bool Valid = false;
            RenderStreamType Stream = RenderStreamType::Geometry;
            RHI::ResourceHandle ShaderID{};
            AssetHandle ShaderHandle = 0;
            u16 MaterialDataIndex = INVALID_MATERIAL_DATA_INDEX;
            u16 RenderStateIndex = INVALID_RENDER_STATE_INDEX;
            // For a mesh whose transform mirrors it (MirrorsWinding). The same index as
            // above for a material that is not culled.
            u16 MirroredRenderStateIndex = INVALID_RENDER_STATE_INDEX;
            u32 MaterialID = 0;
            bool Blended = false;
            bool DebugDraw = false;
            bool FarFieldEligible = false;
        };
        // Thread-safe: LOD selection, then the frustum test on the selected level.
        [[nodiscard]] static MeshDrawSelection SelectMeshDraw(const Ref<Mesh>& mesh, const glm::mat4& modelMatrix, bool isStatic,
                                                              const LODGroup* lodGroup);
        // Calling thread only: the temporal occlusion verdict of a draw that
        // passed the frustum test, and the statistics of any draw.
        static void ResolveMeshOcclusion(MeshDrawSelection& selection, const Material& material, const glm::mat4& modelMatrix,
                                         i32 entityID);
        static void CountMeshSelection(const MeshDrawSelection& selection);
        // Calling thread only: reads the thread's debug-draw request and appends to
        // the frame's material and render-state tables.
        [[nodiscard]] static MeshDrawMaterial ResolveMeshDrawMaterial(const Material& material);
        // Thread-safe with a worker's own `allocator`; null takes the stream's.
        [[nodiscard]] static CommandPacket* BuildMeshPacket(const MeshDrawSelection& selection, const MeshDrawMaterial& material,
                                                            const glm::mat4& modelMatrix, bool isStatic, i32 entityID,
                                                            u32 gpuSceneDrawLink, CommandAllocator* allocator);
        // Calling thread only: nominate a drawn rigid LOD for the far-field clusters.
        static void StageFarFieldCandidate(CommandPacket* packet, const MeshDrawSelection& selection,
                                           const MeshDrawMaterial& material, const glm::mat4& modelMatrix, bool isStatic,
                                           const LODGroup* lodGroup);

        // Shared Deferred-vs-forward-overlay shader routing decision for the
        // instanced submission paths (DrawMeshInstanced's CPU-cull path and
        // SubmitGPUCulledInstanced's GPU-cull path). Mirrors DrawMesh's
        // routing exactly; a single implementation keeps the two instanced
        // paths from drifting apart the way the pre-#515 routing bug did.
        struct InstancedShaderRouting
        {
            Ref<Shader> ShaderToUse;
            bool OverlayRoute = false;
        };
        static InstancedShaderRouting SelectInstancedShaderRouting(const Material& material, bool skinned = false);

        // CPU survivors are patched with their authored lanes before overlay
        // routing. Compute batches instead own their inputs until EndScene.
        static CommandPacket* BuildDrawMeshInstancedPacket(const Ref<Mesh>& mesh, std::span<const InstanceData> instances,
                                                           const Material& material, bool isStatic,
                                                           bool& outOverlayRoute, TArray64<u32>& visibleIndices,
                                                           std::span<const u32> drawLinks, bool frustumCull);

        // Submission spans can point into temporary placement arrays. Own the
        // inputs until EndScene commits the links for this view.
        struct PendingInstanceCull : RefCounted
        {
            Ref<Mesh> Source;
            Material Surface;
            bool IsStatic;
            TArray<InstanceData> Instances;
            TArray<u32> Links;
        };

        // How a cull batch's members resolved. A mixed batch sets both.
        struct CullLinkUse
        {
            bool Records = false;
            bool Fallback = false;
        };

        static void FlushInstanceCulls();
        static CommandPacket* SubmitGPUCulledInstanced(const Ref<Mesh>& mesh, std::span<const InstanceData> packed,
                                                       const Material& material, bool isStatic, const glm::mat4& firstWorld,
                                                       CullLinkUse linkUse);

        // Regenerate the persistent Hi-Z occlusion pyramid (#431) from this
        // frame's scene depth. Called at the tail of EndScene() once the render
        // graph has executed (so geometry depth is final). No-op when HZB
        // occlusion is disabled or the scene depth is unavailable. The pyramid
        // is consumed by next frame's GPU instance cull.
        static void GenerateOcclusionHZB();

        // Two-phase occlusion (#431), driven by GPUDrivenOcclusionPass at
        // execute time:
        //   * BuildCurrentOcclusionHZB rebuilds the occlusion pyramid from THIS
        //     frame's partial depth (occluders + phase-1 survivors) and returns
        //     the inputs (reprojected with the CURRENT view-projection) for the
        //     phase-2 re-test. Returns a disabled struct if it can't build.
        //   * DispatchOcclusionPhase2 re-tests one batch's reject list against it.
        //   * GetGPUOcclusionPass exposes the pass for submission-side routing.
        // The first two are public because GPUDrivenOcclusionPass::Execute calls
        // them; GetGPUOcclusionPass stays private (only SubmitGPUCulledInstanced
        // uses it).
      public:
        // The pass that owns a render stream's CommandBucket. Public since
        // issue #1031: proving that skinned auto-batching renders the same
        // pixels as the unbatched path means toggling THE bucket's own
        // EnableBatching between two frames of one scene, which needs the pass
        // the batcher runs on. Returns the engine's own pass object — a caller
        // outside the renderer should read from it, not restructure it.
        static auto GetRenderStreamNode(RenderStreamType stream) -> CommandBufferRenderPass*;

        static GPUFrustumCuller::HZBOcclusionInputs BuildCurrentOcclusionHZB(RHI::ResourceHandle depthTexture,
                                                                             u32 width, u32 height);
        static void DispatchOcclusionPhase2(const GPUFrustumCuller::TwoPhaseCullResult& cull,
                                            const GPUFrustumCuller::HZBOcclusionInputs& currentHZB);

        // The RETAINED occlusion pyramid, i.e. the one GenerateOcclusionHZB()
        // built at the tail of the PREVIOUS EndScene from that frame's FINAL
        // depth — so unlike BuildCurrentOcclusionHZB's mid-frame rebuild it
        // already contains last frame's virtual geometry. Phase 1 of the
        // virtualized-geometry two-phase cull consumes it (issue #682), which is
        // what lets a VG occluder cull the VG behind it.
        //
        // `PrevViewProjection` is last frame's VP made relative to THIS frame's
        // render origin, matching the render-origin-relative instance transforms
        // the cull reads (same treatment RenderPipeline gives the instance cull).
        //
        // ORDERING: valid only until something rebuilds the pyramid this frame.
        // BuildCurrentOcclusionHZB overwrites it in place, so any consumer must
        // read this BEFORE calling that — VirtualGeometryPass runs before
        // DeferredGPUOcclusionPass in the deferred graph for exactly this reason.
        // Returns a non-usable struct on frame 0, with HZB culling off, or after
        // an invalidation (the frustum-and-cone-only fallback).
        [[nodiscard]] static GPUFrustumCuller::HZBOcclusionInputs GetRetainedOcclusionHZB();

      private:
        // Copy render camera -> culling camera unless the culling camera is
        // frozen (issue #726). Called from every BeginScene overload BEFORE
        // PrepareFrame, which is what derives ViewFrustum and uploads the cull
        // camera UBO from these fields.
        static void RefreshCullingCamera();

        // --- Views and the physical frame (ADR 0026) -----------------------
        struct RendererViewSlot;
        [[nodiscard]] static RendererViewSlot* FindViewSlot(RenderViewId view);
        // Park the active view's resident state in its slot and bring `view`'s
        // into s_Data, then re-point everything outside s_Data that names a
        // view-owned object. No-op when `view` is already active.
        static void ActivateView(RenderViewId view);
        // Create / release the GPU objects of the ACTIVE view's resident state:
        // its graph, passes, Hi-Z, shadow maps and light grid. The only
        // bring-up and teardown of them: Init and CreateView call the first,
        // Shutdown and DestroyView the second.
        static void InitializeActiveViewGPU(u32 width, u32 height);
        static void ReleaseActiveViewGPU();
        // Run `fn` once with each live view active, the active one last, and
        // leave the active view as it was. For a reset that reaches every view.
        template<typename TFunc>
        static void ForEachView(TFunc&& fn);
        // The top of every BeginScene and the tail of EndScene: open the
        // physical frame if none is, decide whether this view is its primary,
        // and close a frame a lone BeginScene opened.
        static void BeginViewFrame();
        static void EndViewFrame();
        static void OpenPhysicalFrame(bool isExplicit);
        static void ClosePhysicalFrame();
        // The per-view half of ResetFrameSequences, on the active view.
        static void ResetActiveViewSequences(u32 sequenceSeed);
        struct RendererViewResident;
        // Visit every live view's state where it is, the active view's in
        // s_Data and the others' in their slots, without activating anything.
        // For work that touches only a view's own objects (its histories, its
        // settings); anything that goes through a Renderer3D accessor needs
        // ForEachView instead.
        template<typename TFunc>
        static void ForEachViewResident(TFunc&& fn);
        // --- Memory admission (issue #1343), Renderer3DMemoryAdmission.cpp ---
        // The part of `view`'s settings the governor may reduce, as requested.
        [[nodiscard]] static MemoryQualityConfig CaptureMemoryQualityRequest(const RendererViewResident& view);
        static void MeasureMemoryInventory(RendererViewResident& view);
        // `frameTick`: advances the device-budget poll clock. A readmission outside the
        // frame (a resize) observes without advancing it.
        [[nodiscard]] static MemoryBudgetObservation ObserveMemoryBudget(bool frameTick);
        static void BuildMemoryAdmissionInput(MemoryAdmissionInput& input, bool frameTick);
        // Once per physical frame, before any view of it allocates.
        static void TickMemoryAdmission();
        static void ApplyWorldMemoryQuality();
        // Apply the queued reloads that fit now (or every one, at the floor).
        static void ProcessPendingReloads();
        // Whether replacing `releasedBytes` of storage with `newBytes` fits the budget
        // now: the overlap within the budget, the result within the reserve.
        [[nodiscard]] static bool ReplacementFits(u64 newBytes, u64 releasedBytes, u64 uploadBytes);
        // The active view: put the realized values in its settings for the
        // length of its frame, and the requested ones back afterwards.
        static void ApplyRealizedMemoryQuality();
        static void RestoreRequestedMemoryQuality(bool frameRendered);
        // Admit the active view's new size before its targets are allocated.
        static void ReadmitMemoryForResize(u32 width, u32 height);
        // Who traces rays, over every view (#2167).
        [[nodiscard]] static RayTracing::Demand ResolveRayTracingDemand();
        // The optional techniques `view` renders with this frame: what its
        // settings ask for and can run, less what the memory budget withheld.
        // For world code that reads a view's settings outside the view's frame.
        [[nodiscard]] static u32 RealizedMemoryTechniques(const RendererViewResident& view);
        // Whether any live view's settings select the deferred path.
        [[nodiscard]] static bool AnyViewRendersDeferred();

        [[nodiscard]] static GPUDrivenOcclusionPass* GetGPUOcclusionPass();
        // Deferred two-phase occlusion (#486). Exposes the deferred phase-2 pass
        // for submission-side routing; mirrors GetGPUOcclusionPass for the
        // forward path.
        [[nodiscard]] static DeferredGPUOcclusionPass* GetDeferredGPUOcclusionPass();

      private:
        // One camera and everything measured against it (ADR 0025). Reset is
        // assignment: `s_Data.View = {}` in Shutdown and ResetFrameCamera, so a
        // field added here cannot be missed by a reset list. Each scene view
        // (ADR 0026) has one, inside its RendererViewResident.
        struct RendererViewState
        {
            // True once OcclusionHZB has been generated at least once — guards
            // the first frame, where no retained depth exists yet.
            bool OcclusionHZBValid = false;
            glm::mat4 ViewProjectionMatrix = glm::mat4(1.0f);
            // Inverse of the *world* view-projection (issue #429). The depth was
            // written by render-relative geometry (ndc = VP_rel * worldPos_rel),
            // and inverse(VP_world) * ndc == worldPos_ABSOLUTE, so depth-recon
            // consumers (decals, volumetric fog, underwater) get an absolute world
            // position for free — the same value the pre-#429 pipeline produced,
            // so their world-space UBO inputs stay unshifted. A consumer whose
            // *other* inputs are render-relative (deferred lighting: camera /
            // lights / shadow matrices) must instead subtract u_RenderOrigin from
            // the reconstructed position in-shader to match. See
            // docs/agent-rules/camera-relative-rendering.md.
            glm::mat4 InverseViewProjectionMatrix = glm::mat4(1.0f);
            glm::mat4 ViewMatrix = glm::mat4(1.0f);
            glm::mat4 ProjectionMatrix = glm::mat4(1.0f);
            // Camera-relative render origin for this frame (issue #429); see
            // GetRenderOrigin(). (0,0,0) within the first grid cell.
            glm::vec3 RenderOrigin = glm::vec3(0.0f);
            // Frustum of the CULLING camera — derived from
            // CullViewProjectionMatrix, NOT ViewProjectionMatrix (issue #726).
            Frustum ViewFrustum;
            glm::vec3 ViewPos{ 0.0f };
            glm::vec3 PreviousViewPos{ 0.0f };
            f32 PreviousPixelsPerMetre = 0.0f; // GetPreviousViewPixelsPerMetre
            bool HasPreviousViewPosition = false;
            f32 CameraNearClip = 0.1f;
            f32 CameraFarClip = 1000.0f;
            // ---- Culling camera (issue #726) ------------------------------
            // Mirrors the render camera above one-for-one. RefreshCullingCamera()
            // copies render -> cull every frame while CullingCameraFrozen is
            // false, so these are the same matrices in the normal case and the
            // frozen ones the moment the observer is switched on. World space,
            // like their render twins; the render-relative copies are derived
            // where they are uploaded.
            bool CullingCameraFrozen = false;
            glm::mat4 CullViewMatrix = glm::mat4(1.0f);
            glm::mat4 CullProjectionMatrix = glm::mat4(1.0f);
            glm::mat4 CullViewProjectionMatrix = glm::mat4(1.0f);
            glm::vec3 CullViewPos = glm::vec3(0.0f);
            f32 CullNearClip = 0.1f;
            f32 CullFarClip = 1000.0f;
            // The culling camera's PREVIOUS-frame view-projection, i.e. the VP
            // the retained Hi-Z pyramid was rendered with. Deliberately NOT
            // PrevViewProjectionMatrix: that one is motion-vector history and
            // must keep tracking the render camera or TAA / motion blur break.
            // Frozen together with the pyramid itself — see
            // GenerateOcclusionHZB(), which stops regenerating while frozen so
            // the depth the occlusion cull tests against stays the depth the
            // frozen camera actually rendered.
            glm::mat4 CullPrevViewProjectionMatrix = glm::mat4(1.0f);
            // Render-origin-relative derivations of the above, recomputed once
            // per frame in PrepareFrame and consumed by the GPU cull dispatches
            // (which read render-relative instance transforms, issue #429).
            // Derived centrally rather than at each dispatch so the three cull
            // shaders cannot disagree about which origin they were shifted by.
            glm::mat4 CullViewProjectionRelative = glm::mat4(1.0f);
            glm::vec3 CullViewPosRelative = glm::vec3(0.0f);
            // x = |CullProjectionMatrix[1][1]| (cot(fovY/2)), y = near-plane
            // distance. The virtual-geometry cull's screen-error math needs both
            // and has no other route to the frozen projection.
            glm::vec2 CullProjParams = glm::vec2(1.0f, 0.1f);
            // Pixel-error mesh-LOD selection inputs (issue #711), derived once per
            // frame in PrepareFrame from the CULLING camera + the render target.
            // Deliberately carries no view matrix: LOD must not move when the
            // camera merely rotates, so only position, FOV and resolution are
            // inputs. Culling camera rather than render camera for the same reason
            // CullViewPos is used for LOD today (issue #726) — a frozen cut must
            // keep the levels it was cut with.
            LODViewParams LODView;
            glm::mat4 PrevViewProjectionMatrix = glm::mat4(1.0f);
            // The next frame has no previous camera pose of its own
            // (#1348): PrepareFrame aliases the previous view-projection and
            // jitter to the current ones. Object history belongs to the scene. True
            // on a fresh renderer, whose identity "previous" VP is no pose.
            bool MotionHistoryResetPending = true;
            // Unjittered camera projection observed at BeginScene. A bitwise
            // change is an explicit temporal discontinuity (FOV/projection mode,
            // near/far plane); per-frame jitter is applied later and excluded.
            glm::mat4 TemporalProjectionMatrix = glm::mat4(1.0f);
            bool HasTemporalProjectionMatrix = false;
            glm::vec2 CurrJitterUV = glm::vec2(0.0f);
            glm::vec2 PrevJitterUV = glm::vec2(0.0f);
            // FSR2 temporal upscaling (#684).
            //
            // `TemporalUpscaleActive` is the ONE authoritative answer to "is FSR2
            // running this frame", derived once per frame at the top of
            // `RenderPipeline::PrepareFrame(...)` from the settings AND from
            // whether the backend can actually do it. Everything downstream —
            // the jitter branch below, the EASU/FSR2/TAA/Upscaler enable calls,
            // the blackboard resource declaration and the pipeline fingerprint —
            // reads this rather than re-deriving it, because re-deriving it is
            // how one site ends up disagreeing with another and the frame ends up
            // jittered with nothing accumulating it.
            //
            // `TemporalUpscaleJitterPixels` is the sub-pixel offset actually
            // baked into ProjectionMatrix this frame, in RENDER-resolution
            // pixels. FSR2 subtracts exactly this value, so it is passed to the
            // pass rather than recomputed there.
            bool TemporalUpscaleActive = false;
            UpscaleResolutionState UpscaleResolution;
            glm::vec2 TemporalUpscaleJitterPixels = glm::vec2(0.0f);
        };

        // What a loaded world put in the renderer and what is measured against
        // it (ADR 0025). Advanced once per physical frame; reset by assignment
        // in ResetSceneState and Shutdown, never by a view.
        struct RendererSceneState
        {
            // The next frame has no previous object pose (#1348): PrepareFrame
            // asks GPU Scene to forget motion history. True
            // for a fresh renderer and after ResetSceneState; the camera half is
            // RendererViewState::MotionHistoryResetPending.
            bool PoseHistoryResetPending = true;
            // Direction of the scene's primary (first) directional light. Used
            // by the fog/atmosphere sun-direction derivation; defaults to
            // straight-down when the scene has no directional light.
            glm::vec3 PrimaryDirectionalLightDir = glm::vec3(0.0f, -1.0f, 0.0f);
            glm::vec3 PrimaryDirectionalLightRadiance = glm::vec3(0.0f);
            // Volumetric cloudscape / atmosphere per-frame state (issue #633).
            // Cloudscape: scene-published snapshot (see SetCloudscapeState).
            // CloudWindOffset/CloudTime: wind-advection accumulators shared by
            // the raymarch pass and the cloud-shadow compute so both sample
            // the field at the same scroll position (advanced once per frame
            // in RenderPipeline::UploadExecutionState from the wind settings).
            CloudscapeRenderState Cloudscape;
            UnderwaterFogState UnderwaterFog{};
            // Boat / actor wake foam (issue #967). Written each frame by
            // Scene::ProcessScene3DSharedLogic from the dominant enabled
            // WaterComponent, read by RenderPipeline to drive the disturbance
            // compute. Reset to defaults (disabled) by BeginScene when the
            // scene stops publishing, so a scene with no water cannot inherit
            // the previous one's wake settings.
            WaterDisturbanceSettings WaterDisturbance;
            // Advected open-ocean foam (issue #1034, §2.2), published the
            // same way and reset the same way. Separate from the wake
            // settings above because the two gate independently: a scene
            // can advect whitecaps with no boat in it, and a boat can wake
            // a Gerstner sea that has no fold signal to advect.
            WaterFoam::WaterFoamSettings WaterFoamAdvection;
            // Boat / actor wake SHAPE settings (issue #968), published the same
            // way and reset to the disabled default by BeginScene for the same
            // reason: a scene with no water must actively clear the wake rather
            // than inherit the previous scene's.
            WaterWakeSettings WaterWakeShape;
            // The scene's render settings (#1689): authored per scene, stored
            // in its file, published by SceneTransition when a host makes the
            // scene the one it draws (and by Scene::OnRuntimeStart /
            // OnSimulationStart after their reset), and the four weather ones
            // driven every tick by a WeatherStateComponent. One world,
            // whatever looks at it. Reset here so a scene that never publishes
            // fog does not draw the previous one's. In the editor this copy is
            // the open scene's edit buffer: the panels write it and a save
            // captures it back (SceneRenderSettings::CaptureRenderer).
            SnowSettings Snow;
            Ref<SnowSurfaceMap> SnowSurface;
            // Skin scattering (issue #1241). A sibling of Snow rather than a
            // member of it: the two share a UBO BINDING and nothing else — snow
            // blurs the combined scene colour through its own alpha mask, skin
            // diffuses the separated diffuse half through an authored profile.
            SkinDiffusionSettings SkinDiffusion;
            FogSettings Fog;
            // The light of a computed sky (issue #2190), published each frame by
            // Scene::LoadAndRenderSkybox. While there is one, fog takes its colour
            // from it, by day and by night, and FogSettings::Color stands aside.
            SkyLightState Sky;
            // Share of FogSettings::LowSunDensity in force, 0 while the sun is high and 1
            // while it is low or down (Ephemeris::LowSunShare). 0 without a clock.
            f32 FogLowSun = 0.0f;
            // See SetOvercast.
            f32 Overcast = 0.0f;
            f32 ClosedSkyShade = 1.0f;
            glm::vec3 OvercastLight{ 0.0f, 1.0f, 0.0f };
            // Part of FogSettings::AirShare in force. The share is a clear day's: weather adds
            // drops and flakes, not air, so in thicker haze the same air is a smaller part
            // (WeatherSystem::CleanAirLeft). 1 without a weather director.
            f32 FogAirLeft = 1.0f;
            // The scene rewrote the environment's textures in place this frame
            // (a time-of-day sky's live sky and IBL blend, issue #1993): same
            // handles, new content, so the environment record does not change
            // and only this tells the path tracer to restart its accumulation.
            bool EnvironmentContentChanged = false;
            WindSettings Wind;
            SnowAccumulationSettings SnowAccumulation;
            SnowEjectaSettings SnowEjecta;
            PrecipitationSettings Precipitation;
            // Global IBL fallback (from scene's EnvironmentMap)
            RHI::ResourceHandle GlobalIrradianceMapID{};
            RHI::ResourceHandle GlobalPrefilterMapID{};
            RHI::ResourceHandle GlobalBRDFLutMapID{};
            RHI::ResourceHandle GlobalEnvironmentMapID{};
            // Native siblings of the three above that RenderPipeline imports
            // into the render graph. Set from the same SetGlobalIBL call so the
            // two spellings cannot describe different textures.
            f32 GlobalIBLIntensity = 1.0f;
        };

        // One frame's hand-offs from the scene and the editor (ADR 0025):
        // published during the frame, drained or cleared at BeginScene, reset
        // by assignment in Shutdown.
        struct RendererFrameState
        {
            // See SetRayTracedShadowLightRequests (issue #1056).
            TArray64<RayTracedShadowLightRequest> RayTracedShadowLightRequests;
            // See SetGroomStrandRequests (issue #1246).
            TArray64<GroomStrandRequest> GroomStrandRequests;
            // See RequestSceneTemporalResolve (issue #1429). Pending is what the
            // scene published for the NEXT BeginScene; the other two are this
            // frame's latched answer.
            u32 PendingSceneTemporalResolveGrooms = 0;
            u32 SceneTemporalResolveGrooms = 0;
            bool EngineTAAWanted = false;
            bool GPUSceneExtractionActive = false;
            // This frame's draw links (GPUScene/GPUSceneDrawLink.h). Cleared at
            // BeginGPUSceneExtraction, appended during submission, resolved
            // once in EndScene. Kept as a vector because a link index is a
            // plain position: the table is never reordered.
            TArray64<GPUSceneDrawLink> GPUSceneDrawLinks;
            TArray<FoliageParentUpload> FoliageParents;
            TArray<Ref<PendingInstanceCull>> PendingInstanceCulls;
            bool GPUSceneDrawLinksResolved = false;
            u32 GPUSceneLinkedDraws = 0;
            u32 GPUSceneUnlinkedDraws = 0;
            Statistics Stats;
            u32 CommandCounter = 0;
            // Auxiliary mesh-caster sink (issue #705) — see SetAuxCasterSink.
            // Non-owning; null except while a bake path is collecting.
            TArray<DDGIMeshCaster>* AuxCasterSink = nullptr;
            // Sphere-proxy AO occluder collection (issue #710). Armed for the
            // frame by RenderPipeline::PrepareFrame when the proxy pass is on,
            // filled through AddDDGICaster during scene traversal, and drained
            // in ConfigurePassesForFrame.
            //
            // It rides the DDGI caster funnel rather than the shadow-caster one
            // for the reason SubmitDDGICasterIfCollecting states about itself:
            // DDGI casters are deliberately NOT gated on the shadow toggle,
            // because geometry has to occlude whether or not an artist asked it
            // for a shadow. Sphere-proxy AO needs exactly that guarantee, and it
            // needs the other property both lists share — neither is
            // view-frustum culled, and a proxy that vanished with its object
            // would defeat the whole feature.
            bool AOProxyCollecting = false;
            TArray64<BoundingBox> AOProxyBounds;
            // See SubmitAmbientOccluders (#2359).
            TArray<AmbientOccluder> AmbientOccluders;
            // Nearest water-surface depth texture for underwater fog (§7.2);
            // published by WaterRenderPass, consumed by ToneMap. 0 = no water.
            RHI::ResourceHandle WaterSurfaceDepthTextureID{};
            // Planar-reflection colour texture published by
            // PlanarReflectionRenderPass, sampled by WaterRenderPass. 0 = none.
            RHI::ResourceHandle PlanarReflectionTextureID{};
            // Per-frame planar-reflection request from Scene.cpp (dominant water
            // surface), forwarded to PlanarReflectionRenderPass at EndScene.
            glm::vec4 PlanarReflectionPlane{ 0.0f, 1.0f, 0.0f, 0.0f };
            bool PlanarReflectionEnabled = false;
            f32 PlanarReflectionIntensity = 1.0f;
            f32 PlanarReflectionDistortion = 0.0f;
            bool ParallelSubmissionActive = false;
            TArray64<i32> SelectionOutlineEntityIDs;
            RenderCallback PendingParticleRenderCallback;
            RenderCallback PendingUICompositeRenderCallback;
            TArray64<FluidRenderData> PendingFluidDraws; // #630, drained by ConfigurePassesForFrame
        };

        // The renderer's frame clock (ADR 0025): the sampling-sequence indices
        // and time accumulators the WORLD owns, with their baselines. Advanced
        // once per physical frame, by the frame's primary view; restarted by
        // ResetFrameSequences, reset in Shutdown. A scene change does not
        // restart it. The sequences that pace one view's own accumulation (its
        // jitter, its cloud and fog reprojection, its exposure) are in
        // RendererViewClock.
        struct RendererFrameClock
        {
            glm::vec2 CloudWindOffset{ 0.0f, 0.0f };
            f32 CloudTime = 0.0f;
            // Previous Time::GetTime() sample for the cloud dt (mockable via
            // Time::SetMockTime, unlike a steady_clock time point — the
            // determinism hook the visual-evidence goldens rely on).
            f32 CloudPrevTimeSeconds = 0.0f;
            // Previous Time::GetTime() samples for the mockable per-frame dt
            // idiom (RenderPipeline.cpp's SampleMockableDt, issue #974) —
            // members rather than function-local statics so
            // Renderer3DLifecycle's Init/Shutdown reset them and a renderer
            // re-init in one process cannot leak a stale sample.
            f32 FogPrevTimeSeconds = 0.0f;
            f32 MountainShadePrevTimeSeconds = 0.0f;
            f32 WindPrevTimeSeconds = 0.0f;
            // The instant of the last published wind, and whether it was
            // published ahead of the frame now being built (PublishWind).
            f32 WindTime = 0.0f;
            bool WindPublished = false;
            f32 FogTime = 0.0f;
            // Previous Time::GetTime() sample for the wake field's dt — the same
            // mockable-clock trick CloudPrevTimeSeconds uses, so
            // Time::SetMockTime freezes the decay for deterministic golden
            // captures instead of decaying by however long the last frame took.
            f32 WaterDisturbancePrevTimeSeconds = 0.0f;
            // Engine-wide counter for the shared blue-noise sampler (issue
            // #706), advanced once per frame in RenderPipeline regardless of
            // which passes are enabled — see the comment at the increment for
            // why it must NOT be conditional the way the two indices above are.
            // Wrapped to 2^20 so it stays exactly representable in the f32 the
            // SSR / SSGI params blocks carry it in.
            u32 StochasticFrameIndex = 0;
            // The run ResetFrameSequences last started (#1348); 0 for a fresh
            // renderer. Reported by GetFrameSamplingContext only.
            u32 FrameSequenceSeed = 0;
            // The seed's toroidal shift of the TAA Halton jitter (#1348): zero
            // for seeds 0..7, so seed 0 stays the fresh renderer.
            glm::vec2 TAAJitterRotation{ 0.0f };
        };

        // The sequences that pace ONE view's own temporal accumulation (ADR
        // 0026). Each advances once per frame the view renders, so a view
        // rendered beside another steps exactly as it does alone. Not part of
        // RendererViewState: a camera reset (ResetFrameCamera) leaves them, as
        // it always left the frame clock they came from. ResetFrameSequences
        // restarts them on every view.
        struct RendererViewClock
        {
            // TAA projection jitter state (Halton(2,3) sub-pixel sequence).
            // `RenderPipeline::PrepareFrame(...)` samples the next Halton pair
            // when EngineTAAWanted (the user OR a scene request, #1429) and
            // bakes it into `ProjectionMatrix` (and therefore
            // `ViewProjectionMatrix`), so all downstream passes observe the
            // jittered camera consistently.
            //
            // CurrJitterUV is the offset that jitter puts on every vertex, in
            // VELOCITY units (the uploaded projection's NDC times 0.5,
            // TemporalUpscalePolicy::ProjectionJitterVelocityOffset), and
            // PrevJitterUV the previous frame's, rotated with
            // PrevViewProjectionMatrix at the end of the frame. Both reach the
            // camera block (CameraUBO::JitterUV) and the motion-blur block, and
            // every velocity writer subtracts them (#1552): static content
            // writes zero. Without a jitter both stay at zero.
            u32 TAAJitterFrameIndex = 0;
            u32 TemporalUpscalePhaseIndex = 0;
            // The cloudscape's and the froxel fog's reprojection phases. The
            // TIME those effects animate with is the world's (RendererFrameClock).
            u32 CloudFrameIndex = 0;
            u32 FogFrameIndex = 0;
            // Previous Time::GetTime() sample for this view's eye-adaptation
            // step (RenderPipeline.cpp's SampleMockableDt): a view adapts by the
            // time since IT last rendered, whatever rendered in between.
            f32 AutoExposurePrevTimeSeconds = 0.0f;
            // Wall-clock baseline of the temporal upscaler's frame delta, which
            // paces how fast its locks decay; unset until the view's first frame.
            std::chrono::steady_clock::time_point TemporalUpscalePrevTime{};
            bool HasTemporalUpscalePrevTime = false;
            // The physical frame this view last rendered in (0: never), whether
            // it was that frame's primary view, and how many it has rendered.
            u64 LastRenderedFrameSerial = 0;
            u64 FramesRendered = 0;
            bool WasPrimary = false;
            // BeginScene of the frame in progress, and the wall time the last
            // finished one took (RenderViewInfo::LastFrameCpuMs).
            std::chrono::steady_clock::time_point FrameBegan{};
            f64 LastFrameCpuMs = 0.0;
        };

        // What ONE view last reported about its own graph (ADR 0026). A latch
        // every view shared would flip each time two views of different
        // configuration alternated: the log line it guards would repeat every
        // frame, and outside Dist the compiled-hazard validation behind the
        // build-stats latch would run every view frame instead of once per
        // change. Reset is assignment (Shutdown).
        struct RendererViewReported
        {
            RenderGraph::FrameBuildStats BuildStats{};
            bool HasBuildStats = false;
            // The temporal-upscale fallback reason last logged; -1: none yet.
            i32 UpscaleFallbackReason = -1;
            // The ambient-occlusion output state last traced; -1: none yet.
            i32 GraphAOTechnique = -1;
            i32 RequestedAOTechnique = -1;
            bool SSAOEnabled = false;
            bool GTAOEnabled = false;
            bool SSAOReady = false;
            bool GTAOReady = false;
            bool AOHandleValid = false;
        };

        // The decal-visibility probe's two-frame query ring (olo_decal_visibility).
        // Per view: a ring two views shared would answer one view with the
        // other's occlusion result.
        struct DecalVisibilityFrame
        {
            i32 EntityID = -1;
            bool Submitted = false;
            bool DrawIssued = false;
            bool ReceiverQueryIssued = false;
            bool QueryIssued = false;
        };

        // A view's memory-admission state (issue #1343).
        struct RendererViewMemoryQuality
        {
            // The realized configuration the view's resources were last built
            // for: what its last completed frame rendered with.
            std::optional<MemoryQualityConfig> Allocated;
            // What that frame measured of the owners no formula prices.
            ViewMemoryInventory Inventory;
            u32 FramesSinceMeasured = 0;
            // What the frame now open renders with.
            std::optional<MemoryQualityConfig> FrameRealized;

            // The requested values of the settings the realized configuration
            // replaces while the view's frame is open.
            struct SavedRequest
            {
                bool Active = false;
                u32 MsaaSamples = 1;
                bool SSGIHalfResolution = true;
                bool ReSTIRGI = false;
                bool ReSTIRDI = false;
                bool ReSTIRPT = false;
                bool RayTracedReflections = false;
                bool SSGI = false;
                bool SSR = false;
                bool MotionBlur = false;
                bool DepthOfField = false;
                bool Bloom = false;
                u32 TransientPoolSpare = 2;
                bool ShadowTechniqueReplaced = false;
                ShadowTechnique RequestedShadowTechnique = ShadowTechnique::ShadowMap;
            };
            SavedRequest Saved;
        };

        // A texture reload waiting for room (#1764).
        struct PendingTextureReload
        {
            Ref<Texture2D> Texture;
            Texture2D::DecodedImage Image;
            u64 NewBytes = 0;
            u64 ReleasedBytes = 0;
            u64 UploadBytes = 0;
        };

        // The renderer's memory-admission state (issue #1343): one governor for
        // every view, so device-level (ADR 0025).
        struct RendererMemoryAdmissionState
        {
            // Reloads waiting for room, oldest first. A std::vector: each holds a Ref and
            // a pixel array, which TArray would relocate bitwise.
            std::vector<PendingTextureReload> PendingReloads;
            DeferredReloadStats ReloadStats;
            // Running total of the net bytes landed reloads added (MemoryAdmissionInput).
            u64 LandedReplacementBytes = 0;
            RendererMemoryGovernor Governor;
            // Renderer3D::SetMemoryBudgetOverride.
            std::optional<u64> BudgetOverrideBytes;
            // The device's own budget, polled (ObserveMemoryBudget).
            bool DevicePolled = false;
            u32 TicksSincePoll = 0;
            std::optional<u64> DeviceBudgetBytes;
            u64 DeviceUsageBytes = 0;
            u64 TrackedResidentAtPoll = 0;
            MemoryBudgetSource DeviceBudgetSource = MemoryBudgetSource::None;
            // The most optional groom / vegetation detail seen resident.
            u64 KnownOptionalDetailBytes = 0;
            // Reused every tick.
            MemoryAdmissionInput Input;
        };

        // Everything ONE scene view owns (ADR 0026). The active view's copy IS
        // the base sub-object of s_Data, so `s_Data.View`, `s_Data.RGraph`,
        // `s_Data.Settings` and the rest name the active view's state and no
        // reader changes when a second view exists. Every other view's copy is
        // parked in its slot. Activating a view moves this whole struct out and
        // the target's in, so a member added here belongs to a view without
        // being named anywhere else. Whatever is NOT here is shared by every
        // view: device objects, the scene, the frame's hand-offs and the frame
        // clock.
        //
        // Move-only. The members that cannot move (the light grid and the
        // shadow maps hold pointers into themselves) are held by pointer, which
        // also keeps their addresses stable for the passes that hold them.
        struct RendererViewResident
        {
            RendererViewResident();
            ~RendererViewResident();
            RendererViewResident(RendererViewResident&&) noexcept;
            RendererViewResident& operator=(RendererViewResident&&) noexcept;
            RendererViewResident(const RendererViewResident&) = delete;
            RendererViewResident& operator=(const RendererViewResident&) = delete;

            RendererViewState View;
            RendererViewClock ViewClock;
            RendererViewReported Reported;
            RendererViewMemoryQuality MemoryQuality;

            // Renderer settings (path selection, culling toggles, etc.) and the
            // post-process stack. A view created later starts with a copy.
            RendererSettings Settings;
            PostProcessSettings PostProcess;

            // The view's frame graph, with its TemporalHistoryRegistry bound to
            // the view's id, and every pass object of its pipeline.
            Ref<RenderGraph> RGraph;
            std::unique_ptr<RenderPipeline> Pipeline;
            // RenderingPath the current RenderGraph topology was built for.
            // Compared against Settings.Path in ApplyRendererSettings to
            // detect a mode switch and trigger ConfigureRenderGraph.
            // Initialised to a sentinel so the first ConfigureRenderGraph
            // in SetupRenderGraph always runs.
            RenderingPath ActiveGraphPath = static_cast<RenderingPath>(0xFF);
            AOTechnique ActiveGraphAOTechnique = static_cast<AOTechnique>(0xFF); // sentinel: never configured

            // Persistent Hi-Z occlusion pyramid (#431). A max-reduction depth
            // pyramid regenerated at the end of every EndScene from this frame's
            // scene depth and RETAINED across frames, so the GPU instance cull —
            // dispatched at submission time, before this frame's depth exists —
            // can additionally reject instances hidden behind last frame's
            // depth. It holds the depth THIS view rendered; View.OcclusionHZBValid
            // and View.CullPrevViewProjectionMatrix describe it.
            HZBGenerator OcclusionHZB;
            // Master toggle for the HZB occlusion path. Off by default: it
            // trades a one-frame-latent, conservative occlusion test for the
            // possibility of transient disocclusion popping on fast camera cuts
            // (the two-pass refinement that removes the popping is a documented
            // follow-up). Mirrors RendererSettings::HZBOcclusionCullingEnabled.
            bool HZBOcclusionCullingEnabled = false;
            // Device-Z slack subtracted before an instance is rejected as
            // occluded. Larger = more conservative (fewer false culls).
            f32 HZBOcclusionDepthBias = 0.0f;

            // What ApplyRendererSettings derives from Settings.
            bool FrustumCullingEnabled = true;
            bool DynamicCullingEnabled = true;
            bool DepthPrepassEnabled = false;
            bool DepthAwareClusterCullingEnabled = true;
            bool OcclusionCullingEnabled = false;
            // Editor-only features gated behind opt-in flags
            bool EnableSelectionOutline = false;

            // Forward+ light culling: the light grid is sized by this view's
            // resolution and filled from its camera.
            std::unique_ptr<TiledForwardPlus> ForwardPlus;

            // Shadow mapping. The cascades are fitted to this view's frustum,
            // and the virtual shadow map marks its pages from this view's depth
            // one frame ahead of the shadow pass that renders them.
            std::unique_ptr<ShadowMap> Shadow;

            i32 DecalVisibilityTarget = -1;
            u32 DecalVisibilityWriteBuffer = 0;
            bool DecalVisibilityQueriesInitialized = false;
            std::array<RHI::ResourceHandle, 2> DecalReceiverIntersectionQueries{};
            std::array<RHI::ResourceHandle, 2> DecalVisibilityQueries{};
            std::array<DecalVisibilityFrame, 2> DecalVisibilityFrames{};
            DecalVisibilityObservation LastDecalVisibilityObservation{};
            i32 LastDecalVisibilityEntity = -1;
            // Frames since the last ObserveDecalVisibility call; the
            // diagnostic disarms itself at kDecalVisibilityIdleFrames.
            u32 DecalVisibilityIdleFrames = 0;
        };

        // One step of the world (ADR 0026). Opened by BeginFrame, or by a
        // BeginScene that finds none open; every BeginScene inside it renders
        // one view of the same frame.
        struct RendererPhysicalFrame
        {
            // Counts frames since Init. 0: none has been opened yet.
            u64 Serial = 0;
            // Monotonic pose-history reset generation shared by every reset
            // path (PrepareFrame's PoseHistoryResetPending handling after
            // ResetFrameSequences / ResetSceneState, and ShiftOriginPoseHistory
            // on floating-origin rebases). Kept here rather than in
            // RendererSceneState so ResetSceneState never resets it back to a
            // value a surviving consumer (e.g. CrowdRenderer) already cached.
            u64 PoseHistoryResetGeneration = 0;
            bool Open = false;
            // Opened by BeginFrame rather than by a lone BeginScene, which
            // closes its own frame in EndScene.
            bool Explicit = false;
            // Between BeginScene and EndScene.
            bool InScene = false;
            // Whether that scene is the frame's first view.
            bool InPrimaryView = false;
            u32 ViewsBegun = 0;
            // The camera-relative origin every view of this frame renders
            // about: the primary view's. The GPU Scene records and the
            // acceleration structures are encoded against one origin a frame.
            glm::vec3 RenderOrigin = glm::vec3(0.0f);
            // The frame's GPU Scene records have been committed, so a later
            // view links its draws to them instead of extracting again.
            bool SceneExtracted = false;
            // A view of this frame is linking draws to the committed records.
            bool LinkingDraws = false;
            // The scene that extracted, and whether another scene's view in the
            // same frame has been reported (once per renderer run).
            u64 SceneOwnerToken = 0;
            bool ReportedForeignScene = false;
            // FrameResourceManager::BeginFrame ran for this frame, so its
            // EndFrame is owed when the frame closes.
            bool FrameResourcesBegun = false;
            SceneAdvanceCounters Counters;
        };

        // One view's slot. `Parked` holds the view's state while another view
        // is active. While this view is the active one its state is in s_Data
        // and `Parked` is moved-from: it owns no object and is not read.
        struct RendererViewSlot
        {
            RenderViewId Id{};
            FString DebugName;
            // Open ScopedViews that will make this view active again when they
            // close. DestroyView refuses the view while there is one.
            u32 ScopesReturningHere = 0;
            RendererViewResident Parked;
        };

        struct Renderer3DData : RendererViewResident
        {
            Renderer3DData();
            ~Renderer3DData();

            // Every live view, the main view first. See RendererViewResident.
            // A std::vector on purpose: TArray relocates its elements bitwise,
            // and a slot holds a whole RendererViewResident (passes, a light
            // grid, shadow maps, settings), whose relocatability nothing
            // derives member by member. std::vector move-constructs, which the
            // resident defines.
            std::vector<RendererViewSlot> Views;
            RenderViewId ActiveView{};
            u64 NextViewId = 1;
            RendererPhysicalFrame PhysicalFrame;
            RendererMemoryAdmissionState MemoryAdmission;

            Ref<Mesh> CubeMesh;
            Ref<Mesh> SphereMesh; // Unit-radius icosphere for DrawSphere / joint markers
            Ref<Mesh> QuadMesh;
            Ref<Mesh> SkyboxMesh;
            Ref<Mesh> LineQuadMesh; // Cached unit-length quad for debug lines
            Ref<Shader> LightCubeShader;
            Ref<Shader> QuadShader;
            Ref<Shader> PBRShader;
            Ref<Shader> PBRSkinnedShader;
            Ref<Shader> PBRMultiLightShader;
            Ref<Shader> PBRMultiLightSkinnedShader;
            Ref<Shader> PBRGBufferShader;        // Deferred: PBR_GBuffer.glsl
            Ref<Shader> PBRGBufferSkinnedShader; // Deferred: PBR_GBuffer_Skinned.glsl
            Ref<Shader> SkyboxShader;
            Ref<Shader> SkyboxGBufferShader;    // Deferred: Skybox_GBuffer.glsl (emissive unlit)
            Ref<Shader> LightCubeGBufferShader; // Deferred: LightCube_GBuffer.glsl (emissive unlit)
            Ref<Shader> InfiniteGridShader;
            Ref<Shader> InfiniteGridGBufferShader; // Deferred: InfiniteGrid_GBuffer.glsl (emissive unlit)
            Ref<Shader> ForwardPlusDebugShader;
            Ref<VertexArray> FullscreenQuadVAO; // Fullscreen quad for grid and post-processing
            SceneBindingUBOs SharedSceneUBOs;
            Ref<UniformBuffer> MultiLightBuffer;
            Ref<UniformBuffer> BoneMatricesUBO;
            Ref<UniformBuffer> PrevBoneMatricesUBO;
            // Per-draw instance data SSBO at ShaderBindingLayout::SSBO_INSTANCE_DATA
            // (= 15), indexed by gl_InstanceIndex in vertex stages and by the
            // flat `v_InstanceIndex` varying in fragment stages. Every
            // mesh-rendering shader reads its model transform from here; the
            // legacy ModelMatrixUBO at binding 3 has been retired.
            Ref<InstanceBuffer> ModelInstanceBuffer;

            // Stable CPU registries plus RHI-neutral instance/geometry SSBOs.
            // Value-owned so generations survive renderer restart resets.
            GPUScene SceneGPU;
            // The GPU path tracer's area-light table (#1055), gathered off the
            // same staging seam SceneGPU is fed from and committed right after
            // it in EndScene. Value-owned beside the scene for the same reason
            // the acceleration structures are.
            EmissiveTriangleTable PathTracerEmissive;
            // ...and its per-material texture table (the #805 capability for
            // ray-query shaders), resolved before the emissive table reads it.
            MaterialTextureTable PathTracerMaterialTextures;
            MaterialShaderHeapTable RasterMaterialTextures;
            // Acceleration structures over SceneGPU (#978). Value-owned beside
            // it for the same reason: a renderer restart must not strand the
            // BLAS table behind a dangling scene.
            RayTracing::RayTracingScene SceneRT;
            // The live-frame ray probe behind olo_rt_trace_ray (#607).
            // Value-owned beside SceneRT because it traces against SceneRT's
            // TLAS and has exactly its lifetime; its ring holds raw GPU
            // handles, so a restart that stranded one behind the other would
            // leak a fence and a buffer per session.
            RayTracing::RayTracingProbe ProbeRT;
            // See GetRayTracingDemand and ScopedRayTracingRequest (#2167).
            RayTracing::Demand RayTracingDemand;
            u32 RayTracingRequests = 0;
            // The deformed-vertex producer for animated surfaces (#1229).
            // Value-owned beside SceneRT for the same reason SceneRT is owned
            // beside SceneGPU: its buffers ARE what SceneRT's animated BLASes
            // are built from, so a restart that stranded one behind the other
            // would leave acceleration structures pointing at freed memory.
            //
            // Armed from SceneRT's capability at init, so it allocates nothing
            // on OpenGL or on any device without ray tracing.
            RayTracing::DeformedSurfaceCache DeformedSurfaces;
            RayTracing::VegetationSurfaceCache VegetationSurfaces;
            RayTracing::GroomSurfaceCache GroomSurfaces;
            // See TakePooledGroomRootTransforms (#1533 E1). Refilled at every
            // BeginScene from the requests it clears, so it never holds more
            // than one frame's arrays.
            TArray<TArray<GroomRootTransform>> GroomRootTransformPool;
            // See SetGroomCoatRebakePolicy (issue #1426).
            GroomCoatShadow::CoatRebakePolicy GroomCoatRebakePolicy;

            // GPU-side per-instance frustum cull pre-pass. Used by
            // `DrawMeshInstanced` when the input count crosses
            // `s_Data.GPUCullThreshold` — the cull compute moves the
            // per-instance sphere test off the CPU and produces a compacted
            // InstanceBuffer + indirect draw command for the actual draw.
            // Null when the compute shader failed to load (engine falls back
            // to the CPU loop in that case).
            Ref<class GPUFrustumCuller> GPUFrustumCuller;
            // Minimum input count required to route a DrawMeshInstanced
            // submission through the GPU cull path. Below this, the CPU
            // loop wins on launch overhead.
            u32 GPUCullThreshold = 1024;

            PostProcessGPUState PostProcessGPU;
            Ref<UniformBuffer> TerrainUBO;
            Ref<UniformBuffer> FoliageUBO;
            Ref<UniformBuffer> WaterUBO;
            SceneEffectsGPUState SceneEffectsGPU;
            Ref<UniformBuffer> DecalUBO;
            Ref<UniformBuffer> LightProbeVolumeUBO;
            Ref<StorageBuffer> LightProbeSHBuffer;
            Ref<UniformBuffer> LightmapUBO; // scene lightmap parameters (issue #439)
            // Dirty guard for UploadLightmapData: the caller uploads every
            // frame but the values only change on resolve/toggle, so skip the
            // redundant GL buffer write when the bytes match.
            ShaderBindingLayout::LightmapUBO LastLightmapUBO{};
            bool LightmapUBOUploaded = false;
            // 1x1x1 white RGBA16F placeholder published at TEX_LIGHTMAP when no
            // bake is resolved (issue #868). It must be a Texture2DArray, not
            // the plain WhiteTexture: TEX_LIGHTMAP's sampler became a
            // sampler2DArray when the atlas gained pages, and binding a
            // GL_TEXTURE_2D to a sampler2DArray unit is undefined. Owned here
            // (created in Init, released in Shutdown) rather than as a lazy
            // static — see docs/agent-rules/lazy-static-release-ownership.md.
            Ref<Texture2DArray> LightmapPlaceholderAtlas;

            // Debug lever: when false the render origin is pinned to (0,0,0) so
            // the renderer reverts to exact pre-#429 world-space behaviour.
            bool CameraRelativeEnabled = true;

            // Global resource registry for scene-wide resources like environment maps, shadows, etc.
            ShaderResourceRegistry GlobalResourceRegistry;

            // True once Init() has allocated the renderer's one-shot singletons
            // (FrameDataBufferManager, FrameResourceManager, command dispatch, …).
            // Distinct from IsInitialized(): Init() can legitimately run with a
            // 0x0 framebuffer (window not yet sized on the editor's OnAttach path),
            // in which case SetupRenderGraph early-outs and the Scene pass — and
            // therefore IsInitialized() — stays false until the first real
            // OnWindowResize completes the deferred graph build. This flag guards
            // Init() against being re-entered in that window, which would otherwise
            // re-run FrameDataBufferManager::Init() and trip its "already
            // initialized" assert. Reset in Shutdown().
            bool CoreInitialized = false;

            // Shadow mapping (the maps themselves are per view: RendererViewResident)
            Ref<Shader> ShadowDepthShader;
            Ref<Shader> ShadowDepthSkinnedShader;

            // Depth-prepass depth-only programs (see GetDepthPrepassShaderIDs)
            Ref<Shader> DepthPrepassShader;
            Ref<Shader> DepthPrepassSkinnedShader;
            Ref<Shader> DepthPrepassMaskShader;
            Ref<Shader> DepthPrepassMaskSkinnedShader;
            Ref<Shader> DepthNormalPrepassShader;
            Ref<Shader> DepthNormalPrepassSkinnedShader;
            Ref<Shader> DepthNormalPrepassMaskShader;
            Ref<Shader> DepthNormalPrepassMaskSkinnedShader;

            // Terrain
            Ref<Shader> TerrainPBRShader;
            Ref<Shader> TerrainGBufferShader; // Deferred: Terrain_GBuffer.glsl
            Ref<Shader> TerrainDepthShader;
            Ref<Shader> VoxelPBRShader;
            Ref<Shader> VoxelGBufferShader; // Deferred: Terrain_Voxel_GBuffer.glsl
            Ref<Shader> VoxelDepthShader;
            // Packed-quad greedy meshing siblings (issue #727) — same three
            // roles, instanced unit-quad vertex stage.
            Ref<Shader> VoxelGreedyPBRShader;
            Ref<Shader> VoxelGreedyGBufferShader;
            Ref<Shader> VoxelGreedyDepthShader;
            Ref<Shader> FoliageShader;
            Ref<Shader> FoliageGBufferShader; // Deferred: Foliage_Instance_GBuffer.glsl
            Ref<Shader> FoliageDepthShader;
            Ref<Shader> FoliageImpostorDepthShader;
            Ref<Shader> FoliageImpostorShader; // Octahedral impostor card (issue #433)
            // Deferred sibling of the impostor card (#1225). Without it the
            // canopy draws after DeferredLightingPass and never reaches
            // GBufferAlbedo / GBufferNormal, so SSAO / SSGI / SSR see no
            // canopy occluder at all.
            Ref<Shader> FoliageImpostorGBufferShader;
            // The forward depth-normal prepass twin of the impostor program
            // (issue #1474): Foliage_Impostor_DepthNormal.glsl. The instanced
            // program is its own prepass (#1840).
            Ref<Shader> FoliageImpostorDepthNormalShader;

            // Water
            Ref<Shader> WaterShader;
            // Depth-only variant for the surface-depth capture: shared
            // VS/TCS/TES displacement chain, no color outputs (#691).
            Ref<Shader> WaterDepthShader;

            // Decals
            Ref<Shader> DecalShader;
            Ref<Shader> DecalGBufferShader;
            Ref<Shader> DecalGBufferNormalShader;
            Ref<Shader> DecalGBufferRMAShader;
            Ref<Shader> DecalGBufferEmissiveShader;
            Ref<Mesh> DecalCubeMesh;
            Ref<Texture2D> WhiteTexture;      // 1x1 fallback for untextured decals (albedo, RMA)
            Ref<Texture2D> FlatNormalTexture; // 1x1 tangent-space (0,0,1) for a Normal decal with no map

            // The scene's render settings (snow, skin, fog, wind, weather) are
            // its publication and live in RendererSceneState (#1689). The
            // post-process stack is the view's configuration
            // (RendererViewResident).
            Ref<UniformBuffer> UnderwaterFogBuffer;
            bool WeatherPaused = false;

            // Skin profile identity table (issue #1231).
            SkinProfileTable SkinProfiles;
            // Leaf material identity table (issue #1234) — the other tenant of
            // the G-Buffer's three-bit profile-slot field.
            FoliageLeafProfileTable FoliageLeafProfiles;

            // Distance-impostor reflection probe arrays (issue #705)
            ReflectionProbeArray ReflectionProbes;

            // Driver-advertised MSAA sample-count caps, queried once in
            // Renderer3D::Init. Zero until queried. ApplyRendererSettings
            // clamps Settings.Deferred.MSAASampleCount to min(color, depth).
            // Exposed via GetMaxMSAASamples() so the editor panel can disable
            // unsupported combo entries rather than accepting silent clamps.
            u32 MaxMSAASamplesColor = 0;
            u32 MaxMSAASamplesDepth = 0;

            // The owned contexts every view shares (ADR 0025). The view's own
            // is the RendererViewResident base. Everything above this block is
            // a device object, a scene GPU resource with its own Shutdown, or
            // configuration.
            RendererSceneState Scene;
            RendererFrameState Frame;
            RendererFrameClock Clock;
        };

        static Renderer3DData s_Data;
        static ShaderLibrary m_ShaderLibrary;
    };
} // namespace OloEngine
