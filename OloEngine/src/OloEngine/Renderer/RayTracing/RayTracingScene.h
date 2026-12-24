#pragma once

// =============================================================================
// RayTracingScene.h — the acceleration-structure scene manager. Issue #978.
//
// WHAT THIS OWNS. One BLAS per GPU Scene GEOMETRY record, one TLAS over the
// live GPU Scene INSTANCE records, the policy that decides when either is
// rebuilt, and the telemetry. It consumes the canonical GPU Scene (#977) and
// exposes a stable query contract — a TLAS device address — to passes.
//
// WHY THE SPLIT. Everything above the IRayTracingBackend line is
// backend-neutral policy: classification, the refit-vs-rebuild heuristic, the
// stale-record guard, instance packing, the counters. It compiles and is
// tested on a machine with no GPU, which is every CI runner this project has.
// Everything below the line is device work, implemented once in
// Platform/Vulkan/VulkanRayTracingBackend.cpp. The seam is the same shape
// RHI::DescriptorHeap uses for IDescriptorHeapBackend.
//
// WHAT THE SPLIT DELIBERATELY DOES NOT COVER, stated here because a
// substitution is a decision about what you stop testing
// (substituted-seams-compound.md): the neutral half cannot see a wrong
// VkAccelerationStructureInstanceKHR layout, a wrong scratch alignment, a
// compaction that retires live storage, or a missing AS-build -> AS-read
// barrier. Those are pinned ONLY by the device-backed tenants in
// tests/Rendering/RayTracing/, which SKIP where there is no RT device.
//
// THREADING. Render thread only, like every other GPU resource manager here.
// It runs inside Renderer3D::EndScene, after GPUScene::Upload and before the
// render graph is compiled.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/RayTracing/RayTracingStats.h"
#include "OloEngine/Renderer/RayTracing/RayTracingTypes.h"
#include "OloEngine/Renderer/RayTracing/VegetationPolicy.h"

#include <glm/glm.hpp>

#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include "OloEngine/Containers/Array.h"

namespace OloEngine
{
    class GPUScene;
    struct GPUSceneGeometry;
    struct GPUSceneInstance;
    struct GPUSceneMaterial;
} // namespace OloEngine

namespace OloEngine::RayTracing
{
    // -------------------------------------------------------------------------
    // Identity
    // -------------------------------------------------------------------------

    // A BLAS is keyed by the GPU Scene GEOMETRY slot, not the instance slot —
    // many instances share one geometry, which is the entire point of a
    // two-level acceleration structure.
    //
    // The generation is carried because a GPU Scene slot is recycled two
    // frames after its record dies. Slot alone would let a rebuilt mesh
    // inherit the dead mesh's BLAS.
    struct GeometryKey
    {
        u32 Slot = std::numeric_limits<u32>::max();
        u32 Generation = 0;

        [[nodiscard]] bool IsValid() const
        {
            return Slot != std::numeric_limits<u32>::max() && Generation != 0;
        }
        [[nodiscard]] auto operator==(const GeometryKey&) const -> bool = default;
    };

    struct GeometryKeyHash
    {
        // MIXED, not concatenated (#1533). The standard library picks a bucket
        // from the hash's low bits, and `Slot << 32 ^ Generation` left only the
        // generation there: every geometry of one generation shared a bucket,
        // so with the showcase lawn's thousand vegetation structures each
        // lookup walked a thousand entries and RayTracingScene::Update spent
        // ~10 ms a frame in its maps.
        [[nodiscard]] sizet operator()(const GeometryKey& key) const noexcept
        {
            u64 x = (static_cast<u64>(key.Slot) << 32) | key.Generation;
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ull;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebull;
            x ^= x >> 31;
            return static_cast<sizet>(x);
        }
    };

    // -------------------------------------------------------------------------
    // What the backend is asked to do
    // -------------------------------------------------------------------------

    // One BLAS build. Addresses come straight from the GPU Scene geometry
    // record, which on Vulkan already carries real device addresses for the
    // vertex and index streams.
    struct BlasBuildRequest
    {
        GeometryKey Key;
        GeometryClass Class = GeometryClass::Unsupported;
        BuildReason Reason = BuildReason::FirstBuild;

