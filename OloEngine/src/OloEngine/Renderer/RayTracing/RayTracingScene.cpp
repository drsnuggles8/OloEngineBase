#include "OloEnginePCH.h"
#include "OloEngine/Renderer/RenderGraphOutOfBand.h"
#include "OloEngine/Renderer/RayTracing/RayTracingScene.h"
#include "OloEngine/Core/PerformanceProfiler.h"

#include "OloEngine/Math/Math.h"

#include <algorithm>
#include "OloEngine/Renderer/GPUScene/GPUScene.h"
#include "OloEngine/Renderer/GPUScene/GPUSceneTypes.h"
#include "OloEngine/Renderer/Material.h"
#include "OloEngine/Renderer/RendererAPI.h"
#include "OloEngine/Renderer/Support/RendererSupport.h"
#include "OloEngine/Renderer/Vertex.h"

#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanRayTracingBackend.h"
#endif

namespace OloEngine::RayTracing
{
    namespace
    {
        // A cheap, order-independent fingerprint of the fields a BLAS build
        // actually consumes. Deliberately NOT the whole record: the geometry
        // record's Generation and Flags change for reasons a BLAS does not
        // care about, and hashing them would rebuild every BLAS for nothing.
        //
        // Physical addresses normally distinguish a replacement geometry.
        // Deformed groom proxies alone publish a fresh vertex allocation for
        // each pose while keeping the same topology. Their content revision
        // requests a refit; counting that vertex address as a shape change
        // would force a full rebuild on every animated frame. The index
        // address still changes whenever GroomSurfaceCache changes the shape.
        [[nodiscard]] u64 FingerprintGeometry(const GPUSceneGeometry& geometry)
        {
            u64 hash = 1469598103934665603ull; // FNV-1a offset basis
            const auto mix = [&hash](u64 value)
            {
                hash ^= value;
                hash *= 1099511628211ull;
            };
            if ((geometry.Flags & (GPUSceneGeometryFlagGroom | GPUSceneGeometryFlagDeformed)) !=
                (GPUSceneGeometryFlagGroom | GPUSceneGeometryFlagDeformed))
            {
                mix(geometry.VertexAddress);
            }
            mix(geometry.IndexAddress);
            mix(static_cast<u64>(geometry.FirstIndex) | (static_cast<u64>(geometry.IndexCount) << 32));
            mix(static_cast<u64>(static_cast<u32>(geometry.BaseVertex)) | (static_cast<u64>(geometry.VertexCount) << 32));
            mix(static_cast<u64>(geometry.VertexFormat) | (static_cast<u64>(geometry.IndexFormat) << 32));
            return hash;
        }

        [[nodiscard]] bool GeometryIsTraceable(const GPUSceneGeometry& geometry)
        {
            // A build needs: real addresses on both streams, the one vertex
            // and index format the builder understands, and at least one
            // whole triangle. Anything else is Unsupported — counted, not
            // asserted, because a scene legitimately contains records the
            // canonical scene could not resolve.
            if ((geometry.Flags & GPUSceneGeometryFlagActive) == 0u)
            {
                return false;
            }
            if (geometry.VertexAddress == 0u || geometry.IndexAddress == 0u)
            {
                return false;
            }
            if (geometry.VertexFormat != static_cast<u32>(GPUSceneVertexFormat::OloVertex))
            {
                return false;
            }
            if (geometry.IndexFormat != static_cast<u32>(GPUSceneIndexFormat::UInt32))
            {
                return false;
            }
            return geometry.IndexCount >= 3u && (geometry.IndexCount % 3u) == 0u && geometry.VertexCount > 0u;
        }
    } // namespace

    std::unique_ptr<IRayTracingBackend> CreateRayTracingBackend()
    {
        // Neutral factory with an explicit switch, never a Platform/ TU that
        // unconditionally constructs its own backend — that shape is
        // rhi-abstraction-boundary.md §9a's leak, and it becomes a null volk
        // pointer on the other backend.
        switch (RendererAPI::GetAPI())
        {
            case RendererAPI::API::Vulkan:
#if OLO_WITH_VULKAN
                return CreateVulkanRayTracingBackend();
#else
                return nullptr;
#endif
            case RendererAPI::API::OpenGL:
            case RendererAPI::API::None:
                break;
        }
        return nullptr;
    }

    void RayTracingScene::Init()
    {
        if (m_Backend != nullptr)
        {
            return;
        }
        m_Backend = CreateRayTracingBackend();
        if (m_Backend == nullptr)
        {
            m_Capabilities = Capabilities{};
            m_Capabilities.Reason = UnsupportedReason::BackendNotVulkan;
            return;
        }
        m_Capabilities = m_Backend->GetCapabilities();
        if (!m_Capabilities.Supported)
        {
            // The backend exists but the device refused. Keep it — its
            // capability value carries the reason the renderer reports — but
            // nothing will ever be recorded through it.
            OLO_CORE_INFO("[RayTracing] scene unavailable: {}", m_Capabilities.ReasonText());
        }
    }

