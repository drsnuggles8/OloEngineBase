#pragma once

#include "OloEngine/Renderer/RHI/RHITypes.h"
#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Renderer/GPUCache/GPUCircularBuffer.h"
#include "OloEngine/Renderer/GPUCache/GPUPagedCache.h"
#include "OloEngine/Renderer/IndexBuffer.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualGeometryPageStore.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMesh.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshGpuData.h"
#include "OloEngine/Renderer/VirtualGeometry/VirtualMeshProxy.h"

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <span>

namespace OloEngine
{
    class MeshSource;
    class StorageBuffer;

    // @brief Eviction policy adapter that lets VirtualMeshRegistry keep its
    // exact residency semantics (pinning, touched-this-frame protection,
    // frame-stamped LRU with lowest-page-index tie-break) while the slot
    // arena itself is managed by the shared GPUPagedCache substrate (#704).
    // The registry owns the page metadata the decision needs, so victim
    // selection is delegated back to it through m_SelectVictim; the per-object
    // bookkeeping hooks are no-ops because the registry stamps LastUsedFrame
    // itself in LoadPage/ProcessResidency.
    template<typename ObjectID>
    class VirtualPageEvictionPolicy
    {
      public:
        struct Handle
        {
        };

        explicit VirtualPageEvictionPolicy(u32 /*capacity*/) {}

        void SetVictimSelector(std::function<bool(ObjectID, ObjectID&)> selector)
        {
            m_SelectVictim = std::move(selector);
        }

        void OnAccess(Handle&) noexcept {}
        [[nodiscard]] Handle OnInsert(const ObjectID&) noexcept
        {
            return {};
        }
        void OnRemove(Handle&) noexcept {}

        [[nodiscard]] bool TrySelectVictim(const ObjectID& exclude, ObjectID& outVictim) noexcept
        {
            // An unwired selector would silently pin the cache at its current
            // contents (every allocation under pressure fails, geometry stays
            // at the coarse cut with no error anywhere) — fail loudly instead.
            OLO_CORE_ASSERT(m_SelectVictim, "VirtualPageEvictionPolicy used before SetVictimSelector");
            return m_SelectVictim && m_SelectVictim(exclude, outVictim);
        }

      private:
        std::function<bool(ObjectID, ObjectID&)> m_SelectVictim;
    };

    // Debug / test routing control for the compute software rasterizer.
    enum class VirtualSwRasterMode : u8
    {
        Auto = 0,          // route small-coverage clusters to the SW rasterizer
        ForceSoftware = 1, // route every (near-plane-safe) cluster through the SW rasterizer
        Disabled = 2       // hardware raster only
    };

    // Routing control for the HARDWARE half of the raster split (issue #813).
    // Orthogonal to VirtualSwRasterMode: this decides how hardware-routed
    // clusters are drawn, not which clusters are hardware-routed.
    enum class VirtualHwRasterMode : u8
    {
        Auto = 0,    // mesh-shader pipeline where the device + mesh support it, MDI otherwise
        ForceMdi = 1 // classic vertex-pipeline MDI only (the A/B + parity-test lever)
    };

    // Debug visualization written into the "VirtualGeometryDebug" capture target
    // by both raster paths (issue #629). Off = the main pass does no debug work.
    enum class VirtualDebugMode : u8
    {
        Off = 0,
        ClusterId = 1, // per-pixel cluster index hashed to a distinct colour
        Lod = 2,       // per-pixel cluster DAG level as a colour ramp
        Overdraw = 3   // per-pixel cluster fragment count as a heat ramp
    };

    // Where a streamable page's geometry is faulted in FROM (issue #1151).
    //
    // Memory is what every release before #1151 did and stays the default: the whole cooked
    // payload of every registered mesh lives in RAM and the residency system pages it into
    // the GPU arenas. The VRAM budget is honoured; the RAM ceiling is the scene.
    //
    // Disk hands the payload to VirtualGeometryPageStore at pool-rebuild time and drops the
    // in-memory copy, so a page fault is a real file read. That is what makes a scene larger
    // than RAM possible, and it is opt-in because it trades the read latency (counted, and
    // absorbed by the residency-clamped cut) for the ceiling.
    //
    // The switch is not symmetric, and deliberately so: a mesh whose payload has already been
    // spilled has no in-memory copy to go back to, so switching to Memory only affects meshes
    // registered afterwards. SetPageBacking says so out loud rather than pretending otherwise.
    enum class VirtualPageBacking : u8
    {
        Memory = 0,
        Disk = 1
    };

    // Streaming residency statistics (page pools, issue #629).
    struct VirtualResidencyStats
    {
        u32 TotalPages = 0;
        u32 ResidentPages = 0;
        u32 PinnedPages = 0;
        u32 BudgetSlots = 0;
        u64 PageUploads = 0;
        u64 PageEvictions = 0;
        // How many of the residency-request readback ring's slots (issue #719)
        // are still awaiting their fence. Saturated (== kResidencyReadbackSlots)
        // means a request snapshot is being skipped rather than applied late —
        // surfaced so that state is visible instead of just "requests are slow".
        u32 RequestReadbackSlotsInFlight = 0;

        // On-disk page streaming (issue #1151). The whole point of these is that an
        // asynchronous fault-in must never be able to look like "the geometry is just not
        // there": a page waiting on the disk is a NUMBER here, and a page that could not be
        // read is an error in the log plus a non-zero PageReadFailures forever after.
        bool StreamingFromDisk = false;
        u32 PageFaultsInFlight = 0; // reads queued or being served right now
        u32 PagesStaged = 0;        // read, waiting for a LoadPage to consume them
        u64 PageFaultsIssued = 0;
        u64 PageReadFailures = 0;
        // Pages whose read failed and which are therefore permanently non-resident. Their
        // clusters stay at a resident ancestor in the cut; the geometry is not silently gone,
        // it is coarser, and this says how much of it.
        u32 FailedPages = 0;
        u64 PageBytesRead = 0;
        u64 PageBytesSpilled = 0;
        u64 PageStagingBytes = 0;     // RAM the store currently holds for in-flight/ready pages
        u64 PageStagingPeakBytes = 0; // ...and the high-water mark, which is what bounds it
        // Pages read back that nobody consumed before the staged set hit its cap — the price
        // of a camera moving faster than the disk. They are simply re-read when requested
        // again, so this is a cost signal, not an error.
        u64 PageStagedDiscards = 0;
    };