        u64 VertexAddress = 0;
        u64 IndexAddress = 0;
        u32 VertexStride = 0; ///< Bytes between vertex positions (sizeof(Vertex)).
        u32 VertexCount = 0;  ///< maxVertex + 1 for the build.
        u32 FirstIndex = 0;
        u32 IndexCount = 0;
        i32 BaseVertex = 0;
        bool Vegetation = false;
        /// A groom coat's ray-space proxy (issue #1253). Its own flag, not
        /// Vegetation's, because the two carry SEPARATE device AS-memory
        /// budgets: shared, a forest could evict an animal's coat from the
        /// ray-traced world (or the reverse) with no counter able to say so.
        bool Groom = false;

        [[nodiscard]] u32 TriangleCount() const
        {
            return IndexCount / 3u;
        }
    };

    // One TLAS instance. Mirrors what VkAccelerationStructureInstanceKHR
    // MEANS without borrowing its bitfield layout — the packing lives in the
    // Vulkan backend, and the two narrow fields here are already range-checked
    // (PackInstanceMask / FitsInstanceCustomIndex).
    struct InstanceRecord
    {
        // Row-major 3x4, exactly the GPU Scene transform encoding and exactly
        // VkTransformMatrixKHR's. Deliberately not a glm::mat4: converting
        // twice is how a transpose bug gets in.
        std::array<glm::vec4, 3> Transform{ glm::vec4{ 1.0f, 0.0f, 0.0f, 0.0f },
                                            glm::vec4{ 0.0f, 1.0f, 0.0f, 0.0f },
                                            glm::vec4{ 0.0f, 0.0f, 1.0f, 0.0f } };

        u32 CustomIndex = 0; ///< The GPU Scene instance slot. 24 bits at the device.
        u8 Mask = kInstanceMaskAll;
        bool ForceOpaque = true; ///< False for Masked geometry: the ray must stop as a candidate.
        GeometryKey Geometry;    ///< Which BLAS this instance references.

        [[nodiscard]] auto operator==(const InstanceRecord&) const -> bool = default;
    };

    // What a TLAS request came to. `Recorded` false means no build reached the
    // command buffer (an allocation or creation failed, or no recording was
    // open), so nothing current stands behind the TLAS address (#2130).
    struct TlasBuildResult
    {
        TlasBuildReason Reason = TlasBuildReason::FirstBuild;
        bool Recorded = false;
    };

    // -------------------------------------------------------------------------
    // The device seam
    // -------------------------------------------------------------------------

    // Implemented once, in Platform/Vulkan/VulkanRayTracingBackend.cpp. Every
    // method may be called only from the render thread, inside a live frame
    // recording, with the exception of GetCapabilities.
    class IRayTracingBackend
    {
      public:
        virtual ~IRayTracingBackend() = default;

        [[nodiscard]] virtual Capabilities GetCapabilities() const = 0;

        // Record every request into the frame's command buffer, batched. The
        // backend owns scratch pooling and the build/compaction pipeline; it
        // must not submit, and must not wait for the device.
        //
        // Returns the number of builds actually recorded — fewer than
        // requested when a size query or an allocation failed, which the
        // caller reports rather than asserting.
        virtual u32 RecordBlasBuilds(std::span<const BlasBuildRequest> requests) = 0;
        /// The storage a BLAS of this class and size would take, as the device
        /// sizes it, before any buffer exists (#1533). 0 when unknown, which a
        /// caller budgeting against it reads as free.
        [[nodiscard]] virtual u64 EstimateBlasBytes(GeometryClass geometryClass, u32 vertexCount, u32 vertexStride,
                                                    u32 triangleCount) const
        {
            static_cast<void>(geometryClass);
            static_cast<void>(vertexCount);
            static_cast<void>(vertexStride);
            static_cast<void>(triangleCount);
            return 0u;
        }

        // Optional per-key acknowledgement for partial batches. A backend that
        // reports only a count retains the conservative all-or-nothing commit.
        [[nodiscard]] virtual bool WasBlasBuildRecorded(const GeometryKey&) const
        {
            return false;
        }

        // Retire a BLAS whose geometry record died. Frame-safe: the handle and
        // its backing storage go to deferred reclaim, never an inline destroy.
        virtual void RetireBlas(const GeometryKey& key) = 0;

        // Retire everything built for one world (#2130): every BLAS, the TLAS,
        // its instance buffers and the build scratch, each sized for that
        // world. Frame-safe like RetireBlas. The device's capabilities stay,
        // and the next RecordTlasBuild builds from nothing.
        virtual void RetireWorld() = 0;