    void RayTracingScene::Shutdown()
    {
        if (m_Backend != nullptr)
        {
            m_Backend->Shutdown();
            m_Backend.reset();
        }
        m_Capabilities = Capabilities{};
        ForgetWorld();
    }

    void RayTracingScene::ReleaseWorld()
    {
        if (IsAvailable())
        {
            m_Backend->RetireWorld();
        }
        ForgetWorld();
    }

    void RayTracingScene::SkipFrame()
    {
        // Every Update sets the origin and only ForgetWorld clears it, so this
        // also covers an Update whose builds all failed.
        if (m_HasRenderOrigin)
        {
            ReleaseWorld();
        }
    }

    void RayTracingScene::ForgetWorld()
    {
        m_Blas.clear();
        m_Instances.Reset();
        m_PendingBuilds.Reset();
        m_PendingBlasCommits.Reset();
        m_PendingRetires.Reset();
        m_Stats = SceneStats{};
        m_PreviousInstanceCount = 0;
        m_TlasCurrent = false;
        m_TlasFailureReported = false;
        m_CompleteFrames = VegetationPolicy::RecoveryFrames;
        m_HasRenderOrigin = false;
        m_VegetationProducerReady = true;
        m_VegetationCastersReady = true;
        m_VegetationBuildsReady = true;
        m_VegetationBuildDebt = {};
        m_VegetationCleanFrames = VegetationPolicy::RecoveryFrames;
        m_VegetationShadowCleanFrames = VegetationPolicy::RecoveryFrames;
        m_VegetationEngagements = 0u;
        m_VegetationShadowEngagements = 0u;
    }

    void RayTracingScene::SetBackendForTesting(std::unique_ptr<IRayTracingBackend> backend)
    {
        m_Backend = std::move(backend);
        m_Capabilities = m_Backend != nullptr ? m_Backend->GetCapabilities() : Capabilities{};
    }

    GeometryClass RayTracingScene::Classify(const GPUSceneInstance& instance, const GPUSceneGeometry* geometry,
                                            const GPUSceneMaterial* material)
    {
        // Most-restrictive first, and every rejection lands in Unsupported so
        // it is COUNTED rather than silently dropped.
        if ((instance.Flags & GPUSceneInstanceFlagActive) == 0u)
        {
            return GeometryClass::Unsupported;
        }
        if (geometry == nullptr || !GeometryIsTraceable(*geometry))
        {
            return GeometryClass::Unsupported;
        }
        // The instance slot has to survive the 24-bit instanceCustomIndex, or
        // the shader resolves the wrong record on every hit.
        if (!FitsInstanceCustomIndex(instance.StableIndex))
        {
            return GeometryClass::Unsupported;
        }
        // A dead material slot means the alpha mode is unknown, and guessing
        // "opaque" would make a cutout mesh solid. Refuse instead.
        if (material == nullptr || (material->Flags & GPUSceneMaterialFlagActive) == 0u)
        {
            return GeometryClass::Unsupported;
        }

        // AN ANIMATED SURFACE WITH NO DEFORMED VERTEX STREAM IS NOT TRACEABLE,
        // and this refusal is the whole of it.
        //
        // The comment that used to sit here said skinned entities never reach
        // GPU Scene at all, which was true when #978 wrote it and stopped being
        // true when #1228 gave animated meshes canonical records. Nothing else
        // changed — so from that merge until this line existed, every skinned
        // character passed the checks above and took the RIGID path below,
        // earning a compacted, build-once BLAS holding its REST pose. It then
        // cast ray-traced shadows and appeared in reflections T-posed while the
        // raster path drew it mid-stride.
        //
        // Nothing announced it. The record is well-formed, the addresses are
        // real, the build succeeds, the validation layers see legal usage and
        // the counters all read healthy — the only evidence is the picture, in
        // a pass most scenes do not enable. That is precisely the shape
        // Renderer3DMeshSubmission.cpp already refuses for a skinned VIRTUAL
        // mesh, in a comment that names this exact failure: "Wrong geometry in
        // the TLAS is worse than none, because none is counted and this would
        // not be."
        //
        // So an animated instance is traced only when a deformed vertex stream
        // exists for it, and is a counted refusal otherwise.
        //
        // Two different flags on two different records answer the two halves,
        // and keeping them apart is the point:
        //
        //  * the INSTANCE says "this surface deforms" — a property of the
        //    entity, set from the caller's own statement (#1228);
        //  * the GEOMETRY says "this record's vertex stream IS the deformed
        //    one" — a property of the buffer, set by the producer (#1229).
        //
        // Animated with a deformed stream is Deformed: its vertices move every
        // frame, so it refits. Animated WITHOUT one is Unsupported, because the
        // only stream available is the shared rest surface and a BLAS built
        // from that traces a T-pose. The second case is not hypothetical — a
        // surface whose bone influences are missing, whose allocation failed,
        // or whose compute shader did not load all land here, and each is
        // counted by the producer as well.
        //
        // The instance flag is tested, never inferred from the deformation
        // revisions: both lanes are 0 on a rigid instance and 0 == 0 is the
        // DISCONTINUOUS reading, so inference would classify every rigid mesh
        // as a deforming one (animated-surface-records.md §3).
        // CPU morph overlays already contain the final vertices. They need
        // refits without claiming a skinned instance's pose history.
        const bool deformedStream = (geometry->Flags & GPUSceneGeometryFlagDeformed) != 0u;
        if (deformedStream || (instance.Flags & GPUSceneInstanceFlagAnimated) != 0u)
        {
            RendererSupport::Request request;
            request.Api = RendererSupport::Backend::Vulkan;
            request.GeometryFamily = RendererSupport::Geometry::SkinnedMesh;
            request.MotionKind = RendererSupport::Motion::Deformed;
            request.LightingTechnique = RendererSupport::Technique::RayTracedShadow;
            request.ShadowTechnique = RendererSupport::Shadow::RayTraced;
            RendererSupport::Capabilities capabilities;
            capabilities.RayQueries = true;
            capabilities.DeformedRayStream = deformedStream;
            return RendererSupport::Evaluate(request, capabilities).Status == RendererSupport::Outcome::Unsupported
                       ? GeometryClass::Unsupported
                       : GeometryClass::Deformed;
        }

        //
        // Virtualized-cluster entities USED to be on that list and no longer
        // are (issue #1144, ADR 0023). Nothing here knows about them: each
        // virtual-mesh part arrives as an ordinary rigid geometry + instance
        // pair built from the DAG's coarsest cut, so it classifies Static and
        // takes the build-once path like any other fixed mesh. That is the
        // whole reason the proxy is a FIXED cut rather than the live one — a
        // per-frame cut would need a new class and a new refit policy right
        // here.
        //
        // Masked takes precedence over the motion classes because it decides
        // the BLAS geometry FLAGS (opaque or not), which is a property of the
        // build; UpdatePolicyFor keeps its build-once behaviour.
        if (material->AlphaMode == static_cast<u32>(AlphaMode::Mask))
        {
            return GeometryClass::Masked;
        }

        // Rigid-dynamic vs static: the record tells us whether this instance
        // moved between frames. GPU Scene seeds PreviousTransform equal to
        // CurrentTransform on a fresh slot, so a first-frame instance reads as
        // static, which is correct — it has not moved.
        //
        // Bitwise, not float ==: these are the exact bytes GPU Scene encoded,
        // and "did the record change" is a byte question, not a numeric one.
        const bool moved = !Math::BitwiseEqual(instance.CurrentTransform, instance.PreviousTransform);
        return moved ? GeometryClass::RigidDynamic : GeometryClass::Static;
    }