    // Aggregate per-frame cluster-cull statistics, summed over every instance's
    // VirtualDrawArgs (issue #629). Read back from the GPU args buffer on demand
    // for the editor stats overlay / MCP inspection (a small blocking readback,
    // so only fetched when the overlay is open).
    struct VirtualCullStats
    {
        u32 InstanceCount = 0;
        u32 TestedClusters = 0;     // clusters the cull dispatched a thread for
        u32 CutSelected = 0;        // passed the view-dependent DAG-cut rule
        u32 HardwareDraws = 0;      // survivors routed to the hardware MDI path (both phases)
        u32 SoftwareRasterized = 0; // survivors routed to the compute SW rasterizer (both phases)
        // Two-phase occlusion (issue #682): clusters phase 1 found hidden by the
        // PREVIOUS frame's depth pyramid that phase 2 recovered against this
        // frame's — the disocclusion set. Already counted in the two totals above.
        u32 Phase2Recovered = 0;
        [[nodiscard]] u32 DrawnClusters() const
        {
            return HardwareDraws + SoftwareRasterized;
        }
    };

    // One virtual-mesh draw request for the current frame (produced by the Scene
    // VirtualMeshComponent loop via Renderer3D::SubmitVirtualMesh).
    struct VirtualMeshSubmission
    {
        AssetHandle Mesh = 0;
        glm::mat4 Transform{ 1.0f }; // absolute world transform (origin shift applied at upload)
        TArray<u32> PartDrawLinks;   // parallel to MaterialDataIndices, including rejected parts
        i32 EntityID = -1;
        f32 ErrorThresholdPixels = 1.0f;
        // One FrameDataBufferManager material slot PER PART (a multi-submesh mesh is one DAG
        // per submesh, each drawn as its own instance with its own material). Parallel to the
        // registry's part list for this mesh, so index i is the material for part i.
        TArray<u32> MaterialDataIndices;
        // Parallel to MaterialDataIndices: 1 when that part's material is alpha-masked/blended,
        // which forces its clusters onto the hardware raster path (the compute rasterizer
        // cannot run a cutout test — see VirtualInstanceGpuRecord::kFlagAlphaMasked).
        TArray<u8> PartAlphaMasked;
        // Parallel to MaterialDataIndices: 1 when that part's material is MaterialFlag::TwoSided,
        // so the hardware draw must not backface-cull it (the classic path does this in
        // Renderer3DDrawHelpers::BuildRenderState). Sponza's foliage is two-sided single-quad
        // geometry — culling it drops half of every leaf.
        TArray<u8> PartTwoSided;
        bool CastShadows = true;
        // Baked lightmap atlas region for this instance (issue #867): the same
        // encoded vec4 InstanceData::LightmapScaleOffset carries on the classic
        // path. All zeros is the "no lightmap" sentinel.
        //
        // One VirtualMeshComponent is one MeshSource and therefore one unwrap
        // and one region, so every part of a multi-submesh mesh shares it and
        // addresses its own charts through its own uv2 — exactly what the
        // classic path does across submeshes.
        glm::vec4 LightmapScaleOffset{ 0.0f };

        // This frame's bone palette for a SKINNED instance, empty otherwise
        // (issue #1150). Indexed by the same bone id the cooked skin bindings
        // carry — i.e. exactly Skeleton::m_FinalBoneMatrices and its previous-
        // frame twin, handed over as-is rather than re-derived here.
        //
        // The two must be the same length or the previous set is IGNORED and the
        // current one stands in for it, which reads as zero bone motion — the
        // same degrade Renderer3D applies to the classic path's PrevBoneMatrices
        // on a first frame. A mismatched pair would otherwise pair bone i's
        // current matrix with bone j's previous one and write motion vectors
        // that smear the character across the screen.
        TArray<glm::mat4> BoneMatrices;
        TArray<glm::mat4> PrevBoneMatrices;

        [[nodiscard]] bool IsSkinned() const
        {
            return !BoneMatrices.IsEmpty();
        }
    };