        // True once this geometry has a BLAS that a TLAS build may reference.
        // A build recorded this frame counts — the TLAS build is ordered after
        // it in the same command buffer.
        [[nodiscard]] virtual bool IsBlasResident(const GeometryKey& key) const = 0;

        // Record the TLAS build/update. `rebuild` false requests an in-place
        // refit, which the backend may still promote to a rebuild (it says so
        // by returning the reason it used). When no build was recorded, the
        // result says so and GetTlasDeviceAddress answers 0 until one is: the
        // previous TLAS may name BLASes retired since it was built.
        virtual TlasBuildResult RecordTlasBuild(std::span<const InstanceRecord> instances, TlasBuildReason requested) = 0;

        // The stable query contract handed to passes and to the diagnostic:
        // the TLAS's device address, which a ray-query shader converts with
        // accelerationStructureEXT(uvec2). Zero when no TLAS has been built,
        // or when the last RecordTlasBuild recorded none.
        [[nodiscard]] virtual u64 GetTlasDeviceAddress() const = 0;

        // Emit the AS-build -> AS-read barrier into the frame command buffer.
        // Separate from RecordTlasBuild so a caller that builds nothing this
        // frame still cannot read without one.
        virtual void RecordBuildToReadBarrier() = 0;

        // Emit the COMPUTE-WRITE -> AS-BUILD-READ barrier (issue #1229). The
        // deformation pass writes an animated surface's vertices with a compute
        // dispatch, and the BLAS build on the next node reads those exact
        // bytes; without this the build may run first and hold whatever the
        // memory contained, with no error and no validation message because
        // every API call involved is legal.
        //
        // Deliberately NOT folded into RecordBlasBuilds. The write and the
        // build are recorded by two different nodes, and a barrier emitted by
        // the reader would sit after its own hazard the moment anything is
        // recorded between them.
        //
        // Note the destination access is a SHADER read, not an acceleration-
        // structure read: a build reading its INPUT vertex data reads it as
        // shader storage. The same distinction the instance-buffer barrier in
        // the Vulkan backend already documents.
        virtual void RecordDeformToBuildBarrier() = 0;

        // Fold this frame's device-side numbers (AS bytes, scratch bytes,
        // compaction savings, GPU times) into the stats block the scene owns.
        virtual void PublishStats(SceneStats& stats) const = 0;

        // Drop every device object. Called at renderer shutdown and on a
        // backend restart.
        virtual void Shutdown() = 0;
    };

    // Installed at renderer init by the neutral factory in RayTracingScene.cpp,
    // which branches on RendererAPI::GetAPI(). Returns nullptr on any backend
    // without hardware ray tracing — which is not an error, it is the
    // unsupported path.
    [[nodiscard]] std::unique_ptr<IRayTracingBackend> CreateRayTracingBackend();

    // -------------------------------------------------------------------------
    // The scene manager
    // -------------------------------------------------------------------------

    class RayTracingScene
    {
      public:
        RayTracingScene() = default;
        ~RayTracingScene() = default;

        RayTracingScene(const RayTracingScene&) = delete;
        RayTracingScene& operator=(const RayTracingScene&) = delete;

        // Install the device backend (or leave the scene in its unsupported
        // state when there is none). Idempotent.
        void Init();
        void Shutdown();

        // Drop what one world built and keep the device backend (#2130): the
        // renderer's scene reset (Renderer3D::ResetGPUScene). Every structure
        // goes to deferred reclaim now, not when a next frame no longer offers
        // its geometry, and no TLAS address is published until an Update
        // records one. The vegetation hysteresis starts over too: a world that
        // ended with incomplete casters must not withhold the next one's TLAS.
        void ReleaseWorld();

        // In place of Update on a frame nobody traces (#2167): drops the last
        // structures once, then costs one predicate a frame. Nothing is kept for
        // a consumer that comes back. It gets no TLAS address until an Update
        // rebuilt from the records of its own frame with nothing left out
        // (IsComplete), so it can trace neither a stale nor a partial structure,
        // and a technique the memory budget withdrew also gives back the memory
        // of its structures.
        void SkipFrame();

        // Test seam: install a backend directly. Not used by production code.
        void SetBackendForTesting(std::unique_ptr<IRayTracingBackend> backend);