    std::optional<BuildReason> RayTracingScene::DecideBuild(GeometryClass previousClass, GeometryClass currentClass,
                                                            bool geometryChanged, bool hasBlas, u32 consecutiveRefits,
                                                            bool deformationAdvanced)
    {
        if (UpdatePolicyFor(currentClass) == UpdatePolicy::Never)
        {
            return std::nullopt;
        }
        if (!hasBlas)
        {
            return BuildReason::FirstBuild;
        }
        // A class change under a stable identity means the BLAS was built with
        // the wrong flags (an opaque BLAS for what is now a cutout mesh, or a
        // compacted BLAS for what is now deformed). Neither can be fixed by a
        // refit.
        if (previousClass != currentClass)
        {
            return BuildReason::ClassChanged;
        }
        if (geometryChanged)
        {
            return BuildReason::GeometryChanged;
        }
        if (UpdatePolicyFor(currentClass) == UpdatePolicy::RefitOrRebuild)
        {
            // A surface that did not deform since its structure was built needs
            // nothing. The vertices under the BLAS are the vertices it was
            // built from, so a refit would reproduce the tree it already has at
            // the cost of a real BLAS update.
            //
            // This is checked BEFORE the budget heuristic on purpose: an idle
            // character must not accumulate refits it never performed and then
            // pay a full rebuild for standing still. A paused crowd costs zero
            // acceleration-structure work per frame, which is the difference
            // between "animated surfaces are supported" and "animated surfaces
            // are affordable".
            if (!deformationAdvanced)
            {
                return std::nullopt;
            }
            // The documented heuristic. A refit reuses the tree built for the
            // ORIGINAL vertex positions, so its quality decays as the vertices
            // drift; after kMaxConsecutiveRefits the run is broken with a full
            // rebuild. The counter is a run length, not a total, so a mesh
            // that stops deforming stops rebuilding.
            return consecutiveRefits >= kMaxConsecutiveRefits ? BuildReason::DeformedRefitBudget
                                                              : BuildReason::DeformedRefit;
        }
        // Build-once classes with an unchanged record: nothing to do. This is
        // the acceptance criterion "rigid transform changes update TLAS state
        // without rebuilding static BLASes" — a moved rigid instance changes
        // its INSTANCE record, never its GEOMETRY record, so it never gets
        // here with geometryChanged set.
        return std::nullopt;
    }