    template<>
    struct TIsTriviallyRelocatable<VirtualMeshSubmission>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::Mesh)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::Transform)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::PartDrawLinks)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::EntityID)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::ErrorThresholdPixels)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::MaterialDataIndices)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::PartAlphaMasked)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::PartTwoSided)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::CastShadows)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::LightmapScaleOffset)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::BoneMatrices)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshSubmission::PrevBoneMatrices)>::Value;
    };

    // @brief GPU residence for every registered virtual mesh (issue #629).
    //
    // Owns the pooled cluster/group/vertex/index SSBOs shared by all virtual
    // meshes, plus the per-frame instance/command/args/visible buffers the cull
    // compute writes and the hardware MDI path consumes. The layout keeps every
    // registered mesh fully resident; the streaming slice replaces the all-
    // resident pools with budgeted page pools.
    //
    // Threading: registration and GL calls must happen on the render thread with
    // a live GL context (same contract as GPUFluidSolver). CPU-only paths
    // (Register* building/packing) are context-free until PrepareFrame uploads.
    class VirtualMeshRegistry
    {
      public:
        // One PART of a registered mesh: the DAG for a single submesh. A single-submesh mesh
        // has exactly one. Parts of the same mesh are CONTIGUOUS in m_Entries (see MeshParts),
        // which is what lets the pool packing below stay completely part-agnostic — it just
        // walks m_Entries and never needs to know which mesh an entry came from.
        struct MeshEntry
        {
            VirtualMeshGpuData Packed; // mesh-local records (bases applied at pool upload)
            u32 ClusterBase = 0;
            u32 GroupBase = 0;
            u32 VertexBase = 0;
            u32 IndexBase = 0;
            u32 LevelCount = 0;
            u32 SourceTriangleCount = 0;
            u32 SubmeshIndex = 0; // submesh this part was built from
            bool Valid = false;   // false = build failed (unsupported source); submissions are skipped
            // Every cluster fits one mesh workgroup (kMeshletMaxVertices /
            // kMeshletMaxTriangles), so the mesh-shader raster path (#813) can
            // draw this part. False for meshes cooked with an oversized
            // VirtualMeshBuildConfig — those stay on the classic MDI path.
            bool MeshletCompatible = false;
            // Mesh-local AABB of this part, from the union of its cluster cull
            // spheres (issue #1149). Computed ONCE at registration because the
            // only alternative — deriving it per frame — is a walk over every
            // cluster of every instance on the render thread.
            //
            // Conservative by construction: a cull sphere bounds its cluster, so
            // the union of centre +- radius bounds the part. Callers use it for
            // coarse per-view rejection and for shadow-page invalidation, both of
            // which want a cheap over-estimate rather than a tight fit.
            glm::vec3 LocalBoundsMin{ 0.0f };
            glm::vec3 LocalBoundsMax{ 0.0f };
            bool HasBounds = false;

            // Ray-tracing proxy for this part (issue #1144): the coarsest DAG
            // cut as an ordinary indexed mesh, plus the GPU buffers a BLAS is
            // built from. See VirtualMeshProxy.h for why the coarsest cut is
            // the right source.
            //
            // Built on the CPU at registration (context-free, like everything
            // else in Register*) and uploaded on first use by
            // EnsureProxyGeometry, which needs a live context. The CPU copy is
            // KEPT rather than freed after upload: a backend switch or a
            // Shutdown drops the buffers, and re-uploading from a retained
            // coarse cut is cheaper and less surprising than re-cooking the
            // whole DAG to get it back.
            VirtualProxyMesh Proxy;
            Ref<VertexBuffer> ProxyVertexBuffer;
            Ref<IndexBuffer> ProxyIndexBuffer;

            // On-disk backing store (issue #1151). kInvalidMesh = this part's page geometry
            // still lives in Packed; anything else is the store-local base index of its first
            // page, and Packed's Vertices/LightmapUVs/Indices have been released.
            //
            // Note what is NOT spilled: Clusters, Groups and Pages. Those are the pooled
            // metadata every resident buffer is sized and addressed from, they are read on
            // every pool rebuild, and together they are a rounding error against the vertex
            // and index streams.
            u32 StorePageBase = VirtualGeometryPageStore::kInvalidMesh;
            // Whether the cook carried a full baked uv2 stream. Recorded at registration
            // because the test it replaces — LightmapUVs.size() == Vertices.size() — reads two
            // arrays that the spill releases, and "no uv2" and "spilled" would then be
            // indistinguishable (which would publish a lightmap region over an arena tail
            // nothing wrote).
            bool HasLightmapUVs = false;
            // Whether the cook carried a skinning payload, recorded at registration for
            // the same reason (issue #1150 x #1151). VirtualMeshGpuData::IsSkinned() tests
            // Skinning.size() == Vertices.size(), and the spill releases Vertices � so a
            // spilled skinned mesh would read as rigid, the arena would allocate no skin
            // tails, and the character would be drawn in its rest pose while the cull kept
            // deforming its bounds. Silently. The Skinning, BoneBounds and ClusterBoneRefs
            // arrays the deformation actually reads are NOT spilled; only the test was.
            bool IsSkinned = false;
        };

        // The contiguous run of MeshEntry parts belonging to one mesh asset.
        struct MeshParts
        {
            u32 FirstEntry = 0;
            u32 Count = 0;
            bool Valid = false; // at least one part built
        };

        // Why a scene that HAS virtual meshes still drew none (issue #864).
        //
        // The failure this exists for is "plausible-looking nothing": a scene
        // whose VirtualMeshComponents all reference an asset that did not load
        // renders an empty viewport, every frame, with no other symptom — and
        // an empty viewport is indistinguishable from a camera, lighting or
        // culling problem. Worse, a VG A/B measured on such a scene passes
        // VACUOUSLY ("no difference between modes" — because nothing drew).
        //
        // The Scene submission loop fills this in as it walks the components,
        // so the two consumers that report VG health — the editor's Statistics
        // panel and the MCP olo_virtual_geometry_stats tool — can say WHICH of
        // the several very different causes produced a zero instead of guessing.
        // Counting happens on the Deferred path only, because that is the only
        // path on which the submission loop runs at all. (When the path is not
        // Deferred these all stay 0, so the editor's Statistics panel asks the
        // scene directly rather than reporting a misleading nothing.)
        //
        // Lifetime is exactly that of m_FrameInstances / m_TotalFrameClusterCount:
        // BeginFrame resets all three, and BeginFrame runs per Renderer3D::BeginScene
        // — so an off-screen capture pass that renders the scene again (the cubemap
        // face loops in ReflectionProbeBaker / LightProbeBaker) resets and refills
        // these too. That is deliberate, not an oversight: every field here is
        // VIEW-INDEPENDENT (the submission loop walks all entities and never
        // frustum-culls; the GPU cull does that later), so a capture pass produces
        // identical counts. Scoping these to the primary render alone would make the
        // panel internally inconsistent — diagnostics from one render, the instance
        // and cluster counts printed beside them from another.
        struct SubmissionDiagnostics
        {
            // Components seen this frame that asked to render: m_Enabled with a
            // non-zero mesh handle. A zero handle is a freshly added component
            // with nothing assigned yet — normal authoring state, not a fault.
            u32 EnabledComponents = 0;
            // ...of which the mesh-source asset failed to resolve. Today's
            // usual cause is a fetch-on-demand asset (scripts/Fetch-Assets.ps1)
            // that this machine has never fetched.
            u32 UnresolvedAssets = 0;
            // ...of which the asset resolved but the cluster DAG would not
            // build, so the entity was dropped inside SubmitVirtualMesh.
            u32 RegistrationFailures = 0;
            // ...of which actually reached VirtualMeshRegistry::Submit.
            u32 Submitted = 0;
            // Per-entity morph overlays use classic draws even with the switch on.
            u32 MorphFallbacks = 0;
            // Set when the master switch is off: the components were drawn
            // through the CLASSIC mesh path instead. Zero VG counters are then
            // correct and expected, not a fault.
            bool FellBackToClassic = false;

            // Ray-tracing proxy coverage, counted per PART rather than per
            // entity (issue #1144) — a part is what becomes one GPU Scene
            // instance and one BLAS, so this is the unit the RT stats speak
            // in and the unit GPUSceneUnsupportedCategory::Virtualized is now
            // reported in.
            //
            // ProxyParts + ProxylessParts is every part this frame's
            // submissions covered, so the pair says "N of M virtual parts got
            // a proxy" without a third counter.
            //
            // ProxyParts counts STAGING — parts staged into the canonical GPU
            // Scene — not tracing, and the distinction is load-bearing for
            // every consumer that renders it: on a backend with no ray
            // tracing (OpenGL) every part can stage successfully and none of
            // them is in any TLAS, because there is no TLAS. Pair it with
            // RenderCommand::GetRayTracingCapabilities() before telling a user
            // their geometry is traced.
            //
            // ProxylessParts > 0 is the state to chase. It also absorbs a part
            // whose cluster DAG would not build — that part draws nothing at
            // all, so it is not "renders but is untraced"; it is simply absent
            // everywhere, and counting it here keeps the pair a complete
            // partition of the submitted parts.
            u32 ProxyParts = 0;
            u32 ProxylessParts = 0;

            // The condition worth shouting about: the scene asked for virtual
            // geometry and got none of it. Deliberately false for a scene with
            // no VirtualMeshComponent at all, and for the classic-fallback A/B.
            [[nodiscard]] bool SilentlyDrewNothing() const
            {
                return EnabledComponents > MorphFallbacks && Submitted == 0 && !FellBackToClassic;
            }
        };

        // CPU-side instance record kept alongside the GPU upload so the draw
        // loop can bind per-instance material state and issue the MDI call.
        struct FrameInstance
        {
            VirtualInstanceGpuRecord Gpu;
            u32 MaterialDataIndex = 0;
            bool CastShadows = true;
            bool TwoSided = false;          // material is TwoSided — the hardware draw must not backface-cull
            bool MeshletCompatible = false; // copied from MeshEntry — mesh-shader path eligibility (#813)
            // RENDER-ORIGIN-RELATIVE world AABB of this instance, and the same
            // for its previous-frame pose (issue #1149). The registry's per-
            // instance bounds were GPU-only until now — the cluster cull does
            // its own culling, so nothing on the CPU needed them.
            //
            // Two consumers need them, and both are CPU-side decisions the GPU
            // cannot make for them:
            //   * the VSM route picks which clip levels are worth a cluster-cull
            //     dispatch at all, and a level whose frustum no instance touches
            //     is a whole dispatch saved;
            //   * shadow-page invalidation needs the pages a MOVER left as well
            //     as the ones it arrived on, which is what PrevBounds is for —
            //     invalidating only the new pose leaves the old silhouette baked
            //     into a cached page.
            //
            // HasBounds is false only for a part that carried no cluster spheres
            // at all — which is a part with no clusters, so it draws nothing and
            // consumers skip it. (Such a part fails MeshEntry::Valid and never
            // reaches a frame instance in the first place; the flag is a guard,
            // not a live case.)
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            glm::vec3 PrevBoundsMin{ 0.0f };
            glm::vec3 PrevBoundsMax{ 0.0f };
            bool HasBounds = false;
            // Identity that survives a frame, for consumers that must notice a
            // caster APPEARING or DISAPPEARING rather than merely moving
            // (issue #1149). The frame list is rebuilt from scratch every frame
            // and its ORDER is not stable — a submission dropped in the middle
            // shifts every instance after it — so a positional index cannot say
            // "this is the same caster as last frame".
            //
            // (entity, part) is what makes it stable: ClusterBase is the pooled
            // base of this part's DAG, so two parts of one entity differ by it
            // and two entities sharing a mesh differ by EntityID.
            u64 CasterKey = 0;
            // A skinned instance whose bone palette differs from the previous
            // frame's (or has none to compare with). Its silhouette changed
            // although its transform may not have, and its padded bounds can
            // be bit-identical too: a cached shadow (VSM pages, cached CSM
            // cascades, #2091) must treat it as moved.
            bool PoseMoved = false;
        };

        static VirtualMeshRegistry& Get();

        // Builds the cluster LOD DAG for the mesh source and packs it for GPU
        // use. Safe to call repeatedly; returns whether the mesh is usable.
        bool RegisterMeshSource(AssetHandle handle, const MeshSource& source);
        [[nodiscard]] bool IsRegistered(AssetHandle handle) const;

        // Drops the cached DAG for a mesh asset so the next submission rebuilds it from the
        // (reloaded) source. RegisterMeshSource caches by AssetHandle and its callers take an
        // IsRegistered() fast path, so WITHOUT this a MeshSource hot-reload left the old DAG
        // live for the process lifetime — the virtual path kept drawing the pre-edit geometry
        // while the classic path drew the new. Called from Renderer3D::OnAssetReloaded.
        void Invalidate(AssetHandle handle);

        // The parts (one per submesh) registered for this mesh. Count == 0 when the mesh is
        // unknown or nothing built.
        [[nodiscard]] MeshParts FindParts(AssetHandle handle) const;
        [[nodiscard]] const MeshEntry& GetEntry(u32 entryIndex) const
        {
            return m_Entries[entryIndex];
        }
        [[nodiscard]] u32 GetEntryCount() const
        {
            return static_cast<u32>(m_Entries.Num());
        }

        // Uploads (once) the GPU buffers backing this part's ray-tracing proxy
        // and returns whether they are usable. Requires a live context, which
        // is why it is not done at registration with the rest of the packing.
        //
        // False means this part cannot be ray-traced, and the caller must
        // COUNT that rather than skip it quietly — the whole point of #1144 is
        // that virtual geometry's absence from the TLAS used to be invisible.
        [[nodiscard]] bool EnsureProxyGeometry(u32 entryIndex);

        // Frame lifecycle -----------------------------------------------------
        void BeginFrame();
        void Submit(const VirtualMeshSubmission& submission);
        [[nodiscard]] std::span<const VirtualMeshSubmission> GetSubmissions() const
        {
            return { m_Submissions.GetData(), static_cast<sizet>(m_Submissions.Num()) };
        }

        // Uploads dirty pools and stages this frame's instance records; returns
        // false when there is nothing to draw. Idempotent within a frame (the
        // shadow pass runs before the main virtual-geometry pass and both call
        // it; the first caller does the work). Requires a live GL context.
        bool PrepareFrame(const glm::vec3& renderOrigin);

        // Sizes/clears the software-raster visibility buffer for this frame's
        // main viewport (called by VirtualGeometryPass only — shadow cascades
        // never software-rasterize).
        void EnsureVisbuffer(u32 viewportWidth, u32 viewportHeight);

        // Software-raster routing control (consulted by VirtualGeometryPass;
        // ForceSoftware/Disabled power the SW-vs-HW parity test).
        void SetSwRasterMode(VirtualSwRasterMode mode)
        {
            m_SwRasterMode = mode;
        }
        [[nodiscard]] VirtualSwRasterMode GetSwRasterMode() const
        {
            return m_SwRasterMode;
        }
        // Hardware-raster routing control (#813): Auto lets VirtualGeometryPass
        // pick the mesh-shader pipeline on capable devices; ForceMdi pins the
        // classic MDI path for A/B measurement and the raster parity test.
        void SetHwRasterMode(VirtualHwRasterMode mode)
        {
            m_HwRasterMode = mode;
        }
        [[nodiscard]] VirtualHwRasterMode GetHwRasterMode() const
        {
            return m_HwRasterMode;
        }
        // The pass's EFFECTIVE mesh-raster availability, published by
        // VirtualGeometryPass::Init: true only when the device supports mesh
        // shaders AND VirtualMeshletGBuffer.glsl compiled. Distinct from the
        // raw device capability — a compile-failure demotion would otherwise
        // be invisible outside a log line, and an A/B driven off the raw
        // capability would measure MDI against MDI without knowing it.
        void SetMeshRasterAvailable(bool available)
        {
            m_MeshRasterAvailable = available;
        }
        [[nodiscard]] bool GetMeshRasterAvailable() const
        {
            return m_MeshRasterAvailable;
        }
        [[nodiscard]] f32 GetSwRasterThresholdPixels() const
        {
            return m_SwRasterThresholdPixels;
        }
        // Auto-mode routing threshold: a cluster whose projected screen radius is
        // below this many pixels goes to the compute software rasterizer. Exposed
        // so the HW/SW split can be swept live over MCP (issue #607) instead of
        // only through the two extreme modes. Clamped to a sane range — 0 would
        // silently disable SW raster in Auto and a huge value would force it.
        void SetSwRasterThresholdPixels(f32 thresholdPixels)
        {
            if (!std::isfinite(thresholdPixels))
                return;
            m_SwRasterThresholdPixels = std::clamp(thresholdPixels, 0.0f, 4096.0f);
        }

        // Debug/test override: force the portable two-pass 2x32 software-raster
        // visibility path even on a driver that supports the single-pass 64-bit
        // atomic path (issue #629). Lets the SW-vs-HW parity test exercise BOTH
        // rasterizers on int64-capable hardware. No effect on drivers without
        // 64-bit atomics (portable is the only path there).
        void SetForcePortableSwRaster(bool force)
        {
            m_ForcePortableSwRaster = force;
        }
        [[nodiscard]] bool GetForcePortableSwRaster() const
        {
            return m_ForcePortableSwRaster;
        }

        // Debug visualization (issue #629). When the mode is not Off, both raster
        // paths write per-pixel cluster/LOD/overdraw data into the debug targets,
        // which VirtualGeometryPass imports into the render graph as
        // "VirtualGeometryDebug" (colour) for olo_render_capture_target / MCP
        // inspection. No cost when Off.
        void SetDebugMode(VirtualDebugMode mode)
        {
            m_DebugMode = mode;
        }
        [[nodiscard]] VirtualDebugMode GetDebugMode() const
        {
            return m_DebugMode;
        }

        // Sizes/clears the RGBA8 colour + R32UI count debug targets to the given
        // viewport (called by VirtualGeometryPass only when a debug mode is on).
        void EnsureDebugTargets(u32 viewportWidth, u32 viewportHeight);
        [[nodiscard]] RHI::ResourceHandle GetDebugColorTexture() const
        {
            return m_DebugColorTex;
        }
        [[nodiscard]] RHI::ResourceHandle GetDebugCountTexture() const
        {
            return m_DebugCountTex;
        }
        [[nodiscard]] u32 GetDebugWidth() const
        {
            return m_DebugWidth;
        }
        [[nodiscard]] u32 GetDebugHeight() const
        {
            return m_DebugHeight;
        }

        // Streaming residency (slice 5). Pages (one per group) live in
        // budgeted slot arenas; the cull consults per-group resident bits and
        // requests missing pages, which this processes with LRU eviction.
        // budgetSlots == 0 means "fit everything" (eager residency — the
        // default, no pop-in). Changing the budget rebuilds the pools.
        void SetPageBudgetSlots(u32 budgetSlots);
        [[nodiscard]] u32 GetPageBudgetSlots() const
        {
            return m_BudgetSlotsSetting;
        }
        // Selects the page backing store (issue #1151). Switching rebuilds the pools, which
        // is where the spill happens. See VirtualPageBacking for why switching back to Memory
        // cannot un-spill a mesh that has already been written out.
        void SetPageBacking(VirtualPageBacking backing);
        [[nodiscard]] VirtualPageBacking GetPageBacking() const
        {
            return m_PageBacking;
        }
        [[nodiscard]] const VirtualPageStoreStats& GetPageStoreStats() const
        {
            return m_PageStore.GetStats();
        }
        [[nodiscard]] const VirtualResidencyStats& GetResidencyStats() const
        {
            return m_ResidencyStats;
        }

        // Blocking GPU readback of this frame's aggregate cull statistics from
        // the args buffer. Requires a live GL context; returns zeroes when there
        // is nothing to draw. For the editor stats overlay / MCP inspection.
        [[nodiscard]] VirtualCullStats ReadFrameCullStats() const;
        [[nodiscard]] const Ref<StorageBuffer>& GetGroupStatesBuffer() const
        {
            return m_GroupStatesBuffer;
        }

        // Reads back last frame's request/touch bits, uploads requested pages
        // through the persistent-mapped ring (LRU-evicting under budget
        // pressure), and republishes the resident bits. Call once per frame
        // after PrepareFrame, before the cull dispatches.
        void ProcessResidency();

        [[nodiscard]] std::span<const FrameInstance> GetFrameInstances() const
        {
            return { m_FrameInstances.GetData(), static_cast<sizet>(m_FrameInstances.Num()) };
        }
        [[nodiscard]] u32 GetTotalFrameClusterCount() const
        {
            return m_TotalFrameClusterCount;
        }

        // Submission diagnostics (issue #864). Reset by BeginFrame and filled by
        // the Scene's virtual-mesh loop; read by the Statistics panel and the
        // MCP stats tool to explain a zero rather than let it pass silently.
        [[nodiscard]] const SubmissionDiagnostics& GetSubmissionDiagnostics() const
        {
            return m_SubmissionDiagnostics;
        }
        [[nodiscard]] SubmissionDiagnostics& GetMutableSubmissionDiagnostics()
        {
            return m_SubmissionDiagnostics;
        }

        // GL object accessors for the cull + draw passes (valid after PrepareFrame)
        [[nodiscard]] const Ref<StorageBuffer>& GetClusterBuffer() const
        {
            return m_ClusterBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetGroupBuffer() const
        {
            return m_GroupBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetVertexBuffer() const
        {
            return m_VertexBuffer;
        }

        // ---- Baked lightmap UV2 (issue #867) ------------------------------
        //
        // The UV2 does NOT get a binding of its own: the SSBO namespace is full
        // below Mesa's hard ceiling of 80 (ssbo-binding-cap-is-80-on-mesa.md),
        // and SSBO_BONE_PULL (63) — the one reusable number — is unreachable
        // here because VulkanRendererAPI::AssembleRootData resolves 57/63 from
        // the draw's VAO streams and never from a published buffer, while the
        // mesh-shader route passes no VAO at all.
        //
        // So it rides the vertex arena, the route ShaderBindingLayout.h names
        // first ("ride an existing block"): a PACKED TAIL REGION of the same
        // SSBO_VIRTUAL_VERTICES buffer, four uv2 pairs to a 32-byte element.
        // That costs +12.5% of the vertex arena and only when a registered mesh
        // actually carries UV2 — a scene with no baked virtual geometry
        // allocates exactly what it did before.
        //
        // Element index of the first uv2 element, for u_VirtualLightmapUVBase.
        // ZERO means "this arena carries no UV2 at all", which is also the
        // shader's don't-fetch signal.
        [[nodiscard]] u32 GetLightmapUVBaseElement() const
        {
            return m_LightmapUVBaseElement;
        }

        // Whether the registered mesh's cooked DAG actually carries a UV2
        // stream. A lightmap region must NOT be published for a mesh whose cook
        // predates its unwrap: the region would be valid while the arena tail
        // held nothing, and the fetch would read another mesh's charts.
        [[nodiscard]] bool MeshHasLightmapUVs(AssetHandle handle) const;

        // ---- Skinned virtual geometry (issue #1150) -----------------------
        //
        // The same "ride an existing block" route, for the same reason, with the
        // layout and the packing described in VirtualSkinningPacking.h.
        //
        // Element index of the first packed skin binding, for
        // u_VirtualSkinningBase. ZERO means "this arena carries no skinning",
        // which is also the shader's don't-fetch signal.
        [[nodiscard]] u32 GetSkinningBaseElement() const
        {
            return m_SkinningBaseElement;
        }

        // Whether the registered mesh's cooked DAG carries a skinning payload.
        // A submission must NOT publish a bone palette for a mesh whose cook
        // does not: the vertices would be drawn rigid while the cull deformed
        // their bounds, which is geometry sliding out of its own culling volume.
        [[nodiscard]] bool MeshIsSkinned(AssetHandle handle) const;

        [[nodiscard]] const Ref<StorageBuffer>& GetInstanceBuffer() const
        {
            return m_InstanceBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetCommandBuffer() const
        {
            return m_CommandBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetArgsBuffer() const
        {
            return m_ArgsBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetVisibleBuffer() const
        {
            return m_VisibleBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetSwListBuffer() const
        {
            return m_SwListBuffer;
        }
        // Two-phase occlusion reject list (issue #682): { u32 Count; pad[3];
        // VirtualVisibleCluster[TotalFrameClusterCount] }. Phase 1 appends the
        // clusters the previous frame's pyramid hid; phase 2 re-tests exactly
        // those. Capacity is the frame's cluster count, and each cluster gets
        // one phase-1 thread, so it can never overflow.
        [[nodiscard]] const Ref<StorageBuffer>& GetRejectListBuffer() const
        {
            return m_RejectListBuffer;
        }
        [[nodiscard]] const Ref<StorageBuffer>& GetVisbufferBuffer() const
        {
            return m_VisbufferBuffer;
        }
        [[nodiscard]] RHI::ResourceHandle GetIndexBuffer() const
        {
            return m_IndexBuffer;
        }
        [[nodiscard]] RHI::ResourceHandle GetVao() const
        {
            return m_Vao;
        }
        [[nodiscard]] u32 GetVisbufferWidth() const
        {
            return m_VisbufferWidth;
        }
        [[nodiscard]] u32 GetVisbufferHeight() const
        {
            return m_VisbufferHeight;
        }

        // Releases every GL object (called from Renderer3D::Shutdown).
        void Shutdown();

      private:
        VirtualMeshRegistry() = default;

        static constexpr u32 kNoSlot = 0xFFFFFFFFu;

        // The slot-arena residency directory type (#704): objects are pooled
        // page indices, each holding exactly one substrate page (= one slot of
        // the uniform vertex/index arenas). The Atom type is irrelevant — the
        // cache runs directory-only; payloads live in the arenas.
        using SlotCache = GPUPagedCache<u64, u8, VirtualPageEvictionPolicy>;

        // Runtime state of one streamable page (pooled numbering).
        struct PageRuntime
        {
            VirtualPageInfo Info;   // mesh-local ranges
            u32 MeshEntryIndex = 0; // owning MeshEntry (for CPU payload access)
            // This page's index WITHIN its MeshEntry's page list. The pooled page numbering
            // is rebuilt from scratch on every RebuildPools, so it cannot address the backing
            // store (issue #1151), whose per-mesh base is stamped once at spill time and must
            // survive later rebuilds.
            u32 EntryPageIndex = 0;
            u32 PooledGroup = 0; // group index in the pooled buffers
            u32 PooledFirstCluster = 0;
            u32 SlotIndex = kNoSlot;
            u64 LastUsedFrame = 0;
            bool Pinned = false;
            bool Resident = false;
            // The backing store could not produce this page's bytes (issue #1151). Sticky:
            // the request path skips it rather than re-reading a file that already failed
            // once per frame forever, and VirtualResidencyStats::FailedPages counts it.
            bool LoadFailed = false;
        };

        // What one LoadPage attempt did. The distinction only matters for the asynchronous
        // path, and it is what stops the request loop from racing ahead of the disk: a Pending
        // page has a read outstanding, so the loop must SPEND its per-frame budget on it and
        // come back for it, not walk on and start thousands more reads it will never collect.
        enum class PageLoadResult : u8
        {
            Loaded = 0,   // resident now; an upload was staged
            Pending = 1,  // a read is outstanding — try again in a later frame
            NotLoaded = 2 // no slot free this frame, or the page is permanently unavailable
        };

        void RebuildPools();
        void EnsureFrameBuffers();
        // allowAsync = true is the per-frame request path: a page whose bytes are not in yet
        // returns false and stays non-resident, and the DAG cut holds at a resident ancestor
        // until a later frame finds it Ready. false is the no-fallback path — pinned pages and
        // eager residency — where the read is done synchronously because there is nothing to
        // fall back to.
        PageLoadResult LoadPage(u32 pageIndex, bool allowAsync);
        // Spills every not-yet-spilled valid entry into the page store and releases its
        // in-memory geometry. No-op unless the backing is Disk.
        void SpillPagesToStore();
        // Copies the store's counters into m_ResidencyStats so one struct answers for the
        // whole residency path.
        void PublishPageStoreStats();
        // Bookkeeping when the slot cache's policy reclaims a page's slot under
        // budget pressure (the GPUPagedCache eviction listener — issue #704).
        void OnResidencyEvicted(u32 pageIndex);
        // The exact pre-#704 LRU victim scan, now invoked THROUGH the slot
        // cache's policy: resident, not pinned, not touched this frame (or
        // loaded this frame), oldest LastUsedFrame wins, lowest page index
        // breaks ties.
        [[nodiscard]] bool SelectResidencyVictim(u64 excludePage, u64& outPage) const;
        // Stages `payload` through the fence-locked upload ring into the target
        // buffer, degrading to a direct upload when the ring is unavailable or
        // too small — every path succeeds, hence no result.
        void CopyThroughRing(RHI::ResourceHandle targetBuffer, u64 targetOffset,
                             const void* payload, u64 bytes);

        // Non-stalling residency-request drain (issue #719). The pre-#719
        // ProcessResidency did a direct GetData off SSBO_VIRTUAL_GROUP_STATES —
        // a stall, waiting for whatever the GPU was still doing to it. This is
        // the same fence-poll ring TerrainVirtualTexture's feedback readback
        // uses (docs/agent-rules/terrain-virtual-texturing.md,
        // docs/agent-rules/gpu-readback-stats-channel.md §3): capture a copy on
        // frame N, poll (ask, never wait) from N+1 on, so a request is decided
        // against a snapshot that is a small, bounded number of frames old
        // rather than blocking the frame that wants it.
        static constexpr u32 kResidencyReadbackSlots = 3;
        struct ResidencyReadbackSlot
        {
            RHI::ResourceHandle m_Buffer{};
            u64 m_Fence = 0;
            bool m_Pending = false;
        };
        bool EnsureResidencyReadbackSlots();
        void DestroyResidencyReadbackSlots();
        // Copies the live group-states SSBO into the next ring slot and fences
        // it. Never blocks: a full ring (every slot still in flight) skips the
        // capture for this call and keeps the newest retired snapshot instead
        // of stalling on the oldest, exactly like CaptureFeedback.
        void CaptureResidencyStates();
        // Polls every ring slot OLDEST FIRST (never ClientWaitFence) and, for
        // each one whose fence has signaled, applies the snapshot it holds:
        // LRU touches first, then up to m_MaxPageUploadsPerFrame
        // requested-but-not-resident pages get LoadPage'd. A page load or
        // eviction from that path records its group in m_DirtyResidencyGroups
        // rather than republishing the whole buffer, so this cannot clobber
        // request/touch bits the GPU wrote for LATER frames than the snapshot
        // being applied.
        void PollResidencyReadback();
        // workBudget is SHARED across every snapshot one PollResidencyReadback call applies
        // (several ring slots can signal in the same frame) and is decremented in place, so
        // the per-frame cap holds across the whole poll, not per snapshot.
        //
        // It counts pages ATTENDED TO, not pages uploaded, and the difference is load-bearing
        // for the on-disk backing (#1151): a page whose read is still outstanding has already
        // cost a disk read and a staging buffer, so spending budget on it is what keeps the
        // number of outstanding reads proportional to what a frame can actually absorb. Not
        // spending it — walking on to the next requested group — issues reads at the speed of
        // the loop rather than the speed of the consumer, and the staged payloads are then
        // discarded unused before anyone uploads them. Measured on VirtualGeometryStress:
        // 413,158 reads issued, 413,042 discarded, 21 pages actually resident.
        void ApplyResidencySnapshot(const TArray<u32>& gpuStates, u32& workBudget);

        std::unordered_map<AssetHandle, MeshParts> m_EntryLookup;
        TArray<MeshEntry> m_Entries; // stable order => deterministic pool layout
        bool m_PoolsDirty = false;
        // Meshes whose AlphaMode::Blend parts have already been reported as skipped —
        // PrepareFrame runs every frame, the warning must not.
        std::unordered_set<u64> m_BlendRejectionWarned;

        TArray<VirtualMeshSubmission> m_Submissions;
        TArray<FrameInstance> m_FrameInstances;
        SubmissionDiagnostics m_SubmissionDiagnostics;
        u32 m_TotalFrameClusterCount = 0;
        bool m_FramePrepared = false; // PrepareFrame ran this frame
        bool m_FramePreparedResult = false;
        bool m_ResidencyProcessed = false; // ProcessResidency ran this frame

        // Resident metadata pools (rebuilt when meshes register)
        Ref<StorageBuffer> m_ClusterBuffer;     // SSBO_VIRTUAL_CLUSTERS (bases rebased on page load)
        Ref<StorageBuffer> m_GroupBuffer;       // SSBO_VIRTUAL_GROUPS
        Ref<StorageBuffer> m_GroupStatesBuffer; // SSBO_VIRTUAL_GROUP_STATES (bit0 resident / bit1 request / bit2 touch)
        // Budgeted geometry slot arenas (page slots of uniform capacity)
        Ref<StorageBuffer> m_VertexBuffer; // SSBO_VIRTUAL_VERTICES arena (+ the packed uv2 tail, issue #867)
        u32 m_LightmapUVBaseElement = 0;   // first uv2 element in that arena; 0 = no uv2 resident
        // First element of the packed skin-binding tail in the SAME arena, and
        // of the per-cluster bone-set tail after it (issue #1150). Both 0 when
        // no registered mesh is skinned, which every shader reads as
        // don't-fetch — see VirtualSkinningPacking.h.
        u32 m_SkinningBaseElement = 0;
        u32 m_ClusterBoneBaseElement = 0;
        // Bone-palette entries staged into the INSTANCE buffer's tail this
        // frame, and the element that tail starts at. Per-frame state rebuilt by
        // the instance staging, exactly like m_FrameInstances itself.
        u32 m_BonePaletteBaseElement = 0;
        u32 m_BonePaletteElementCount = 0;
        RHI::ResourceHandle m_IndexBuffer{}; // element-buffer + SSBO_VIRTUAL_INDICES arena
        RHI::ResourceHandle m_Vao{};         // element-buffer-only VAO for the MDI path

        // Streaming bookkeeping
        TArray<PageRuntime> m_Pages;
        TArray<u32> m_PageOfPooledGroup;                  // pooled group -> page index
        TArray<VirtualClusterGpuRecord> m_PooledClusters; // CPU mirror, mesh-local bases
        TArray<u32> m_GroupStatesCpu;
        // Slot-arena residency directory (#704): one GPUPagedCache "page" per
        // slot, one single-page object per RESIDENT VirtualMeshRegistry page
        // (keyed by pooled page index). Directory-only + HostOnly: the payload
        // stays in the device-local vertex/index arenas below, and no shader
        // consults this map (the cull reads SSBO_VIRTUAL_GROUP_STATES), so no
        // GPU mirror is paid for.
        SlotCache m_SlotCache;
        u32 m_SlotVertexCapacity = 0;
        u32 m_SlotIndexCapacity = 0;
        u32 m_SlotCount = 0;
        u32 m_BudgetSlotsSetting = 0; // 0 = fit everything (eager)
        u32 m_MaxPageUploadsPerFrame = 64;
        u64 m_FrameCounter = 0;
        VirtualResidencyStats m_ResidencyStats;

        // On-disk page backing (issue #1151). The store is created lazily by the first spill
        // and lives until Shutdown; m_PageBacking only decides whether new meshes are spilled,
        // never how an already-spilled one is read (MeshEntry::StorePageBase decides that).
        VirtualPageBacking m_PageBacking = VirtualPageBacking::Memory;
        VirtualGeometryPageStore m_PageStore;
        u32 m_FailedPages = 0;

        // Residency-request readback ring (issue #719) — see ProcessResidency.
        std::array<ResidencyReadbackSlot, kResidencyReadbackSlots> m_ResidencyReadbackSlots{};
        u32 m_NextResidencyReadbackSlot = 0;
        u32 m_ResidencyReadbackBytes = 0; // byte size of the group-states copy this ring is sized for
        u32 m_ResidencyReadbackSlotsInFlight = 0;
        // Groups whose resident bit changed since the last full-buffer publish
        // (RebuildPools). Drained to targeted per-group writes at the end of
        // PollResidencyReadback instead of a whole-array SetData, which is what
        // lets the snapshot apply without racing the GPU's own writes to OTHER
        // groups for frames after the snapshot was captured.
        TArray<u32> m_DirtyResidencyGroups;

        // Persistent-mapped upload ring (CPU staging -> arena copies). The
        // substrate's fence-locked ring (#704): a wrap now waits only on the
        // fences still covering the reused range, where the old hand-rolled
        // ring stalled the whole device (WaitForDeviceIdle).
        GPUCircularBuffer m_UploadRing;

        // Per-frame buffers (grow-only)
        Ref<StorageBuffer> m_InstanceBuffer; // SSBO_VIRTUAL_INSTANCES
        Ref<StorageBuffer> m_CommandBuffer;  // SSBO_VIRTUAL_DRAW_COMMANDS (also GL_DRAW_INDIRECT_BUFFER)
        Ref<StorageBuffer> m_ArgsBuffer;     // SSBO_VIRTUAL_DRAW_ARGS (also GL_PARAMETER_BUFFER)
        // GL_DYNAMIC_READ staging copy of m_ArgsBuffer, so the CPU stats readback never
        // touches the video-memory-resident args buffer directly (see ReadFrameCullStats).
        // Mutable because that readback is const — it observes the frame, it doesn't build it.
        mutable RHI::ResourceHandle m_ArgsReadback{};
        mutable u32 m_ArgsReadbackBytes = 0;
        Ref<StorageBuffer> m_VisibleBuffer;    // SSBO_VIRTUAL_VISIBLE
        Ref<StorageBuffer> m_SwListBuffer;     // SSBO_VIRTUAL_SW_LIST (16-byte header + records)
        Ref<StorageBuffer> m_RejectListBuffer; // SSBO_VIRTUAL_REJECTED (16-byte header + records, issue #682)
        Ref<StorageBuffer> m_VisbufferBuffer;  // SSBO_VIRTUAL_VISBUFFER (uvec2 per pixel)
        u32 m_VisbufferWidth = 0;
        u32 m_VisbufferHeight = 0;

        VirtualSwRasterMode m_SwRasterMode = VirtualSwRasterMode::Auto;
        f32 m_SwRasterThresholdPixels = 24.0f;                          // Auto-mode projected-radius routing threshold
        bool m_ForcePortableSwRaster = false;                           // debug/test: force the two-pass 2x32 path
        VirtualHwRasterMode m_HwRasterMode = VirtualHwRasterMode::Auto; // mesh-shader vs MDI (#813)
        bool m_MeshRasterAvailable = false;                             // published by VirtualGeometryPass::Init (#813)

        // Debug visualization targets (raw GL, sized to the viewport). Colour is
        // RGBA8 (imported into the graph + captured); count is R32UI (overdraw
        // accumulation, colorized into the colour target).
        VirtualDebugMode m_DebugMode = VirtualDebugMode::Off;
        RHI::ResourceHandle m_DebugColorTex{};
        RHI::ResourceHandle m_DebugCountTex{};
        u32 m_DebugWidth = 0;
        u32 m_DebugHeight = 0;
    };

    template<>
    struct TIsTriviallyRelocatable<VirtualMeshRegistry::MeshEntry>
    {
        static constexpr bool Value =
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::Packed)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::ClusterBase)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::GroupBase)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::VertexBase)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::IndexBase)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::LevelCount)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::SourceTriangleCount)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::SubmeshIndex)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::Valid)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::MeshletCompatible)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::LocalBoundsMin)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::LocalBoundsMax)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::HasBounds)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::Proxy)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::ProxyVertexBuffer)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::ProxyIndexBuffer)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::StorePageBase)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::HasLightmapUVs)>::Value &&
            TIsTriviallyRelocatable<decltype(VirtualMeshRegistry::MeshEntry::IsSkinned)>::Value;
    };
} // namespace OloEngine