        [[nodiscard]] Capabilities GetCapabilities() const
        {
            return m_Capabilities;
        }
        [[nodiscard]] bool IsAvailable() const
        {
            return m_Capabilities.Supported && m_Backend != nullptr;
        }

        // The whole per-frame entry point. Walks the live GPU Scene records,
        // classifies each, decides what must be built, records the builds and
        // the TLAS, and updates the counters.
        //
        // The camera-relative render origin is read from GPU Scene rather
        // than passed in: it is the origin GPU Scene ENCODED this frame's
        // transforms against, so taking it from anywhere else is how the two
        // drift and a rebase goes unnoticed. A change to it moves every
        // transform at once and forces a full TLAS rebuild.
        //
        // Safe and cheap to call when RT is unavailable: it resets the frame
        // counters and returns.
        // `vegetationOutputTrusted` false means the deformation producer did
        // not write its output this frame, so no vegetation BLAS may be built
        // over it. Everything else — non-vegetation builds, retirement, the
        // compaction handshake and the TLAS — still runs: a producer hiccup
        // must not stall the whole scene's structure maintenance. It is a
        // frame-level flag rather than a per-key set because readiness is
        // already all-or-nothing, so the TLAS is withheld from consumers on
        // that frame anyway and the unaffected groups rebuild on the next one.
        // `untrustedDeformedOutputs` is the same statement for skinned
        // surfaces, per stream (DeformedSurfaceCache::GetUntrustedOutputs,
        // #1354): a skinned geometry whose vertex address is listed keeps its
        // structure as it is, consistent with the stream nothing rewrote,
        // rather than being built over the previous pose or over zeros.
        // Every other skinned surface builds as usual.
        void Update(const GPUScene& scene, bool vegetationOutputTrusted = true,
                    std::span<const u64> untrustedDeformedOutputs = {});

        // Emit the AS-build -> AS-read barrier. Called by the render graph
        // pass that owns the hazard, not by Update, so the barrier sits where
        // the graph says it does.
        void RecordBuildToReadBarrier();

        // Emit the deformation-write -> AS-build-read barrier (issue #1229).
        // Called by SkeletalDeformPass, which runs immediately before the node
        // that calls Update. Safe and free when RT is unavailable.
        void RecordDeformToBuildBarrier();