    TlasBuildReason RayTracingScene::DecideTlasBuild(u32 previousInstanceCount, u32 currentInstanceCount,
                                                     bool topologyChanged, bool renderOriginRebased, bool everBuilt)
    {
        if (!everBuilt)
        {
            return TlasBuildReason::FirstBuild;
        }
        if (currentInstanceCount > previousInstanceCount)
        {
            return TlasBuildReason::InstanceCountGrew;
        }
        // A refit cannot re-point an instance at a different BLAS, so any
        // change to which acceleration structures are referenced is a rebuild.
        if (topologyChanged)
        {
            return TlasBuildReason::TopologyChanged;
        }
        if (renderOriginRebased)
        {
            return TlasBuildReason::RenderOriginRebased;
        }
        // Shrinking is allowed to refit down to a point: a TLAS built for N
        // instances can be updated with fewer, but the empty space is dead
        // weight in the tree. Rebuild once it has halved.
        if (currentInstanceCount * 2u < previousInstanceCount)
        {
            return TlasBuildReason::InstanceCountShrank;
        }
        return TlasBuildReason::Update;
    }

    void RayTracingScene::Update(const GPUScene& scene, bool vegetationOutputTrusted, std::span<const u64> untrustedDeformedOutputs)
    {
        OLO_PERF_SCOPE_AUTO("RayTracing::SceneUpdate");
        m_Stats.Frame.Reset();
        m_VegetationBuildDebt = {};
        if (!IsAvailable())
        {
            return;
        }

        ++m_FrameNumber;
        // Out-of-band ledger (#1331): the BLAS builds read the deformed
        // buffers, and the build / refit below rewrites the TLAS.
        RGOutOfBand::Note(RGOutOfBandBoundaries::DeformedVertices, RGOutOfBandAccess::Read);
        RGOutOfBand::Note(RGOutOfBandBoundaries::SceneTLAS, RGOutOfBandAccess::Write);
        const glm::vec3 renderOrigin = scene.GetRenderOrigin();
        // A camera-relative origin rebase re-encodes every instance transform
        // in the same frame, so it is a whole-TLAS event rather than N
        // per-instance ones. Compared bitwise for the same reason as the
        // transforms: these are the exact bytes GPU Scene encoded against, and
        // a spurious "rebased" costs one extra rebuild while a missed one
        // leaves every instance in the wrong place.
        const bool renderOriginRebased = m_HasRenderOrigin && !Math::BitwiseEqual(renderOrigin, m_RenderOrigin);
        m_RenderOrigin = renderOrigin;
        m_HasRenderOrigin = true;

        m_Instances.Reset();
        m_PendingBuilds.Reset();
        m_PendingBlasCommits.Reset();
        m_PendingRetires.Reset();

        ResidentCounters resident{};
        // NOT seeded from renderOriginRebased. Both force a rebuild, but they
        // are different ANSWERS to "why", and the rebuild reason is a
        // telemetry item the issue asks for by name — conflating them makes
        // every rebase read as a topology change in the counters.
        bool topologyChanged = false;

        // A BLAS is per GEOMETRY, an instance is per INSTANCE, and several
        // instances routinely share one geometry. So the instance walk
        // ACCUMULATES per-geometry demand and a second pass decides the builds:
        // pushing a build inside the instance loop would hand
        // vkCmdBuildAccelerationStructuresKHR two entries writing the same
        // destination structure, which is invalid usage.
        struct GeometryDemand
        {
            const GPUSceneGeometry* Record = nullptr;
            UpdatePolicy Policy = UpdatePolicy::BuildOnce;
            // The class this geometry is COUNTED as. Distinct from Policy
            // because "how is this BLAS updated" and "what is it" are
            // different questions: a Masked mesh is still built once.
            GeometryClass ReportedClass = GeometryClass::Static;
            u64 Fingerprint = 0;
            // Each deformed vertex stream has one producer. Rigid crowd
            // members sharing their owner's overlay all report the same
            // content revision, so any member supplies it for the whole BLAS.
            u32 DeformationRevision = 0;
        };
        std::unordered_map<GeometryKey, GeometryDemand, GeometryKeyHash> demand;

        {
            OLO_PERF_SCOPE_AUTO("RayTracing::Walk");
            const u32 instanceSlots = scene.GetInstanceSlotCount();
            for (u32 slot = 0; slot < instanceSlots; ++slot)
            {
                const GPUSceneInstance* instance = scene.GetLiveInstanceRecordBySlot(slot);
                if (instance == nullptr || (instance->Flags & GPUSceneInstanceFlagTransformOnly) != 0u)
                {
                    continue;
                }

                const GPUSceneGeometry* geometry =
                    scene.GetLiveGeometryRecordBySlot(instance->GeometryIndex, instance->GeometryGeneration);
                // Raster source topology has its own proxy coverage counters.
                // Counting it as a rejected BLAS would double-count the part.
                if (geometry && (geometry->Flags & (GPUSceneGeometryFlagVirtualTriangles | GPUSceneGeometryFlagCurves)) != 0u)
                {
                    continue;
                }
                const GPUSceneMaterial* material =
                    scene.GetLiveMaterialRecordBySlot(instance->MaterialIndex, instance->MaterialGeneration);

                const GeometryClass geometryClass = Classify(*instance, geometry, material);
                if (geometryClass == GeometryClass::Unsupported)
                {
                    // Counted per INSTANCE, and reported as an instance count:
                    // rejection is an instance-level verdict (a dead material slot
                    // rejects one instance of a mesh other instances still trace).
                    ++resident.UnsupportedInstances;
                    ++m_Stats.Frame.InstancesSkipped;
                    // ...and an ANIMATED refusal is broken out, because it is the
                    // one row here that means "this should have been traceable".
                    // Ticked from the instance's own flag rather than from the
                    // class, since Unsupported is the one class that does not say
                    // why it was reached.
                    if ((instance->Flags & GPUSceneInstanceFlagAnimated) != 0u)
                    {
                        ++resident.AnimatedInstancesRefused;
                    }
                    continue;
                }

                const GeometryKey key{ instance->GeometryIndex, instance->GeometryGeneration };
                GeometryDemand& entry = demand[key];
                entry.Record = geometry;
                entry.Fingerprint = FingerprintGeometry(*geometry);
                // The strictest policy any instance of this geometry asks for
                // wins: one deformed user means the shared BLAS has to stay
                // refittable for everyone.
                if (UpdatePolicyFor(geometryClass) == UpdatePolicy::RefitOrRebuild)
                {
                    entry.Policy = UpdatePolicy::RefitOrRebuild;
                }
                // ...and the strictest CLASS is what the geometry is reported as,
                // for the same reason: a mesh used both opaquely and as a cutout
                // reports once, as Masked.
                entry.ReportedClass = MostRestrictive(entry.ReportedClass, geometryClass);
                if (geometryClass == GeometryClass::Deformed)
                {
                    entry.DeformationRevision = instance->DeformedContentRevision;
                }

                InstanceRecord record{};
                record.Transform[0] = instance->CurrentTransform.Row0;
                record.Transform[1] = instance->CurrentTransform.Row1;
                record.Transform[2] = instance->CurrentTransform.Row2;
                record.CustomIndex = instance->StableIndex;
                record.Mask = PackInstanceMask(instance->VisibilityMask);
                // Opacity is decided PER INSTANCE, not baked into the shared BLAS:
                // VK_GEOMETRY_INSTANCE_FORCE_OPAQUE / FORCE_NO_OPAQUE override the
                // geometry's own flag, so one mesh used opaquely by one entity and
                // as a cutout by another needs one BLAS, not two.
                //
                // Read from the MATERIAL rather than from the class, and that is a
                // fix rather than a restatement (issue #1229). GeometryClass has
                // one slot and a surface can be two things at once: an alpha-masked
                // character is both Masked and Deformed, and since Deformed is the
                // more restrictive of the two it is what Classify returns. Deriving
                // opacity from the class would therefore hand every animated cutout
                // FORCE_OPAQUE and trace its leaves and hair cards as solid quads —
                // silently, because the only symptom is a shadow with the wrong
                // outline.
                //
                // Asking the material is also simply the truer question: opacity IS
                // a material property, which is what the BLAS geometry flag comment
                // in the Vulkan backend has said since #978. For a rigid instance
                // this is exactly what RequiresCandidateConfirmation(class) already
                // computed, so nothing about the rigid path changes.
                record.ForceOpaque = material->AlphaMode != static_cast<u32>(AlphaMode::Mask);
                record.Geometry = key;
                m_Instances.Add(record);
            }
        }

        {
            OLO_PERF_SCOPE_AUTO("RayTracing::Decide");
            // Second pass: at most one build request per geometry.
            for (const auto& [key, entry] : demand)
            {
                auto found = m_Blas.find(key);
                const bool known = found != m_Blas.end();
                const GeometryClass buildClass =
                    entry.Policy == UpdatePolicy::RefitOrRebuild ? GeometryClass::Deformed : GeometryClass::Static;
                const GeometryClass previousClass = known ? found->second.Class : buildClass;
                const bool geometryChanged = known && found->second.GeometryFingerprint != entry.Fingerprint;
                const u32 consecutiveRefits = known ? found->second.ConsecutiveRefits : 0u;

                // Has this surface's POSE moved since the structure was built?
                //
                // The geometry fingerprint cannot answer it: a deformation rewrites
                // the vertex BYTES in place and leaves every field of the geometry
                // record — both addresses, both counts, both formats — exactly as
                // it found them.
                //
                // Nor can the SKELETON's deformation revision, which is the obvious
                // candidate and is wrong. #1226 advances bone history once per
                // frame for every skinned entity whether or not it animated, so
                // that counter ticks for a character standing perfectly still.
                // Measured on the fox scene in edit mode with a fixed pose, driving
                // this from it produced a refit every frame and a full rebuild
                // every eighth — for a character that never moved.
                //
                // What answers it is the PRODUCER's content revision, which
                // advances only when the deformed vertex stream was actually
                // rewritten (GPUSceneInstance::DeformedContentRevision).
                //
                // A structure that has never carried a revision must build: that is
                // the first sight of a new character, whose skeleton legitimately
                // sits at revision 0.
                const bool deformationAdvanced =
                    !known || !found->second.HasDeformation || found->second.DeformationRevision != entry.DeformationRevision;

                if (!known)
                {
                    topologyChanged = true;
                }

                const auto reason = DecideBuild(previousClass, buildClass, geometryChanged,
                                                known && m_Backend->IsBlasResident(key), consecutiveRefits,
                                                deformationAdvanced);

                // ONE structure, counted once. This loop is per unique geometry,
                // which is what a BLAS is — the instance walk above would have
                // counted a mesh drawn 500 times as 500 acceleration structures.
                ++resident.BlasByClass[static_cast<sizet>(entry.ReportedClass)];

                BlasState& state = m_Blas[key];
                // LastSeenFrame only. It answers "was this geometry offered this
                // frame", which is true whatever the backend goes on to do, and it
                // is what the retire-by-absence loop reads — deferring it would
                // retire a live structure on the frame one of its builds failed.
                state.LastSeenFrame = m_FrameNumber;
                if (!reason.has_value())
                {
                    // Nothing was requested, which means DecideBuild found the class
                    // and the fingerprint unchanged — that is WHY it asked for no
                    // build. Committing them here is therefore a no-op that keeps a
                    // first-sight entry consistent, and it cannot describe a
                    // structure that failed to appear.
                    state.Class = buildClass;
                    state.GeometryFingerprint = entry.Fingerprint;
                    state.Outdated = false;
                }
                // A vegetation record whose deformed output was never written this
                // frame must not be built over: the buffer still holds the previous
                // frame's contents, or nothing at all. Dropping the request leaves
                // the previous structure resident and untouched, which is exactly
                // what a build the backend declines to record already means.
                // The same for a skinned surface (#1354): its producer rolled
                // back this frame's dispatches after the record named the new
                // revision, so the stream holds the previous pose (or zeros).
                const u32 flags = entry.Record->Flags;
                const bool vegetation = (flags & GPUSceneGeometryFlagVegetation) != 0u;
                const bool skinned = (flags & GPUSceneGeometryFlagDeformed) != 0u && !vegetation &&
                                     (flags & GPUSceneGeometryFlagGroom) == 0u;
                const bool streamUntrusted = skinned && std::ranges::find(untrustedDeformedOutputs, entry.Record->VertexAddress) !=
                                                            untrustedDeformedOutputs.end();
                const bool buildableThisFrame = (!vegetation || vegetationOutputTrusted) && !streamUntrusted;
                state.Budgeted = vegetation || (flags & GPUSceneGeometryFlagGroom) != 0u;
                if (reason.has_value() && streamUntrusted)
                    ++m_Stats.Frame.DeformedBuildsDeferred;
                if (reason.has_value() && buildableThisFrame)
                {
                    // The pose and the refit run are NOT committed here. Reaching
                    // this point means the build was REQUESTED; whether the backend
                    // records it is unknown until RecordBlasBuilds returns, and a
                    // request it drops leaves the previous structure resident and
                    // untouched.
                    //
                    // Committing here would mark that structure built-at-this-pose
                    // while it still holds the previous one, and the next frame
                    // would read deformationAdvanced == false and never refit it
                    // again — a character frozen mid-stride for the session.
                    // Deferred to after the record call below.
                    //
                    // A refit extends the run; any full rebuild resets it, so a
                    // geometry that stops deforming keeps its run length rather
                    // than rebuilding on the next change.
                    m_PendingBlasCommits.Add(PendingBlasCommit{
                        .Key = key,
                        .Class = buildClass,
                        .GeometryFingerprint = entry.Fingerprint,
                        .DeformationRevision = entry.DeformationRevision,
                        .ConsecutiveRefits = *reason == BuildReason::DeformedRefit ? consecutiveRefits + 1u : 0u,
                        .HasDeformation = buildClass == GeometryClass::Deformed,
                    });
                    m_PendingBuilds.Add(BlasBuildRequest{
                        .Key = key,
                        .Class = buildClass,
                        .Reason = *reason,
                        .VertexAddress = entry.Record->VertexAddress,
                        .IndexAddress = entry.Record->IndexAddress,
                        .VertexStride = static_cast<u32>(sizeof(Vertex)),
                        .VertexCount = entry.Record->VertexCount,
                        .FirstIndex = entry.Record->FirstIndex,
                        .IndexCount = entry.Record->IndexCount,
                        .BaseVertex = entry.Record->BaseVertex,
                        .Vegetation = (entry.Record->Flags & GPUSceneGeometryFlagVegetation) != 0u,
                        .Groom = (entry.Record->Flags & GPUSceneGeometryFlagGroom) != 0u,
                    });
                }
            }
        }

        // Retire every BLAS whose geometry did not come back this frame. GPU
        // Scene's removal mechanism is "not re-staged", so this is the only
        // signal there is — and it is why a stale TLAS record cannot survive:
        // the instance list is rebuilt from live records every frame, never
        // patched, so a dead instance is simply absent from the next build.
        for (const auto& [key, state] : m_Blas)
        {
            if (state.LastSeenFrame != m_FrameNumber)
            {
                m_PendingRetires.Add(key);
            }
        }
        for (const GeometryKey& key : m_PendingRetires)
        {
            m_Backend->RetireBlas(key);
            m_Blas.erase(key);
            ++m_Stats.Frame.BlasRetired;
            topologyChanged = true;
        }

        // Builds first: the TLAS build reads the BLASes, and both are recorded
        // into the same command buffer in this order.
        //
        // CALLED UNCONDITIONALLY, even with nothing to build. Compaction is a
        // multi-frame handshake polled from inside this call, and a settled
        // scene — which is most scenes, most of the time — produces no builds
        // at all. Guarding this on a non-empty list is how compaction silently
        // never completes in production while a test that calls the backend
        // directly still passes.
        u32 recorded = 0u;
        {
            OLO_PERF_SCOPE_AUTO("RayTracing::RecordBlas");
            recorded = m_Backend->RecordBlasBuilds({ m_PendingBuilds.GetData(), static_cast<sizet>(m_PendingBuilds.Num()) });
        }
        const bool everyBuildRecorded = recorded == m_PendingBuilds.Num();
        // Vegetation readiness follows the VEGETATION builds, not the batch: a
        // dropped build somewhere else in the scene is not a reason to withhold
        // the canopy. A backend that reports only a count answers false from
        // WasBlasBuildRecorded, which keeps the conservative all-or-nothing.
        m_VegetationBuildsReady = everyBuildRecorded ||
                                  std::all_of(m_PendingBuilds.begin(), m_PendingBuilds.end(), [this](const auto& build)
                                              { return !build.Vegetation || m_Backend->WasBlasBuildRecorded(build.Key); });
        // The technique's hysteresis (#1354), once a frame: this frame's raw
        // readiness extends or breaks the run of complete frames.
        const auto publish = [](bool complete, u32& cleanFrames, u32& engagements)
        {
            const bool was = cleanFrames >= VegetationPolicy::RecoveryFrames;
            const bool now = VegetationPolicy::Recovered(complete, cleanFrames);
            if (was && !now)
                ++engagements;
        };
        publish(m_VegetationProducerReady && m_VegetationBuildsReady, m_VegetationCleanFrames, m_VegetationEngagements);
        publish(m_VegetationCastersReady && m_VegetationBuildsReady, m_VegetationShadowCleanFrames, m_VegetationShadowEngagements);
        if (!everyBuildRecorded)
        {
            OLO_CORE_WARN("[RayTracing] {} of {} BLAS builds could not be recorded this frame",
                          m_PendingBuilds.Num() - recorded, m_PendingBuilds.Num());
            // What the vegetation producer must leave room for next frame.
            for (const BlasBuildRequest& build : m_PendingBuilds)
            {
                if (!build.Vegetation || m_Backend->WasBlasBuildRecorded(build.Key))
                    continue;
                ++m_VegetationBuildDebt.Builds;
                m_VegetationBuildDebt.Vertices += build.VertexCount;
                m_VegetationBuildDebt.Triangles += build.TriangleCount();
            }
        }

        // Commit only acknowledged writes. Vulkan reports keys so bounded
        // warming makes progress after a partial batch; count-only backends
        // retain the conservative all-or-nothing acknowledgement.
        for (const PendingBlasCommit& commit : m_PendingBlasCommits)
        {
            const bool built = everyBuildRecorded || m_Backend->WasBlasBuildRecorded(commit.Key);
            if (auto found = m_Blas.find(commit.Key); found != m_Blas.end())
            {
                found->second.Outdated = !built;
                if (!built)
                    continue;
                found->second.Class = commit.Class;
                found->second.GeometryFingerprint = commit.GeometryFingerprint;
                found->second.DeformationRevision = commit.DeformationRevision;
                found->second.HasDeformation = commit.HasDeformation;
                found->second.ConsecutiveRefits = commit.ConsecutiveRefits;
            }
        }
        m_PendingBlasCommits.Reset();

        // Belt to the retire loop's braces: a build that failed above would
        // otherwise leave an instance in the TLAS pointing at no structure.
        // One of them missing also makes the scene partial, unless its class may
        // be left out for its budget and answers for that itself.
        u32 missing = 0u;
        m_Instances.RemoveAll([this, &missing](const InstanceRecord& record)
                              {
                                  if (m_Backend->IsBlasResident(record.Geometry))
                                      return false;
                                  missing += m_Blas.at(record.Geometry).Budgeted ? 0u : 1u;
                                  return true; });
        // A failed refit or rebuild leaves the previous structure resident, so its
        // instances stay in the TLAS at the old pose or with the old triangles.
        // The backend caps only the budgeted classes, so this is always a failure.
        // Remembered per structure: a frame whose deformed stream is untrusted asks
        // for no build, and must not pass for a frame that caught up. With neither,
        // every structure was built or already matched, and nothing is scanned.
        const bool caughtUp = everyBuildRecorded && untrustedDeformedOutputs.empty();
        const auto stale = caughtUp ? 0 : std::ranges::count_if(m_Blas, [this](const auto& entry)
                                                                { return entry.second.Outdated && !entry.second.Budgeted && m_Backend->IsBlasResident(entry.first); });

        const u32 instanceCount = static_cast<u32>(m_Instances.Num());
        const TlasBuildReason requested = DecideTlasBuild(m_PreviousInstanceCount, instanceCount, topologyChanged,
                                                          renderOriginRebased, m_TlasCurrent);
        TlasBuildResult result{ .Reason = requested };
        {
            OLO_PERF_SCOPE_AUTO("RayTracing::RecordTlas");
            result = m_Backend->RecordTlasBuild({ m_Instances.GetData(), static_cast<sizet>(m_Instances.Num()) }, requested);
        }
        // Published only when recorded (#2130). A TLAS kept from an earlier
        // frame names whatever was resident then, and this Update may have
        // retired some of it: tracing it reads freed acceleration structures.
        m_TlasCurrent = result.Recorded;
        // A partial or stale scene is not traced (#2167): the effects keep their
        // raster fallback, which shows everything, and every Update asks for the missing
        // builds again. Not only on a consumer's first frame, because nothing here
        // knows which Update a consumer traces first: the path tracer starts one
        // frame after the TLAS exists.
        const bool wasComplete = IsComplete();
        if (!VegetationPolicy::Recovered(missing == 0u && stale == 0, m_CompleteFrames) && wasComplete)
        {
            OLO_CORE_WARN("[RayTracing] {} instances have no BLAS and {} BLASes are out of date, so the TLAS would trace a "
                          "partial or stale scene; ray-traced effects are withheld until every one is built",
                          missing, stale);
        }
        const u32 tracedInstances = result.Recorded ? instanceCount : 0u;
        if (!result.Recorded)
        {
            // Once per run of failures: under lasting memory pressure this is
            // every frame.
            if (!m_TlasFailureReported)
            {
                OLO_CORE_WARN("[RayTracing] a TLAS build could not be recorded; ray-traced effects are withheld until one is");
                m_TlasFailureReported = true;
            }
        }
        else
        {
            m_TlasFailureReported = false;
            if (result.Reason == TlasBuildReason::Update)
            {
                ++m_Stats.Frame.TlasUpdates;
            }
            else
            {
                ++m_Stats.Frame.TlasBuilds;
            }
            m_Stats.LastTlasReason = result.Reason;
        }
        m_Stats.Frame.InstancesTraced = tracedInstances;
        m_PreviousInstanceCount = tracedInstances;

        resident.TlasInstances = tracedInstances;
        m_Stats.Resident = resident;
        m_Backend->PublishStats(m_Stats);
    }