        [[nodiscard]] u64 GetTlasDeviceAddress() const;
        // The same address, for a pass about to trace against the TLAS: it
        // records the read on the out-of-band ledger (issue #1331), which then
        // checks the tracing pass declared ReadOutOfBand(SceneTLAS). Readiness
        // checks ("is there a TLAS at all?") use the plain accessor.
        [[nodiscard]] u64 GetTlasDeviceAddressForTrace() const;
        // THE SAME TLAS FOR A PASS THAT TRACES ONLY SHADOW RAYS (#1533): the
        // shadow-caster lane, which a vegetation layer that casts no shadow is
        // staged out of. Such a pass needs every CASTING group resident and
        // nothing else, so a reflection-only group the vegetation budget left
        // out or refused does not take ray-traced shadows away with it.
        [[nodiscard]] u64 GetShadowTlasDeviceAddress() const;
        // What a deformed BLAS over `vertexCount` engine vertices and
        // `triangleCount` triangles will occupy (#1533): the vegetation
        // producer budgets against VegetationPolicy::AccelerationStructureBytes
        // with it, the cap the backend enforces, rather than learn about the
        // cap from builds the backend drops every frame.
        [[nodiscard]] u64 EstimateDeformedBlasBytes(u32 vertexCount, u32 triangleCount) const;
        [[nodiscard]] u64 GetShadowTlasDeviceAddressForTrace() const;
        void SetVegetationReady(bool ready)
        {
            m_VegetationProducerReady = ready;
        }
        void SetVegetationCastersReady(bool ready)
        {
            m_VegetationCastersReady = ready;
        }
        // Readiness with the technique's hysteresis (#1354): a gap withholds
        // the TLAS at once, and it is published again only after
        // VegetationPolicy::RecoveryFrames consecutive complete Updates, so
        // demand at the budget degrades the technique once instead of
        // switching it on and off every frame.
        [[nodiscard]] bool IsVegetationReady() const
        {
            return m_VegetationProducerReady && m_VegetationBuildsReady &&
                   m_VegetationCleanFrames >= VegetationPolicy::RecoveryFrames;
        }
        [[nodiscard]] bool IsVegetationReadyForShadowRays() const
        {
            return m_VegetationCastersReady && m_VegetationBuildsReady &&
                   m_VegetationShadowCleanFrames >= VegetationPolicy::RecoveryFrames;
        }
        // Whether the TLAS holds every instance it was offered, up to date, with the
        // vegetation's hysteresis: a failed build withholds both addresses at once,
        // and they come back after RecoveryFrames complete Updates in a row, so
        // lasting memory pressure does not switch the effects on and off. True
        // while nothing has failed. Vegetation and coats do not count: their
        // budgets may leave them out, and vegetation has its own readiness below.
        [[nodiscard]] bool IsComplete() const
        {
            return m_CompleteFrames >= VegetationPolicy::RecoveryFrames;
        }
        // A TLAS exists and is held back, because it is not complete or because
        // vegetation is not ready (#1354): the explicit technique fallback,
        // distinct from "no TLAS was ever built".
        [[nodiscard]] bool IsTlasWithheld() const;
        [[nodiscard]] bool IsShadowTlasWithheld() const;
        struct VegetationRecovery
        {
            /// Complete Updates still needed before each TLAS is published.
            u32 FramesRemaining = 0u;
            u32 ShadowFramesRemaining = 0u;
            /// Times each was withheld after being published: the technique
            /// fallback engaging. Oscillation shows here first.
            u32 Engagements = 0u;
            u32 ShadowEngagements = 0u;
        };
        [[nodiscard]] VegetationRecovery GetVegetationRecovery() const
        {
            const auto remaining = [](u32 clean)
            { return clean >= VegetationPolicy::RecoveryFrames ? 0u : VegetationPolicy::RecoveryFrames - clean; };
            return { remaining(m_VegetationCleanFrames), remaining(m_VegetationShadowCleanFrames), m_VegetationEngagements,
                     m_VegetationShadowEngagements };
        }
        /// The vegetation builds the backend did not record in the last
        /// Update, which it is asked for again next frame (#1533).
        [[nodiscard]] const VegetationBuildDebt& GetVegetationBuildDebt() const
        {
            return m_VegetationBuildDebt;
        }

        [[nodiscard]] const SceneStats& GetStats() const
        {
            return m_Stats;
        }

        // --- Policy, exposed because it is the testable half -------------

        // Classify one GPU Scene record pair. `material` may be null (an
        // instance whose material slot is dead), which classifies as
        // Unsupported rather than guessing an alpha mode.
        [[nodiscard]] static GeometryClass Classify(const GPUSceneInstance& instance, const GPUSceneGeometry* geometry,
                                                    const GPUSceneMaterial* material);

        // Decide what a resident BLAS needs this frame given its class and
        // what changed. Returns nullopt when nothing must be recorded.
        //
        // `consecutiveRefits` is the run length of refits since the last full
        // rebuild — the documented deformed-geometry heuristic: refit while
        // the run is under kMaxConsecutiveRefits, then rebuild, because a
        // refitted BLAS's tree topology is the ORIGINAL geometry's and its
        // quality decays as the vertices drift from it.
        static constexpr u32 kMaxConsecutiveRefits = 8;

        // `deformationAdvanced` is whether this surface's pose CHANGED since
        // the resident structure was built, taken from the deformation revision
        // #1228 minted for exactly this question. It is the one input the
        // geometry fingerprint cannot supply: a pose change rewrites the
        // vertices in place and moves no field of the geometry record, so a
        // fingerprint-driven policy either refits every deformed surface every
        // frame or never refits one at all.
        //
        // An idle character is the common case in a real scene, and refitting
        // one costs a full BLAS update for a surface that did not move.
        [[nodiscard]] static std::optional<BuildReason> DecideBuild(GeometryClass previousClass,
                                                                    GeometryClass currentClass, bool geometryChanged,
                                                                    bool hasBlas, u32 consecutiveRefits,
                                                                    bool deformationAdvanced = true);

        // Decide whether the TLAS can refit or must rebuild.
        [[nodiscard]] static TlasBuildReason DecideTlasBuild(u32 previousInstanceCount, u32 currentInstanceCount,
                                                             bool topologyChanged, bool renderOriginRebased,
                                                             bool everBuilt);

      private:
        // What we know about one resident BLAS between frames.
        struct BlasState
        {
            GeometryClass Class = GeometryClass::Unsupported;
            // Vegetation or a coat: its build may be left out for its budget.
            bool Budgeted = false;
            // The last build asked for was not recorded, so a structure still
            // resident shows an older pose or older triangles until one is.
            bool Outdated = false;
            u32 ConsecutiveRefits = 0;
            // The pose the resident structure was built from. `HasDeformation`
            // separates "built at revision 0" from "never built with a
            // revision at all": revision 0 is a value a freshly spawned
            // skeleton legitimately holds, so conflating them would skip the
            // first build of every new character.
            u32 DeformationRevision = 0;
            bool HasDeformation = false;
            u64 GeometryFingerprint = 0; ///< Bytes of the GPU Scene geometry record, hashed.
            u64 LastSeenFrame = 0;
        };

        // Everything but the backend and its capabilities, back to its initial value.
        void ForgetWorld();
        // The backend's TLAS address while it names a current structure, else 0.
        [[nodiscard]] u64 CurrentTlasAddress() const;

        std::unique_ptr<IRayTracingBackend> m_Backend;
        Capabilities m_Capabilities{};

        std::unordered_map<GeometryKey, BlasState, GeometryKeyHash> m_Blas;
        TArray<InstanceRecord> m_Instances;
        TArray<BlasBuildRequest> m_PendingBuilds;
        // EVERYTHING a resident structure believes about itself, held back until
        // RecordBlasBuilds has said the build it belongs to was recorded. A
        // request the backend drops leaves the PREVIOUS structure resident and
        // untouched, so any state committed as though the build happened
        // describes a structure that does not exist.
        //
        // The fingerprint and the class are in here for the same reason as the
        // pose, and the fingerprint is the worst of the three to get wrong. Take
        // a resident Static geometry whose vertex address moved: the rebuild is
        // requested, the backend drops it, and committing the new fingerprint
        // anyway makes the next frame read geometryChanged == false with a BLAS
        // still resident — so DecideBuild returns nothing, and that structure
        // traces the OLD address for the rest of the session. On a Deformed
        // geometry it is the same suppression wearing criterion 2's clothes: the
        // rebuild is skipped and a REFIT runs in its place, against vertices the
        // tree was never built for.
        //
        // LastSeenFrame is NOT deferred. It answers "was this geometry offered
        // this frame", which is true whatever the backend did, and deferring it
        // would retire a live structure on the frame a build failed.
        struct PendingBlasCommit
        {
            GeometryKey Key;
            GeometryClass Class = GeometryClass::Unsupported;
            u64 GeometryFingerprint = 0;
            u32 DeformationRevision = 0;
            u32 ConsecutiveRefits = 0;
            bool HasDeformation = false;
        };
        TArray<PendingBlasCommit> m_PendingBlasCommits;
        TArray<GeometryKey> m_PendingRetires;

        SceneStats m_Stats{};
        bool m_VegetationProducerReady = true;
        bool m_VegetationCastersReady = true;
        VegetationBuildDebt m_VegetationBuildDebt;
        bool m_VegetationBuildsReady = true;
        // The hysteresis (VegetationPolicy::Recovered). Starting at the full
        // run: nothing has failed yet, so the first complete frame publishes.
        u32 m_VegetationCleanFrames = VegetationPolicy::RecoveryFrames;
        u32 m_VegetationShadowCleanFrames = VegetationPolicy::RecoveryFrames;
        u32 m_VegetationEngagements = 0u;
        u32 m_VegetationShadowEngagements = 0u;
        u64 m_FrameNumber = 0;
        u32 m_PreviousInstanceCount = 0;
        // The last Update recorded a TLAS build, so the backend's TLAS names
        // the structures that Update left resident. False after a failed build
        // or a world release: no address is published, and the next Update
        // rebuilds even an empty scene's TLAS.
        bool m_TlasCurrent = false;
        bool m_TlasFailureReported = false;                      ///< This run of unrecorded builds is in the log.
        u32 m_CompleteFrames = VegetationPolicy::RecoveryFrames; ///< See IsComplete.
        bool m_HasRenderOrigin = false;
        glm::vec3 m_RenderOrigin{ 0.0f };
    };
} // namespace OloEngine::RayTracing