    void RayTracingScene::RecordBuildToReadBarrier()
    {
        if (IsAvailable())
        {
            m_Backend->RecordBuildToReadBarrier();
        }
    }

    void RayTracingScene::RecordDeformToBuildBarrier()
    {
        if (IsAvailable())
        {
            m_Backend->RecordDeformToBuildBarrier();
        }
    }

    u64 RayTracingScene::CurrentTlasAddress() const
    {
        return IsAvailable() && m_TlasCurrent ? m_Backend->GetTlasDeviceAddress() : 0u;
    }

    u64 RayTracingScene::GetTlasDeviceAddress() const
    {
        return IsComplete() && IsVegetationReady() ? CurrentTlasAddress() : 0u;
    }

    u64 RayTracingScene::GetTlasDeviceAddressForTrace() const
    {
        const u64 address = GetTlasDeviceAddress();
        if (address != 0u)
            RGOutOfBand::Note(RGOutOfBandBoundaries::SceneTLAS, RGOutOfBandAccess::Read);
        return address;
    }

    u64 RayTracingScene::EstimateDeformedBlasBytes(u32 vertexCount, u32 triangleCount) const
    {
        return IsAvailable() ? m_Backend->EstimateBlasBytes(GeometryClass::Deformed, vertexCount,
                                                            static_cast<u32>(sizeof(Vertex)), triangleCount)
                             : 0u;
    }

    u64 RayTracingScene::GetShadowTlasDeviceAddress() const
    {
        return IsComplete() && IsVegetationReadyForShadowRays() ? CurrentTlasAddress() : 0u;
    }

    bool RayTracingScene::IsTlasWithheld() const
    {
        return CurrentTlasAddress() != 0u && GetTlasDeviceAddress() == 0u;
    }

    bool RayTracingScene::IsShadowTlasWithheld() const
    {
        return CurrentTlasAddress() != 0u && GetShadowTlasDeviceAddress() == 0u;
    }

    u64 RayTracingScene::GetShadowTlasDeviceAddressForTrace() const
    {
        const u64 address = GetShadowTlasDeviceAddress();
        if (address != 0u)
            RGOutOfBand::Note(RGOutOfBandBoundaries::SceneTLAS, RGOutOfBandAccess::Read);
        return address;
    }
} // namespace OloEngine::RayTracing
