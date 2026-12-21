#pragma once

#include "OloEngine/Containers/LinkedList.h"
#include <span>

// =============================================================================
// GroomRenderPass.h — the production strand visibility pass. Issue #1246.
//
// WHERE IT SITS, AND WHY THERE. In the SceneColor read-modify-write chain,
// after the lit scene and before the transparent modifiers. By then the scene
// framebuffer holds lit colour AND a populated depth attachment on every path —
// forward and Forward+ write it directly, and DeferredLightingPass blits the
// G-Buffer's depth into it immediately before ForwardOverlayRenderPass runs, for
// exactly this reason. So one forward-style pass composes depth-correctly
// against opaque geometry on all three paths without a G-Buffer variant, which
// is what acceptance criterion 2 asks for and what keeps the diff one pass
// rather than three.
//
// REGISTERED ON EVERY PATH AND EVERY BACKEND, AND IT SELF-DISABLES IN Execute.
// Gating registration on a capability would cull the node for the SESSION,
// because the graph fingerprints topology and caches it — the trap
// technique-selection-seams.md §"Hash the new gate into the graph fingerprint"
// describes. A frame with no grooms costs one culled node.
//
// IT SHADES HAIR SINCE #1247, BUT ONLY WHERE A MATERIAL WAS AUTHORED. A
// request carrying a GroomFibreComponent is lit by the scene's lights and its
// environment through the fibre BCSDF (Groom/GroomFibreScattering.h); a request
// without one renders #1246's neutral root-to-tip ramp, unchanged. The lighting
// happens in THIS forward-style pass on all three rendering paths, which is
// what makes the material identical across them rather than three shaders that
// agree by inspection.
//
// SHADOWS. It does not participate in the G-Buffer. The coat's shadow on
// ITSELF is #1248's density volume, marched per light in GroomStrand.glsl. The
// coat's shadow on the body and the scene, and the scene's shadow on the coat,
// are the engine's shadow techniques (#1323, re-landed by #1523): a groom with
// a GroomSceneShadowComponent is a caster family in ShadowRenderPass — which
// runs BEFORE this pass and so borrows this pass's geometry through
// AcquireShadowCaster — and its fragments sample the scene's shadow term at
// the coat's light-exit point. BeginFrame is what makes the two consumers of
// one cache agree about which frame it is.
//
// IT DOES NOT REPLACE GroomPreview. The debug preview draws the same asset as
// debug lines and stays, because it answers a different question (did this
// groom IMPORT correctly) and is the only view that shows roots, groups and
// curve direction. Criterion 4's "diagnostic curve rendering is not advertised
// as a finished quality tier" is satisfied by the two being separate, visibly
// named things — not by deleting one.
// =============================================================================

#include "OloEngine/Core/Base.h"
#include "OloEngine/Groom/CoatRebuildBudget.h"
#include "OloEngine/Groom/GroomCacheDemotions.h"
#include "OloEngine/Groom/GroomCasterPose.h"
#include "OloEngine/Groom/GroomCoatShadowTechnique.h"
#include "OloEngine/Groom/GroomGpuDeformation.h"
#include "OloEngine/Groom/GroomPreparedCoatVolume.h"
#include "OloEngine/Groom/GroomStrandMesh.h"
#include "OloEngine/Groom/GroomSoftIntersection.h"
#include "OloEngine/Groom/GroomStrandRequest.h"
#include "OloEngine/Groom/GroomStreaming.h"
#include "OloEngine/Renderer/VertexBuffer.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Renderer/RGCommandContext.h"
#include "OloEngine/Renderer/RenderGraphNode.h"
#include "OloEngine/Renderer/ResourceHandle.h"

#include "OloEngine/Renderer/Debug/RendererMemoryReport.h"

#include <array>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <limits>
#include <optional>

namespace OloEngine
{
    class ComputeShader;
    class Framebuffer;
    class IndexBuffer;
    class Shader;
    class StorageBuffer;
    class Texture3D;
    class UniformBuffer;
    class VertexArray;
    class VertexBuffer;

    // What the frame RESOLVED, gathered by RenderPipeline and handed here.
    // Every field is a result, never a request — see GroomCompositionInputs.
    struct GroomFrameState
    {
        /// Monotonic frame counter for the stochastic hash. Must advance every
        /// frame or the "stochastic" mode is a fixed dither pattern.
        ///
        /// Fed from Renderer3D's StochasticFrameIndex — the same counter the
        /// ray-traced shadow pass jitters on — so two stochastic consumers
        /// cannot drift into agreeing with each other frame after frame.
        u32 FrameIndex = 0;
        /// TAA or a temporal upscaler is running and will consume this output.
        bool TemporalResolveActive = false;
        /// The OIT accumulation and revealage targets exist this frame.
        bool OITTargetsAvailable = false;
        // The same lifetime as SetRequests. Both LOD tiers share a link.
        std::span<const GPUSceneDrawLink> DrawLinks;
        glm::vec3 OriginDelta{ 0.0f };
    };

    // When the "strand cache over budget" warning is worth a log line (#1431).
    //
    // Over budget with every entry in use is a STEADY STATE, not an event: a
    // scene whose coats outgrow the budget stays there every frame, and a line
    // per frame buried every other warning in the log. So the line is said on
    // the transition into the state, and again only when the overage has grown
    // materially since it was last said; dropping back under the budget re-arms
    // it. The per-frame number lives in GroomRenderStats::CacheOverBudgetBytes,
    // which is where a reader who wants it continuously looks.
    class GroomCacheBudgetWarningGate
    {
      public:
        /// "Materially": at least a quarter more than the overage last logged,
        /// and at least a MiB more, so a small overage creeping up a few
        /// kilobytes at a time does not re-log at every step.
        static constexpr u64 kGrowthNumerator = 5;
        static constexpr u64 kGrowthDenominator = 4;
        static constexpr u64 kMinGrowthBytes = 1024ull * 1024ull;

        /// Feeds one frame's overage (0 when within budget). True when this
        /// frame should log it.
        [[nodiscard]] bool Observe(u64 overBytes) noexcept
        {
            if (overBytes == 0)
            {
                m_LoggedOverBytes = 0;
                return false;
            }
            const bool entered = m_LoggedOverBytes == 0;
            const bool grew = overBytes >= m_LoggedOverBytes + kMinGrowthBytes &&
                              overBytes * kGrowthDenominator >= m_LoggedOverBytes * kGrowthNumerator;
            if (!entered && !grew)
            {
                return false;
            }
            m_LoggedOverBytes = overBytes;
            return true;
        }

        [[nodiscard]] u64 LoggedOverBytes() const noexcept
        {
            return m_LoggedOverBytes;
        }

      private:
        u64 m_LoggedOverBytes = 0;
    };

    // What the pass did, for the editor's panel and the PR's evidence.
    /// The groom caster family's tallies for one frame (#1323), written by
    /// ShadowRenderPass while it draws and read back through GroomRenderStats,
    /// so the editor has ONE groom readout that answers both directions.
    struct GroomShadowCasterStats
    {
        /// Requests whose GroomSceneShadowComponent asked them to cast.
        u32 GroomsAskedToCast = 0;
        /// Of those, the ones that had geometry and were submitted as casters.
        u32 GroomsCasting = 0;
        /// Of those, the ones that produced NO geometry — an empty build, or a
        /// budget that selected nothing. Non-zero is the honest answer to a
        /// coat that renders and casts nothing, and it is a different fault
        /// from "the family was never wired into this technique".
        u32 GroomsWithoutGeometry = 0;

        /// Draws issued, per technique. ONE COUNTER PER TECHNIQUE RATHER THAN
        /// ONE IN ALL, and that is the point:
        /// virtual-geometry-into-a-second-shadow-technique.md says a family
        /// reaches a technique only if somebody wired it there and that NOTHING
        /// detects the gap. A zero here, next to a non-zero GroomsCasting and a
        /// light that technique serves, is what detects it.
        u32 CascadeDraws = 0;
        u32 AtlasDraws = 0;
        u32 VirtualShadowLevelDraws = 0;
        /// Layer draws into the Virtual Shadow Map's LOCAL-LIGHT layers (#1592):
        /// a lamp's cube faces or spot that a coat's box reaches. Until #1592
        /// nothing drew a groom there, and a lamp the VSM served cast no coat
        /// shadow.
        u32 VirtualShadowLocalLayerDraws = 0;
        /// The lamps the VSM served from those layers this frame, so a zero
        /// above can be read: no lamp at all, or lamps none of whose faces a
        /// coat reaches -- or lamps that reach a coat and drew none of it.
        u32 VirtualShadowLocalLights = 0;
        /// Strand segments those draws submitted, summed over every view (a VSM
        /// view's GPU stage still drops what lands on cached pages), and
        /// what they would have rasterised casting every strand (#1533 E1). A
        /// view casts the share of a coat its width floor allows
        /// (GroomShadowCasterFraction), so the ratio is the saving; equal means
        /// every view cast whole coats.
        u64 SegmentsCast = 0;
        u64 SegmentsWhole = 0;
        /// Virtual Shadow Map page footprints invalidated for a moving or
        /// deforming coat this frame. A coat that moves while this stays zero
        /// leaves its old silhouette in the cached pages.
        u32 VirtualShadowInvalidations = 0;
        /// Which directional technique owned the sun this frame, so a zero in
        /// one of the two directional counters can be read as "not this
        /// frame's technique" rather than as a hole.
        bool VirtualShadowMapActive = false;

        void Reset() noexcept
        {
            *this = GroomShadowCasterStats{};
        }
    };

    struct GroomRenderStats
    {
        u32 GroomsSubmitted = 0;
        u32 GroomsDrawn = 0;
        u32 StrandsDrawn = 0;
        u32 SegmentsDrawn = 0;
        u32 TrianglesDrawn = 0;
        /// GPU bytes the strand cache holds, the aggregate its budget and
        /// eviction work against: strand geometry, caster orders, deformation
        /// buffers AND coat volumes (Memory breaks it down; the coat volumes
        /// are in it, so never add CoatShadow.ResidentBytes on top).
        u64 CachedBytes = 0;
        /// What the pass holds, by allocation (#1533). LOGICAL bytes -- what the
        /// pass asked the RHI and the host allocator for -- not a driver-reported
        /// VRAM measurement: a driver pads, aligns and may keep staging copies.
        struct MemoryBreakdown
        {
            // GPU, inside the cache budget. Each shared rest stream counts once,
            // however many entities draw it. These five sum to CachedBytes.
            u64 StrandVertexBytes = 0; ///< rest streams' and CPU-path entries' vertex buffers
            u64 StrandIndexBytes = 0;  ///< their main index buffers
            u64 CasterIndexBytes = 0;  ///< the shadow casters' hashed-order index buffers
            u64 DeformBufferBytes = 0; ///< each GPU-deformed entity's frame buffer
            u64 CoatVolumeBytes = 0;   ///< coat-volume textures, every ring slot
            // CPU, OUTSIDE the budget: retained host arrays by allocated
            // CAPACITY (what they hold on to), not by the size in use.
            u64 CpuPoseSegmentBytes = 0;  ///< rest streams' pose segments + entries' bake subsets
            u64 CpuDeformMirrorBytes = 0; ///< each GPU-deformed entity's packed frame buffer, host side
            u64 CpuBakeInputBytes = 0;    ///< a posed bake's captured pose, card fibre scales and their tables
            u64 CpuRootTableBytes = 0;    ///< per-strand tables: root slot -> curve, caster strand orders and poses
            u64 CpuScratchBytes = 0;      ///< the pass's reusable bake, pose and CPU-stream scratch
            /// The caster pose's and the CPU root evaluation's scratch the pass
            /// owns (#1533 review). NOT in CpuBytes(): the memory report gives
            /// it, with every other owner's, in the evaluation-scratch ledger's
            /// row (GroomEvaluationScratch.h), and CpuBytes() is the pass's
            /// CPU row.
            u64 CpuEvaluationScratchBytes = 0;
            u32 RestStreams = 0; ///< distinct rest streams counted
            u32 Entries = 0;     ///< cache entries counted

            [[nodiscard]] u64 GpuBytes() const noexcept
            {
                return StrandVertexBytes + StrandIndexBytes + CasterIndexBytes + DeformBufferBytes + CoatVolumeBytes;
            }
            [[nodiscard]] u64 CpuBytes() const noexcept
            {
                return CpuPoseSegmentBytes + CpuDeformMirrorBytes + CpuBakeInputBytes + CpuRootTableBytes +
                       CpuScratchBytes;
            }
        };
        MemoryBreakdown Memory;
        /// The strand-cache budget in force, and how far over it the cache
        /// stayed after this frame's eviction: non-zero means protected entries
        /// still exceed it (current-frame use or streaming admissions). Every
        /// groom is still drawn. Reported every frame; the log says it on change.
        u64 CacheBudgetBytes = 0;
        u64 CacheOverBudgetBytes = 0;
        u32 CachedGrooms = 0;
        u32 CacheBuilds = 0;
        u32 CacheEvictions = 0;
        /// The strand cache's budget enforced by demotion (#1660): the demotions
        /// in force (a coat is drawn on cards from the frame after its
        /// demotion is decided, so on that frame it still draws strands), the
        /// coats demoted and
        /// released by this frame's decision, the strand-tier coats drawn that
        /// could not be demoted (no card level, or no representation LOD), and
        /// the overage no demotion could cover -- the only case the pass still
        /// logs "over its budget".
        u32 CacheDemotedCoats = 0;
        u32 CacheDemotions = 0;
        u32 CacheDemotionReleases = 0;
        u32 CacheUndemotable = 0;
        u64 CacheUncoveredBytes = 0;
        /// This frame's overage that demoted nobody: covered by tiers still
        /// fading out (CachePendingBytes, the bytes of entries drawn as a
        /// cross-fade's outgoing tier), or not yet held for
        /// GroomCacheDemotions::kSustainFrames.
        u64 CacheTransientBytes = 0;
        u64 CachePendingBytes = 0;
        /// Demotions dropped this frame because the coat still drew strands as
        /// its own tier (its producer did not demote it).
        u32 CacheDemotionsUnobeyed = 0;
        /// Bound coats with nothing in the strand cache that this frame did NOT
        /// build, and so did not draw or cast (#1591). An opened scene's coats
        /// are built a few a frame (GroomRenderPass::kFirstBuildsPerFrame, one
        /// new rest stream a frame), not all in its first frame. Non-zero only
        /// while a scene's coats are still arriving; the log says when a wave
        /// starts and when it has drained.
        u32 GroomsAwaitingBuild = 0;
        /// Of GroomsAwaitingBuild, the coats held back by the budget rather
        /// than by the per-frame allowance: the cache was over its budget while
        /// it still held entries no coat drew last frame, which this frame's
        /// eviction frees. Admitting the new coat first is what left the cache
        /// gigabytes over its budget at load "with every entry in use".
        u32 GroomsAwaitingBudget = 0;

        /// A bound coat's REST stream prepared on a task worker (#1839). A
        /// coat already drawn whose tier, strand budget or coat asks for a
        /// stream that is not built keeps drawing the tier it drew while a
        /// worker walks the new one (its LOD reason reads RestStreamPreparing);
        /// the main thread then only creates the stream's buffers. Built inline
        /// in one frame, a horse coat's stream cost a 283-436 ms frame.
        struct RestPreparationStats
        {
            /// Coats drawn this frame on the tier they drew before, because
            /// the stream their new tier needs is still being prepared.
            u32 CoatsOnPreviousTier = 0;
            /// Preparations queued or running when the frame ended.
            u32 InFlight = 0;
            /// Preparations started, and prepared streams built, this frame.
            u32 Started = 0;
            u32 Published = 0;
            /// Rest streams this frame built whole on the main thread: a coat's
            /// FIRST build, which has no tier to keep drawing and is staged
            /// instead (#1591), or a preparation that failed.
            u32 BuiltInline = 0;
            /// Since the pass began: preparations dropped because no coat wanted
            /// them any more, and preparations that failed (their coat was then
            /// built on the main thread, and the log said so).
            u64 Cancelled = 0;
            u64 Failed = 0;
            /// Prepared vertices sent to the GPU this frame, a staged chunk at a
            /// time across frames (at most kRestUploadBytesPerFrame), and the
            /// main thread's time doing it.
            u64 UploadedBytes = 0;
            u64 UploadMicroseconds = 0;
            /// The last prepared stream: its time on the worker, the frames its
            /// vertices took to upload, and what building the rest of its
            /// buffers then cost the main thread in the frame it was drawn.
            u64 LastPrepareMicroseconds = 0;
            u32 LastUploadFrames = 0;
            u64 LastIntegrateMicroseconds = 0;
            // A coat's rest volume baked on a worker at a tier change (#1895).
            /// Coats this frame drawing the volume their previous tier baked
            /// while the worker bakes theirs.
            u32 CoatsOnPreviousVolume = 0;
            /// Coat volumes queued, running or prepared.
            u32 CoatVolumesInFlight = 0;
            u32 CoatVolumesStarted = 0;   ///< this frame
            u32 CoatVolumesPublished = 0; ///< this frame
            u64 CoatVolumesCancelled = 0;
            u64 CoatVolumesFailed = 0;
            /// The last one installed: its worker time, and its main-thread time.
            u64 LastCoatPrepareMicroseconds = 0;
            u64 LastCoatInstallMicroseconds = 0;
        };
        RestPreparationStats RestPreparation;
        /// Rest streams whose pose segments were built this frame: once per
        /// stream, on the first posed bake that asks (#1533).
        u32 PoseSegmentBuilds = 0;

        // ── Surface binding (#1249) ──────────────────────────────────

        /// Grooms drawn deformed by a body surface this frame.
        u32 GroomsDeformed = 0;
        /// Grooms that asked to be bound and were refused. Non-zero means a coat
        /// is at its bind pose while its body animates, which is exactly the
        /// case that must never be silent.
        u32 GroomsBindingRefused = 0;
        /// Strand roots carried by a valid deformed frame this frame.
        u32 RootsDeformed = 0;
        /// Strand roots held at rest because their deformed triangle collapsed.
        u32 RootsHeldAtRest = 0;
        /// Per-frame refills a deformed groom cost this frame: its frame buffer
        /// on the GPU path (#1427), its whole vertex stream on the CPU path. One
        /// per deformed groom is healthy; more means the geometry is being
        /// reallocated, not refilled.
        u32 DeformedRebuilds = 0;
        /// Deformed grooms the VERTEX SHADER moved this frame (#1427). The rest
        /// of GroomsDeformed took the CPU-deformed reference path — the
        /// RendererSettings::GroomGpuDeformation lever, or a binding the rest
        /// stream could not be built against.
        u32 GroomsGpuDeformed = 0;
        /// Grooms whose strands sampled the OPAQUE cascades at their own
        /// position this frame (#1533): the body they grow on shadows them in
        /// the sun. Zero with a coat receiving the sun's shadow means it fell
        /// back to the light-exit receiver (VSM owns the sun, or the copy could
        /// not be made) and its own body does not shadow it.
        u32 GroomsShadowedByOpaqueCascades = 0;
        /// The same for the local-light atlas: grooms drawn with its opaque
        /// copy bound, so a shadowed spot or point light is stopped by the body.
        u32 GroomsShadowedByOpaqueAtlas = 0;
        /// The strands walked this frame's Forward+ cluster lists for their
        /// point, spot and sphere lights (#1618), rather than the whole
        /// multi-light buffer: Forward+ was live when the coats drew.
        bool ClusteredLightLists = false;
        /// Bound casters whose runs the shadow views decided from THIS frame's
        /// pose (#1533; GroomCasterPose.h), and bound casters cast from their
        /// rest runs because no pose could be measured -- each one a coat whose
        /// share may thin a run its body turned toward the light.
        u32 CastersPosed = 0;
        u32 CastersAtRest = 0;
        /// CPU time this frame spent re-posing those casters' runs (each root
        /// triangle framed, each run's entries turned).
        u64 CasterPoseMicroseconds = 0;
        /// Of those, the grooms whose drawn roots the GPU evaluated (#1533 E1;
        /// compute/GroomRootFrames.comp), and how many roots that was. The rest
        /// packed CPU-evaluated roots.
        u32 GroomsRootsOnGpu = 0;
        u32 RootsEvaluatedOnGpu = 0;
        /// The deformed grooms whose guide stand-ins the GPU expanded this frame
        /// (#1589; compute/GroomExpandGuides.comp), the guide slots that was,
        /// and the simulated points sent for it -- against the slots' points,
        /// which is what a dense upload would have sent.
        u32 GroomsGuidesExpandedOnGpu = 0;
        u32 GuideSlotsExpandedOnGpu = 0;
        u64 GuidePointsSent = 0;
        u64 GuidePointsExpanded = 0;
        /// Bound grooms the GPU path REFUSED this frame because their
        /// deformation buffer could not be created; they were drawn through the
        /// CPU path. Non-zero is a device problem, and a count so it is visible.
        u32 GpuDeformationRefused = 0;
        /// Bytes the deformed grooms sent to the GPU this frame, and the CPU
        /// time spent producing them (#1427). The cost of a bound coat as two
        /// numbers, so "where does the frame go" is answerable from the panel
        /// rather than from a profiler capture. Build time covers packing the
        /// frame buffer on the GPU path and rebuilding the stream on the CPU
        /// path; the drawn-pose evaluation the coat bake needs is counted
        /// separately, in DeformedPoseMicroseconds.
        u64 DeformedUploadBytes = 0;
        u64 DeformedBuildMicroseconds = 0;
        u64 DeformedUploadMicroseconds = 0;
        /// CPU time spent producing the drawn pose the coat self-shadow bake
        /// reads (#1426). On the GPU path it is an evaluation of every drawn
        /// segment, paid only by a coat that asked for a self-shadow.
        u64 DeformedPoseMicroseconds = 0;
        /// Grooms whose previous-frame strand positions were NOT usable, so the
        /// frame emitted zero motion for them rather than a velocity across a
        /// discontinuity.
        u32 GroomsHistoryRejected = 0;

        // == Guide simulation (#1250) ==
        //
        // Criterion 1 is stated as a TOLERANCE, so the evidence for it is a
        // NUMBER and it has to be readable from the panel -- a coat that is
        // slightly rubbery looks exactly like a coat that is not.

        /// Grooms whose guides were simulated this frame.
        u32 GroomsSimulated = 0;
        /// Guides and guide particles actually solved. The cost of the feature,
        /// and the number a per-role budget is tuned against.
        u32 GuidesSimulated = 0;
        u32 GuidePointsSimulated = 0;
        /// Rendered strands that took their motion from a guide, and the ones
        /// that could not. A non-zero Unguided count is a fact about the
        /// AUTHORING -- a group groomed with no guide -- not about the frame.
        u32 StrandsSimulated = 0;
        u32 StrandsUnguided = 0;
        /// Particle-collider overlaps resolved on the last substep.
        u32 SimulationContacts = 0;
        /// Guides solved against their bind-pose shape because their root had no
        /// deformed frame. Non-zero is a fact about the BODY under this animation,
        /// and it looks identical to a guide that is simply not moving.
        u32 GuidesWithHeldRoots = 0;
        /// Guides whose group's stiffness scale lifted them past the step's
        /// stability ceiling, so they were solved softer than authored (#1533).
        /// A fact about the authoring against the simulation rate.
        u32 GuidesStiffnessCapped = 0;
        /// Fixed steps taken, summed over every simulated groom, and whether any
        /// of them dropped arrears. A coat permanently in arrears looks fine in
        /// a still frame and lags the body by a constant offset in motion, which
        /// reads as a binding error -- so the flag is how anyone finds it.
        u32 SimulationSteps = 0;
        bool SimulationStepsClamped = false;
        /// CPU microseconds the solver took this frame, summed over grooms.
        u64 SimulationMicroseconds = 0;
        /// CPU microseconds the Scene spent choosing the drawn curves and
        /// evaluating their roots on the skinned surface, summed over grooms.
        u64 CurveSelectMicroseconds = 0;
        u64 RootEvaluateMicroseconds = 0;
        /// Grooms whose particles were RE-SEEDED this frame: a teleport, a
        /// budget change, the reset control, the first frame. Such a frame emits
        /// zero motion by design, so a count that never falls to zero is a coat
        /// that is being reset every frame and can therefore never move.
        u32 SimulationReseeds = 0;
        /// THE criterion-1 number: the worst |segment| / restLength over every
        /// simulated segment of every groom, and the tightest tolerance any of
        /// them declared. In contract while |ratio - 1| <= the tolerance.
        f32 WorstStretchRatio = 1.0f;
        f32 DeclaredStretchTolerance = 1.0f;
        /// Worst distance from a particle to its groomed rest position, world
        /// units. The rest-shape half: a coat that preserves length perfectly
        /// while hanging straight down has a stretch ratio of exactly 1.
        f32 WorstRestDeviation = 0.0f;

        // ── Fibre scattering (#1247) ─────────────────────────────────

        /// Grooms drawn with a fibre material this frame. The rest render
        /// #1246's neutral ramp, which is a legitimate state and not a
        /// failure — so this counter exists to tell the two apart from the
        /// panel rather than by looking at the picture.
        u32 GroomsLit = 0;
        /// The largest h-quadrature order any lit groom asked for. The pass's
        /// per-fragment cost is linear in it, so it is the one number that
        /// explains a strand pass that suddenly got expensive.
        u32 FibreSamplesPerFragment = 0;

        // ── Coat self-shadowing (#1248) ─────────────────────────────

        /// What each coat asked for, what it got, and why it is not what was
        /// asked. Acceptance criterion 3 wants the representation's resolution
        /// and update policy INSPECTABLE; these are counters rather than a log
        /// line so the panel can show them without the renderer having to have
        /// said anything.
        GroomCoatShadowStats CoatShadow;

        GroomCompositionStats Composition;

        // ── Representation LOD (#1252) ───────────────────────────────
        //
        // Which tier every groom is on, why it is not the tier its apparent
        // size selected, and what each tier cost in strands and GPU bytes.
        // Criterion 4 asks for cost and memory reported BY REPRESENTATION;
        // this is the frame-wide half of that, and the per-entity half is the
        // inspector's readout on GroomLodComponent.
        GroomLodStats Lod;

        // ── Scene shadows (#1323) ───────────────────────────────────
        //
        // The CASTING half, written by ShadowRenderPass earlier in the same
        // frame through MutableSceneShadowStats. Reset by BeginFrame, never by
        // Execute, or the shadow pass's tallies would be wiped by the pass that
        // reports them.
        GroomShadowCasterStats SceneShadow;

        void Reset() noexcept
        {
            *this = GroomRenderStats{};
        }
    };

    // Whether a frame builds a bound coat that has nothing in the strand cache
    // yet (#1591). Pure, so its rules are pinned on the CPU;
    // GroomRenderPass::AdmitFirstBuild gathers the inputs and remembers the
    // answer per coat for the frame.
    enum class GroomFirstBuildVerdict : u8
    {
        Admitted,  ///< built this frame
        Allowance, ///< this frame's first builds, or its one new rest stream, are spent
        Budget     ///< the cache is over budget and this frame's eviction can still free room
    };

    struct GroomFirstBuildInputs
    {
        bool Cached = false;          ///< the coat already has an entry: it is not arriving
        bool NeedsRestStream = false; ///< its shared rest stream does not exist yet
        u32 FirstBuildsThisFrame = 0;
        u32 RestStreamBuildsThisFrame = 0;
        u32 MaxFirstBuilds = 0;
        u32 MaxRestStreamBuilds = 0;
        u64 CacheBytes = 0;
        u64 CacheBudgetBytes = 0;
        u64 EvictableBytes = 0; ///< what this frame's eviction can still free
    };

    [[nodiscard]] constexpr GroomFirstBuildVerdict DecideGroomFirstBuild(const GroomFirstBuildInputs& in) noexcept
    {
        // A coat already on screen is never held back -- a tier change or a
        // rebuild would make it vanish for a frame.
        if (in.Cached)
        {
            return GroomFirstBuildVerdict::Admitted;
        }
        if (in.FirstBuildsThisFrame >= in.MaxFirstBuilds ||
            (in.NeedsRestStream && in.RestStreamBuildsThisFrame >= in.MaxRestStreamBuilds))
        {
            return GroomFirstBuildVerdict::Allowance;
        }
        // ADMISSION SAYS NO, not eviction, while saying no can help: over
        // budget with room this frame's eviction frees. With none, the scene
        // needs more than the budget; the coat is built and the budget
        // warning says the budget does not hold.
        if (in.CacheBytes > in.CacheBudgetBytes && in.EvictableBytes > 0u)
        {
            return GroomFirstBuildVerdict::Budget;
        }
        return GroomFirstBuildVerdict::Admitted;
    }

    class GroomRenderPass : public RenderGraphNode
    {
      public:
        GroomRenderPass();
        ~GroomRenderPass() override;

        void Init(const FramebufferSpecification& spec) override;
        void Setup(RGBuilder& builder, FrameBlackboard& blackboard) override;

        // Setup() declares nothing without a strand request (#1246).
        void AppendDeclarationInputs(RGDeclarationKey& key) const override
        {
            key.Add(!m_Requests.empty());
            key.Add(!m_StreamingDetails.empty());
            key.Add(UsesSoftIntersections());
        }
        void Execute(RGCommandContext& context) override;

        [[nodiscard]] Ref<Framebuffer> GetTarget() const override;
        void ReleaseStaleFramebuffers(const std::function<bool(const Framebuffer*)>& isStale) override
        {
            RenderGraphNode::ReleaseStaleFramebuffers(isStale);
            ReleaseIfStale(m_SceneFramebuffer, isStale);
        }
        void SetupFramebuffer(u32 width, u32 height) override;
        void ResizeFramebuffer(u32 width, u32 height) override;
        void OnReset() override;

        /// Set once per frame by RenderPipeline, before Setup. READ IN PLACE,
        /// not copied (#1533 E1): the caller's storage must outlive this frame's
        /// Execute, which drops the view at its end. Renderer3D's published list
        /// does (it is recycled at the next BeginScene), and so do a test's
        /// locals. The copy it replaces deep-copied every request each frame,
        /// root transforms and all -- 26 MB a frame for the dog's 410k curves,
        /// undoing the pool Renderer3D keeps so the producer need not allocate.
        void SetRequests(std::span<const GroomStrandRequest> requests) noexcept
        {
            m_Requests = requests;
        }
        void SetRequests(const TArray64<GroomStrandRequest>& requests) noexcept
        {
            m_Requests = std::span<const GroomStrandRequest>(requests.GetData(), static_cast<sizet>(requests.Num()));
        }
        void SetFrameState(const GroomFrameState& state) noexcept
        {
            m_FrameState = state;
        }

        [[nodiscard]] const GroomRenderStats& GetStats() const noexcept
        {
            return m_Stats;
        }

        /// Starts a frame of this pass's cache (#1323): advances the cache tick
        /// and resets the stats, BEFORE any consumer acquires geometry.
        /// RenderPipeline calls it right after SetRequests. A render with NO
        /// requests starts no frame (the node is culled and nothing acquires, so
        /// the stats keep describing the last render that drew grooms, as they
        /// did before). AcquireShadowCaster and Execute start one themselves
        /// (StartFrame) when nobody has, so a test driving the pass directly
        /// still gets one tick per frame.
        ///
        /// WHY IT EXISTS. The cache has two consumers in one frame now — the
        /// groom caster family in ShadowRenderPass, which runs first, and this
        /// pass's own draw. A tick advanced inside Execute would give the shadow
        /// pass LAST frame's tick: a bound coat's deformation would be skipped
        /// as "already uploaded this frame" and its shadow cast from the
        /// previous pose, and the shadow pass's counters would be wiped by the
        /// Reset at the top of Execute.
        void BeginFrame();

        /// What the groom caster family draws for one request (#1323). All of it
        /// is owned by this pass and stays valid until this pass's next frame:
        /// eviction happens only at the end of Execute, after both consumers.
        struct ShadowCasterGeometry
        {
            RHI::ResourceHandle Vao{};
            u32 IndexCount = 0;
            /// The caster order's runs (GroomCasterOrder::Runs, #1533): `Vao`
            /// then draws the strands run by run, each run in a hashed order, and
            /// a view casts a prefix of each (DecideGroomCasterRun). EMPTY when
            /// the stream has no caster order -- `Vao` is then the stream's own
            /// and is cast whole.
            std::span<const GroomCasterRun> CasterRuns{};
            /// The coat's box in GROOM OBJECT SPACE in THIS pose — the posed
            /// roots padded by the longest strand's reach for a GPU-deformed
            /// coat, whose stream bounds are bind-local and mean nothing here.
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            bool BoundsValid = false;
            /// The GPU deformation (#1427) the strand draw uses: this entity's
            /// frame buffer, or the zeroed placeholder at mode 0 (a final stream).
            StorageBuffer* DeformBuffer = nullptr;
            glm::ivec4 DeformModes{ 0 };
            glm::ivec4 DeformBases{ 0 };
        };

        /// The geometry `request` casts with, found, refilled or built exactly as
        /// Execute would find it, and at most once per frame for a GPU-deformed
        /// coat. RENDER THREAD ONLY and outside any parallel-recording region:
        /// it can create buffers (ADR 0011 amendment (92) rule 7). False when the
        /// request produced no geometry.
        [[nodiscard]] bool AcquireShadowCaster(const GroomStrandRequest& request, ShadowCasterGeometry& out);

        /// The caster family's tallies, for ShadowRenderPass to write while it
        /// draws. Valid between BeginFrame and the end of Execute.
        [[nodiscard]] GroomShadowCasterStats& MutableSceneShadowStats() noexcept
        {
            return m_Stats.SceneShadow;
        }

        /// Read-only memory-report rows (#1342): shared rest streams once each, per-entity
        /// deformation state, coat-volume rings and the CPU pose/shadow storage. Defined in
        /// GroomRenderPassMemory.cpp.
        void AppendMemoryCapacityRows(TArray<MemoryCapacityRow>& rows) const;

        /// Advances once per frame that drew grooms. A frame with no groom
        /// request starts no frame and leaves the stats describing the last one
        /// that did, so a reader that needs THIS frame's counts (a scene-load
        /// wait reading GroomsAwaitingBuild) checks that the tick moved (#1591).
        [[nodiscard]] u64 GetFrameTick() const noexcept
        {
            return m_CacheTick;
        }

        /// Upper bound on the strand-buffer cache, in bytes. Exceeding it
        /// evicts least-recently-used entries at the END of a frame, never
        /// during one — an entry evicted while its draw was pending would
        /// leave the frame drawing from a freed buffer.
        void SetCacheBudgetBytes(u64 bytes) noexcept
        {
            m_CacheBudgetBytes = bytes;
        }
        [[nodiscard]] u64 GetCacheBudgetBytes() const noexcept
        {
            return m_CacheBudgetBytes;
        }

        // Producer-side once-per-frame boundary, before request publication.
        // The shared budget has already begun this frame. Binding must be
        // resolved before ResolveStreamingRequest; pose/root selection follows it.
        void BeginStreamingFrame(u64 frame, bool enabled, u32 fallbackStrands = 256);
        void ResolveStreamingRequest(GroomStrandRequest& request);
        [[nodiscard]] const FGroomStreamingStats& GetStreamingStats() const noexcept
        {
            return m_StreamingStats;
        }
        void SetStreamingStartGate(std::optional<Tasks::FTaskEvent> gate)
        {
            m_StreamingLoads.SetStartGate(std::move(gate));
        }
        /// TEST ONLY: called on the worker once a rest-stream preparation is
        /// running (past the queue's Queued -> Running check), before it reads
        /// anything. A test blocks in it to hold a preparation mid-run -- a
        /// start gate holds it queued instead, and a queued cancellation never
        /// runs at all. Taken by each preparation as it is requested.
        void SetRestPreparationRunningHook(std::function<void()> hook)
        {
            m_RestPreparationRunningHook = std::move(hook);
        }
        // The pass outlives a scene. A detail load cancelled while its worker runs
        // keeps its shared staging until the worker returns, and a load that
        // completed without being integrated keeps it until the next frame's
        // FinishStreamingFrame drops the entry no scene wants. The editor and
        // runtime always run that frame, so they need no call here. A host that
        // stops ticking between scenes, as RendererAttachedTest does between
        // tests, calls this so that no detail load's staging outlives the scene.
        // It cancels every detail load, queued ones even behind a closed start
        // gate, and blocks until running preparations return.
        void ReleaseStreamingStaging();

        /// Whether a coat already drawn prepares its next tier's rest stream on
        /// a task worker and keeps its tier meanwhile (#1839), the default, or
        /// builds it inline in the frame it changes tier. The inline build is
        /// for hosts that need a tier change on a fixed frame: an evidence
        /// test comparing repeat captures of a walking coat cannot depend on
        /// how busy the workers were.
        void SetRestPreparationOnWorker(bool enabled) noexcept
        {
            m_RestPreparationOnWorker = enabled;
        }
        [[nodiscard]] bool IsRestPreparationOnWorker() const noexcept
        {
            return m_RestPreparationOnWorker;
        }

        /// Everything the pass built from the scene's coats goes with the scene
        /// (#2108): the strand cache, the shared rest streams and coat bakes,
        /// the rest walks and body bakes, the streaming details and their
        /// admissions, the preparations, the per-entity demotions (#1660) and
        /// tiers (#1839), and the scratch the largest coat grew. Per-entity
        /// entries are keyed by entity id, which the next scene reuses, and the
        /// idle releases wait for groom frames that may never come. The
        /// configuration, shaders and placeholders stay.
        void DropWorldCache() override;
        /// Whether any of what DropWorldCache drops is held, scratch included.
        [[nodiscard]] bool HoldsWorldCache() const override;
        /// The capacity the pass's own CPU scratch retains, in bytes.
        [[nodiscard]] u64 RetainedScratchBytes() const noexcept;

        /// Whether the coat `entityID` is to be drawn on cards because the
        /// strand cache is over its budget (#1660). Asked by the producer when
        /// it picks the coat's tier; GroomCacheDemotions says how it is decided.
        [[nodiscard]] bool IsDemotedByCacheBudget(i32 entityID) const noexcept
        {
            return m_CacheDemotions.IsDemoted(entityID);
        }

        /// When a DEFORMED coat's volume is rebuilt (#1426). Engine-wide rather
        /// than per groom: it trades CPU time against shadow lag, which is a
        /// budget decision like the cache's, not an authored look. Sanitised on
        /// the way in — see GroomCoatShadow::SanitizeCoatRebakePolicy.
        void SetCoatRebakePolicy(const GroomCoatShadow::CoatRebakePolicy& policy) noexcept
        {
            m_CoatRebakePolicy = GroomCoatShadow::SanitizeCoatRebakePolicy(policy);
        }
        [[nodiscard]] const GroomCoatShadow::CoatRebakePolicy& GetCoatRebakePolicy() const noexcept
        {
            return m_CoatRebakePolicy;
        }

        /// Whether a bound coat is deformed by the vertex shader (true, #1427)
        /// or rebuilt and re-uploaded on the CPU every frame (false — the path
        /// that existed before, kept as the reference the GPU path is compared
        /// against). RendererSettings::GroomGpuDeformation, handed over per
        /// frame like the rebake policy.
        void SetGpuDeformationEnabled(bool enabled) noexcept
        {
            m_GpuDeformation = enabled;
        }
        [[nodiscard]] bool IsGpuDeformationEnabled() const noexcept
        {
            return m_GpuDeformation;
        }

        /// The decision this pass WOULD make for `requested`, given the frame
        /// state it currently holds. Exposed so the editor's inspector and a
        /// test can ask without rendering — the reason a groom is not getting
        /// what it asked for should be answerable from the panel that sets it.
        [[nodiscard]] GroomCompositionDecision DecideComposition(GroomCompositionMode requested) const noexcept;

        /// Strand-geometry cache key: the asset handle AND the build settings.
        /// Keying on the handle alone made two entities sharing one groom at
        /// different budgets evict each other every frame, rebuilding the CPU
        /// mesh and both GPU buffers — the cost the cache exists to remove.
        ///
        /// Public because it is a pure function and the cache's correctness
        /// rests on it: it is hashed FIELD BY FIELD rather than over the object
        /// representation, because GroomStrandBuildSettings carries
        /// uninitialised padding, and that distinction is only defensible if
        /// something tests it.
        [[nodiscard]] static u64 CacheKey(const GroomStrandRequest& request) noexcept;

        /// The cache key a request gets on the path `gpuDeformation` selects.
        /// A deformed groom's key also carries its BINDING and the path: the
        /// GPU path's rest stream is written in the binding's bind frames, so a
        /// swapped binding is different geometry, and the two paths encode the
        /// same sixteen floats differently, so flipping the lever must never
        /// serve one path the other's stream.
        [[nodiscard]] static u64 CacheKey(const GroomStrandRequest& request, bool gpuDeformation) noexcept;

        /// Whether this request's geometry is per-ENTITY rather than per-asset.
        ///
        /// A bound groom's vertices depend on a body's pose, so two entities
        /// sharing one groom asset cannot share one buffer — the same reason
        /// RayTracing::DeformedSurfaceCache keys its surfaces per entity. Named
        /// and public because the cache key and the rebuild path must agree
        /// about it, and a disagreement would hand one character's coat to
        /// another.
        [[nodiscard]] static bool IsDeformed(const GroomStrandRequest& request) noexcept;

      private:
        /// One stream's strands in the shadow caster's order (#1533 E1): the
        /// stream's OWN vertex buffer under a second index buffer, so a shadow
        /// view casting a subset draws fewer indices and touches no extra vertex
        /// memory. Built with the stream, never refilled: a deformed coat moves
        /// its vertices and never its topology.
        struct GroomCasterStream
        {
            Ref<VertexArray> Array;
            Ref<IndexBuffer> Indices;
            /// One run per group (GroomCasterOrder::Runs), covering the index
            /// buffer end to end.
            std::vector<GroomCasterRun> Runs;
            /// What a bound coat's runs are re-posed from each frame, exactly:
            /// each run's strands by root triangle (GroomCasterPose.h). Empty
            /// for a stream built without strand summaries or a binding.
            GroomCasterPose Pose;
            /// The whole stream's length-weighted mean radius, for the log.
            f32 MeanRadius = 0.0f;
            /// The longest strand's length along it: no point of the strand
            /// sits farther from its root, wet or dry (#1615).
            f32 MaxStrandLength = 0.0f;
            /// GPU bytes of the index buffer, counted with the stream's.
            u64 Bytes = 0;
        };

        /// The caster order of a stream just built, one run per group of
        /// `strands` (the builder's caster summaries), or an empty one when the
        /// stream gave none (the caster then casts the stream whole).
        /// `strandCurves` and `binding`, for a bound coat, are what its runs'
        /// pose is built from (each strand's base curve, the binding drawn with);
        /// `restStream` says the vertices are in each root's bind frame.
        /// `measures`, for a rest stream built streamed (#1608), is read in
        /// place of `vertices`, which the CPU no longer holds.
        [[nodiscard]] static GroomCasterStream BuildCasterStream(const Ref<VertexBuffer>& vertexBuffer,
                                                                 std::span<const GroomStrandVertex> vertices,
                                                                 std::span<const u32> indices,
                                                                 std::span<const u32> strandFirstIndex,
                                                                 std::span<const GroomCasterStrand> strands,
                                                                 std::span<const u32> strandCurves,
                                                                 const GroomBindingAsset* binding, bool restStream,
                                                                 const GroomGuideInfluenceTable* influence,
                                                                 const GroomRestStreamMeasures* measures = nullptr);
        /// The GPU half of a caster whose order and pose were prepared on the
        /// CPU (PrepareGroomCaster, possibly on a worker, #1839): its index
        /// buffer and vertex array over `vertexBuffer`. Empty when `prepared`
        /// is not usable.
        [[nodiscard]] static GroomCasterStream CreateCasterStream(const Ref<VertexBuffer>& vertexBuffer,
                                                                  GroomPreparedCaster&& prepared);

        /// A bound coat's REST stream (#1427), shared by every entity that wears
        /// the same groom at the same budget, coat and binding. Unlike the frame
        /// buffer, nothing in it depends on the entity's pose, so a herd of
        /// animals sharing one cooked coat holds one copy instead of one each.
        /// Held by Ref from the per-entity entries and by the pass's map, and
        /// dropped once only the map holds it.
        struct GroomRestStream : public RefCounted
        {
            u64 StreamingKey = 0;
            Ref<VertexArray> Array;
            Ref<VertexBuffer> Vertices;
            Ref<IndexBuffer> Indices;
            GroomStrandBuildSettings Settings;
            GroomStrandMeshStats Stats;
            /// The shadow caster's order over the same vertices (#1533 E1).
            GroomCasterStream Caster;
            /// GPU bytes of the three buffers, counted once against the cache.
            u64 Bytes = 0;
            /// The binding the bind frames came from, held so a binding RELOADED
            /// under the same handle (a re-bind writes the same file) is a
            /// different object and rebuilds the stream. The key has the handle;
            /// this has the identity. The CPU path never needed either, because
            /// it read the live binding every frame.
            Ref<GroomBindingAsset> Binding;
            /// Root slot -> base curve, the order every frame buffer over this
            /// stream is packed in.
            std::vector<u32> RootCurves;
            /// The centrelines a POSED coat bake evaluates (#1426), built on the
            /// first AcquireDrawnPose of any entity sharing the stream, straight
            /// from the walk (BuildGroomRestPoseSegments), and kept: a coat baked
            /// at rest never reads them and never pays for them (#1533).
            std::vector<GroomRestPoseSegment> PoseSegments;
            bool PoseSegmentsBuilt = false;
            /// The farthest any drawn point sits from its own root, and the widest
            /// cooked radius, in bind-local units (#1323). The stream's points
            /// ARE root-relative, so both are properties of the stream alone, and
            /// they are what bounds a posed coat from its posed roots: nothing the
            /// vertex shader does moves a point further from its root than the
            /// strand is long, save the guide displacements, which the caller
            /// pads for separately.
            f32 MaxReach = 0.0f;
            f32 MaxRadius = 0.0f;
            /// The cache tick these bytes were last reported at (#1252), so a
            /// shared stream counts once per frame however many draw it.
            u64 BytesCountedTick = 0;
        };

        /// EVERYTHING A REST BAKE READS (#1594), so two coats with equal keys bake
        /// the same volume: the asset and its build (CacheKey's fields), the
        /// width scale, the resolution and the body's surface by content. The
        /// body's placement is matched beside the key, within
        /// GroomCoatShadow::kBodyPlacementToleranceVoxels, as the body bakes are
        /// (#1646): every fox's body-to-coat matrix is one matrix evaluated
        /// through its own world transform. Field by field, never hashed alone,
        /// so a collision cannot hand one coat another's volume.
        struct SharedCoatVolumeKey
        {
            u64 Handle = 0;
            const GroomAsset* Groom = nullptr;
            /// The asset's curves and points, as RestWalk keys them: an asset
            /// filled in place under the same address is another bake.
            u32 CurveCount = 0;
            u32 PointCount = 0;
            u32 MaxStrands = 0;
            u32 MaxSegments = 0;
            u32 MaxWidthCompensationBits = 0;
            u32 WidthScaleBits = 0;
            u64 CoatDigest = 0;
            u64 StreamingKey = 0;
            u64 Binding = 0;
            u32 Representation = 0;
            u32 Resolution = 0;
            /// The segments-per-voxel floor the rest bake's subset was taken at.
            u32 PerVoxelBits = 0;
            u64 BodySurfaceHash = 0;
            u32 BodyVertexCount = 0;
            u32 BodyIndexCount = 0;
            bool GuidesOnly = false;
            bool HasBody = false;

            [[nodiscard]] auto operator==(const SharedCoatVolumeKey&) const -> bool = default;
        };

        /// ONE REST BAKE SHARED BY EVERY COAT THAT WOULD BAKE IT (#1594): the
        /// herd case, the move #1646 made for body bakes. Written once and never
        /// rewritten in place, since other coats may be reading it; held by the
        /// entries that draw it and by the pass's list, and given back when no
        /// entry holds it. Its bytes are in m_CacheBytes once, here.
        struct SharedCoatVolume : public RefCounted
        {
            SharedCoatVolumeKey Key;
            /// The asset the key names by address, held so the address cannot
            /// be reused by another asset while this bake can still match it.
            Ref<GroomAsset> Asset;
            glm::mat4 SurfaceToGroom{ 1.0f };
            glm::vec3 SurfaceLo{ 0.0f };
            glm::vec3 SurfaceHi{ 0.0f };
            Ref<Texture3D> Volume;
            Ref<Texture3D> Body;
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            f32 VoxelSize = 0.0f;
            u32 BodyVoxels = 0;
            u64 Bytes = 0;
            u64 BuiltTick = 0;
            /// The cache tick a draw last used it, the tick its bytes were last
            /// counted in the stats, and the frame a draw last bound it.
            u64 UsedTick = 0;
            u64 BytesCountedTick = 0;
            u32 LastBoundFrame = 0;
            bool Bound = false;
        };

        // One groom's GPU geometry, keyed by asset handle.
        /// Coat volumes kept per coat (#1445): enough that a coat rebaking every
        /// frame always finds a slot no recording still to be submitted reads.
        static constexpr u32 kCoatVolumeRing = 3;

        struct CacheEntry
        {
            u64 StreamingKey = 0;
            u64 StreamingEntityKey = 0;
            bool StreamingFloor = false;
            Ref<VertexArray> Array;
            Ref<VertexBuffer> Vertices;
            Ref<IndexBuffer> Indices;
            GroomStrandBuildSettings Settings;
            GroomStrandMeshStats Stats;
            std::optional<GroomIntersectionDimensions> IntersectionDimensions;
            /// The shadow caster's order (#1533 E1) of an entry that owns its
            /// stream. A GPU-deformed entry casts its rest stream's instead.
            GroomCasterStream Caster;
            u64 Bytes = 0;
            u64 LastUsedFrame = 0;
            /// The bound coat an entry belongs to, ArrivalKey(request), or 0
            /// (#1591): a bound coat with no entry is arriving, and arrivals
            /// are staged.
            u64 ArrivalKey = 0;

            /// True when the buffers were created for repeated refills, which is
            /// what a bound groom needs: its vertices change every frame with
            /// the body's pose. A static entry's buffers are immutable and must
            /// never be handed to the refill path.
            bool Dynamic = false;

            // ── Coat self-shadowing (#1248) ─────────────────────────

            // The bake lives in the GEOMETRY cache, keyed the same way, because
            // it is a function of the same two things the geometry is: the
            // groom asset and the build settings. Keeping it anywhere else
            // would need a second eviction policy that could disagree with this
            // one about when a coat is still in use.

            /// The packed RGBA16F volume: xyz = the voxel's mean fibre
            /// direction times its coherence, w = fibre areal density. Null
            /// until the first successful bake. Always CoatRing[CoatSlot]'s
            /// texture.
            Ref<Texture3D> CoatVolume;
            /// The body the resident rest bake marked (#1533), RGBA8 on the same
            /// grid, or null: GroomCoatShadow::DensityVolume::Body, uploaded.
            /// Made new at every bake that marks a body, never rewritten in
            /// place, and counted in CoatBytes.
            Ref<Texture3D> CoatBody;
            /// The volume's object-space box, needed to map a shading point
            /// into it.
            glm::vec3 CoatBoundsMin{ 0.0f };
            glm::vec3 CoatBoundsMax{ 0.0f };
            /// Voxels on the longest axis of the bake actually resident.
            u32 CoatResolution = 0;
            /// The bake's REAL voxel size, carried rather than re-derived. Only
            /// the longest axis gets `CoatResolution` voxels, so
            /// extent/resolution is that axis's voxel size and nobody else's.
            f32 CoatVoxelSize = 0.0f;
            /// The width scale the bake was made at. It multiplies the cooked
            /// diameters and therefore the density stored, so it invalidates.
            f32 CoatWidthScale = 0.0f;
            /// The segments-per-voxel floor a REST bake took its subset at
            /// (CoatRebakePolicy::BakeSegmentsPerOccupiedVoxel): a pose bake's
            /// stride follows the policy every frame, a rest bake's only when it
            /// is made, so changing the policy invalidates it.
            u32 CoatBakedPerVoxelBits = 0;
            /// The coat authoring (GroomCoatDigest) an un-posed bake was made
            /// with (#1533): a rest or static volume is built from the drawn walk,
            /// which the coat shapes, so re-authoring the coat rebuilds it.
            u64 CoatBakedCoatDigest = 0;
            /// Voxels of BODY the resident bake holds (#1533,
            /// GroomCoatShadow::MarkBodyInDensityVolume): zero for a pose bake,
            /// a coat with no bound surface, or a surface with no closed part.
            /// Non-zero is what lets the shader count the body.
            u32 CoatBodyVoxels = 0;
            /// Whether the resident rest bake had the bound surface to mark, so
            /// a bake made before the body arrived is made again once it has.
            bool CoatBakedWithSurface = false;
            /// GPU bytes the volume occupies.
            u64 CoatBytes = 0;
            /// The LOD step the resident bake was made at, the step the policy
            /// is currently ASKING for, and how many consecutive frames it has
            /// asked for it. The three together are the hysteresis state: a
            /// coat straddling a LOD boundary must not rebuild every frame,
            /// which is the flicker criterion's failure mode showing up as a
            /// counter before it shows up as a picture.
            u32 CoatLodStep = 0;
            u32 CoatRequestedLodStep = 0;
            u32 CoatLodStableFrames = 0;
            /// The cache tick the volume was last rebuilt at, so staleness is a
            /// number rather than an impression.
            u64 CoatBuiltTick = 0;

            /// The cache tick this entry's GEOMETRY bytes were last counted
            /// against a representation (#1252).
            ///
            /// Two unbound entities sharing one groom asset at one budget share
            /// ONE entry, so adding its bytes per DRAW reports the same
            /// allocation twice — and GroomLodStats::BytesByRepresentation is
            /// displayed as RESIDENT bytes, so it would overstate memory and
            /// could exceed CachedBytes, which is the one number it should
            /// never exceed. The strand COUNT stays per draw, because two
            /// entities really do draw those strands twice.
            u64 BytesCountedTick = 0;
            /// The mode the resident bake serves. A volume baked for one mode
            /// serves both volume modes — the isotropic arm simply does not
            /// read the direction channel — so this exists to detect a switch
            /// TO or FROM a per-light representation, not between the two
            /// volume modes.
            GroomCoatShadowTechnique CoatMode = GroomCoatShadowTechnique::None;

            // ── A deformed coat (#1426) ─────────────────────────────

            /// The drawn pose the resident volume was baked from: one centreline
            /// midpoint per segment (GroomCoatShadow::CaptureCoatPose). Empty
            /// for a bake of the asset's rest curves; WHICH kind of bake is
            /// resident is CoatBakedFromPose's job, not this vector's emptiness.
            std::vector<glm::vec3> CoatBakedPose;
            /// The resident volume was baked from a DRAWN pose (true) or from
            /// the asset's rest curves (false). Stated, not inferred from
            /// CoatBakedPose being empty; cleared with the volume.
            bool CoatBakedFromPose = false;
            /// How far the drawn coat is from CoatBakedPose THIS frame, in
            /// voxels, after any rebake. Zero for an undeformed coat.
            f32 CoatDriftVoxels = 0.0f;
            /// What this coat's last POSE bake cost on the CPU, in
            /// microseconds; zero before its first. The price its next drift
            /// rebake is asked at against the frame's bake budget (#1818).
            u64 CoatLastPoseBakeMicroseconds = 0;
            /// The pose stride that bake ran at, so its cost is scaled to the
            /// stride the next bake takes when the next one asks (#1818).
            u32 CoatLastPoseBakeStride = 1;
            /// When a waiting drift rebake settles (#1818).
            GroomCoatShadow::CoatSettleTracker CoatSettle;

            /// A CARD-tier entry's fibre scale per drawn segment (#1428), from
            /// GroomCardFibreScales: per coat group, the base groom's fibre
            /// area over the card level's. A card carries the width its members
            /// COVER on screen, a different fraction of their fibre in every
            /// group, and the self-shadow volume stores fibre, not coverage.
            /// Applied where the pose is formed, before the bake subset.
            /// Empty on the strand tier.
            std::vector<f32> CoatFibreScales;
            /// The level CoatFibreScales was measured from.
            const GroomLodLevel* CoatFibreScalesSource = nullptr;
            /// A scale list that did not match the pose's length was reported.
            bool CoatFibreMismatchReported = false;

            // ── The bake subset (#1445) ─────────────────────────────

            /// Segments in the FULL drawn pose, the voxels the last FULL bake
            /// occupied, and the resolution it ran at: what
            /// GroomCoatShadow::CoatBakeSubsetStride turns into CoatBakeStride,
            /// the stride the NEXT pose is taken at. A resolution change
            /// re-measures the occupancy with one full bake, so a coat first
            /// baked coarse at range is not held at a coarse bake's stride up
            /// close.
            u64 CoatFullPoseSegments = 0;
            u32 CoatFullOccupiedVoxels = 0;
            u32 CoatOccupancyResolution = 0;
            u32 CoatBakeStride = 1;
            /// The stride THIS frame's pose was taken at. 1 means the bake that
            /// follows is a full one, and it is the one that measures.
            u32 CoatPoseStride = 1;
            /// The stride the RESIDENT volume was baked at. A different stride
            /// is a different segment set, so it is a rebuild, never drift.
            u32 CoatBakedStride = 1;
            /// The FULL pose's segment count the pose bake was taken from: a
            /// subset is only comparable with another subset of the same full
            /// pose (MaxCoatPoseDriftAcrossStrides), so a topology change is a
            /// rebuild, never a drift measured across it.
            sizet CoatBakedFullSegments = 0;
            /// The GPU path's subset of the rest stream's pose segments at
            /// CoatPoseSubsetStride, radii already scaled. Rebuilt when the
            /// stride or the stream changes; empty at a stride of 1.
            std::vector<GroomRestPoseSegment> CoatPoseSubset;
            u32 CoatPoseSubsetStride = 0;
            const GroomRestStream* CoatPoseSubsetSource = nullptr;

            // ── The volume ring (#1445) ─────────────────────────────
            //
            // A walking coat rebakes every frame. It used to create a new
            // texture each time and drop the old one into the deferred-deletion
            // queue, which on eight coats was 32 MB of new textures a frame plus
            // every in-flight frame's worth waiting to be freed, none of it in
            // m_CacheBytes. Now it rewrites a ring slot in place -- one that no
            // recording still to be submitted can read (see BakeCoatVolume) --
            // and every slot is counted in CoatBytes.
            struct CoatVolumeSlot
            {
                Ref<Texture3D> Texture;
                /// The FRAME a draw last bound it in (GroomFrameState::
                /// FrameIndex, shared by every camera's Execute in one frame);
                /// meaningless until Bound.
                u32 LastBoundFrame = 0;
                bool Bound = false;
            };
            std::array<CoatVolumeSlot, kCoatVolumeRing> CoatRing;
            u32 CoatSlot = 0;
            /// The shared rest bake this coat draws (#1594), or null. While set,
            /// CoatVolume and CoatBody are its textures, the ring is empty and
            /// CoatBytes is zero: the bytes are the shared bake's, counted once.
            Ref<SharedCoatVolume> CoatShared;
            /// CoatShared is the coat's PREVIOUS tier's rest bake, drawn while
            /// a worker bakes this tier's (#1895): drawable, never this tier's
            /// own, so the entry still needs a bake.
            bool CoatBorrowed = false;
            /// The entry it borrowed an unshared (pose or rest) volume from, 0
            /// for a shared bake: the lender's slot holding it is marked bound
            /// each frame it is drawn, so the lender never rewrites it in place.
            u64 CoatLenderKey = 0;
            /// The frame tick it was last counted as drawing a borrowed volume:
            /// counted once a frame, however many views draw it.
            u64 CoatBorrowedTick = 0;
            /// The tick it began drawing a borrowed volume: a borrowed POSE bake
            /// cannot be paired with this tier's segments to measure its drift,
            /// so it is drawn for at most kBorrowedPoseTicks (then stale).
            u64 CoatBorrowedSinceTick = 0;
            /// The rest body's content hash (SharedCoatVolumeKey::
            /// BodySurfaceHash), kept for the surface it was taken from: a coat
            /// waiting for its bake asks for its key every frame, and hashing
            /// the whole body each time was tens of thousands of vertices a
            /// coat a frame.
            u64 CoatBodyHash = 0;
            u64 CoatBodyHashSource = 0;

            // ── GPU deformation (#1427) ─────────────────────────────

            /// `Array` is the SHARED rest stream's (BuildGroomStrandRestMesh),
            /// which the vertex shader deforms from `DeformGpu` — not a final
            /// stream. Set only by the GPU path; the stream is immutable and
            /// shared, and only this entity's frame buffer is refilled. `Bytes`
            /// then counts the frame buffer alone; the stream's bytes are the
            /// shared stream's, counted once.
            bool GpuDeformed = false;
            Ref<GroomRestStream> Rest;
            /// The frame buffer, CPU side: the bytes the GPU reads, which the
            /// coat bake evaluates the drawn pose from.
            GroomDeformBuffer DeformCpu;
            /// The same bytes on the GPU, at SSBO_GROOM_DEFORMATION.
            Ref<StorageBuffer> DeformGpu;
            /// The cache tick the frame buffer was last packed and uploaded at
            /// (#1323). The shadow pass and the strand pass both acquire a
            /// casting coat in one frame; the second acquire finds this equal to
            /// the tick and draws the bytes the first uploaded.
            u64 DeformUploadedTick = 0;
            /// The influence table the static guide weights were written from.
            /// Held so a coat that starts or stops being simulated, or whose
            /// asset re-derives its table, rewrites them rather than reading a
            /// freed table's weights.
            Ref<GroomGuideInfluenceTable> DeformWeightsFrom;
            /// The frame buffer's clump records are written for this layout
            /// (#1615): computed the first time the coat is wet with a clump to
            /// gather, and kept until the next relayout.
            bool DeformClumpWritten = false;
            /// The wet record the GPU buffer holds (#1615), so a frame whose
            /// record did not change -- every frame of a dry coat -- sends none.
            GroomDeformWetRecord DeformWetSent{};
            /// The bound surface the GPU root evaluation's static regions were
            /// written from (GroomStrandRequest::GpuRootSurfaceKey); a different
            /// one relays the buffer out.
            u64 RootSkinKey = 0;
            u64 RootMorphKey = 0;
            /// Where the kernel's roots can be, for the posed box while the
            /// CPU holds no drawn root (see BuildGroomRootBoneBounds).
            GroomRootBoneBounds RootBoneBounds;
            /// The rest stream's caster pose on this body's surface
            /// (BuildGroomCasterPoseSurface), built with RootBoneBounds.
            GroomCasterPoseSurface CasterPoseSurface;
            /// This frame's caster runs, re-posed where the frame's root data
            /// was in hand (#1533), and the tick they were posed at; another
            /// tick means they describe no pose of this frame.
            std::vector<GroomCasterRun> PosedRuns;
            u64 PosedRunsTick = 0;
            /// The root slots the kernel evaluates (WriteSurfaceSkin); the rest
            /// of the layout's roots are held at rest.
            u32 RootsReached = 0;
        };

        /// The groom's geometry for this frame: cached, refilled or built. For a
        /// deformed groom this is also where its per-frame deformation is
        /// produced — the frame buffer on the GPU path, the whole stream on the
        /// CPU path (left in m_DeformedVertices for the coat bake).
        [[nodiscard]] CacheEntry* AcquireGeometry(const GroomStrandRequest& request);
        /// AcquireGeometry behind the first-build gate (#1591): null, without
        /// building anything, for a bound coat AdmitFirstBuild held back.
        [[nodiscard]] CacheEntry* AcquireStagedGeometry(const GroomStrandRequest& request);
        /// Which bound coat a request is: its entity AND what it wears.
        /// Entity ids restart in every opened scene and the cache outlives a
        /// scene, so an id alone matched a new scene's coat to the last
        /// scene's entry, and the new coat skipped staging.
        [[nodiscard]] static u64 ArrivalKey(const GroomStrandRequest& request) noexcept;
        /// Whether this frame may build a bound coat that has nothing in the
        /// cache yet. Decided once per entity per frame, so the shadow pass, the
        /// root-frame dispatch and the draw all agree about the same coat.
        [[nodiscard]] bool AdmitFirstBuild(const GroomStrandRequest& request);
        /// The awaiting counts into the stats, and the log line when a wave of
        /// first builds starts and when it has drained.
        void ReportStagedBuilds();
        /// Bytes this frame's eviction can still give back (#1591).
        [[nodiscard]] u64 EvictableCacheBytes() const noexcept;
        /// The GPU path's half of AcquireGeometry: returns null when the rest
        /// stream cannot be built for this request, so the caller can take the
        /// CPU path instead.
        [[nodiscard]] CacheEntry* AcquireGpuDeformedGeometry(const GroomStrandRequest& request, u64 key);
        /// The CPU-deformed path's caster runs in this frame's pose, from the
        /// root transforms it was just built with and the simulation it drew --
        /// the stand-ins' expansion when it had them (#1589); a coat that does
        /// not cast keeps none.
        void PoseCpuCasterRuns(const GroomStrandRequest& request, CacheEntry& entry,
                               std::span<const GroomRootTransform> transforms, const GroomStrandSimulation& simulation);
        /// The shared rest stream this request draws, found or built. Null when
        /// it cannot be built (a binding that does not span the base groom, or
        /// a selection that emits nothing).
        [[nodiscard]] Ref<GroomRestStream> AcquireRestStream(const GroomStrandRequest& request);
        /// The rest stream's key: CacheKey without the ENTITY, because nothing
        /// in the stream depends on it, plus the binding handle.
        [[nodiscard]] static u64 RestStreamKey(const GroomStrandRequest& request) noexcept;
        /// Drops every rest stream no entity entry still holds.
        void PruneRestStreams();
        /// Packs and uploads this frame's deformation into `entry`'s buffer,
        /// (re)creating the buffer when the request outgrew it.
        void UploadDeformation(const GroomStrandRequest& request, CacheEntry& entry);
        /// The GPU root evaluation's kernel, loaded on first use; false when it cannot run.
        [[nodiscard]] bool EnsureRootFrameKernel();
        /// Records GroomRootFrames.comp over `entry`'s drawn roots (#1533 E1).
        void DispatchRootFrames(const GroomStrandRequest& request, CacheEntry& entry, bool usePreviousPose);
        /// The GPU guide expansion's kernel (#1589), loaded on first use; false
        /// when it cannot run -- the stand-ins are then expanded on the CPU and
        /// sent dense, said once.
        [[nodiscard]] bool EnsureGuideExpansionKernel();
        /// Whether `request`'s stand-ins are expanded by GroomExpandGuides.comp
        /// this frame: it has stand-ins, the kernel loads, and the
        /// OLO_GROOM_GUIDES_EXPANDED_ON_CPU lever is off.
        [[nodiscard]] bool ExpandsGuidesOnGpu(const GroomStrandRequest& request);
        /// Records GroomExpandGuides.comp over `entry`'s guide slots (#1589).
        void DispatchGuideExpansion(CacheEntry& entry);
        /// The drawn pose of a DEFORMED groom, as centrelines, for the coat bake
        /// (#1426). Evaluated from the frame buffer on the GPU path and read
        /// from the rebuilt stream on the CPU path. Empty for an undeformed
        /// groom, and for a deformed one whose pose could not be produced.
        [[nodiscard]] std::span<const GroomCoatShadow::CoatSegment> AcquireDrawnPose(const GroomStrandRequest& request,
                                                                                     CacheEntry& entry);
        /// The cache's numbers into m_Stats -- the budget aggregate and its
        /// breakdown -- at every exit Execute takes (#1533).
        void PublishCacheStats();
        /// Gives back each scratch group that has idled kScratchIdleFrames
        /// frames, and the pose scratch at once on a frame with no bound groom.
        void ReleaseIdleScratch(bool noDeformedGroom);
        /// Gives back every scratch group at once (DropWorldCache).
        void ReleaseScratch();
        /// Zeroes the rest-preparation figures that describe one frame, keeping
        /// the running totals (BeginStreamingFrame, DropWorldCache).
        void ResetFrameRestPreparationStats() noexcept;
        /// The evaluations' scratch, marked used this tick (ReleaseIdleScratch).
        [[nodiscard]] GroomCasterPoseScratch& CasterPoseScratch() noexcept
        {
            m_EvaluationScratchUsedTick = m_CacheTick;
            return m_CasterPoseScratch;
        }
        [[nodiscard]] GroomSurfaceSkinScratch& CpuSkinScratch() noexcept
        {
            m_EvaluationScratchUsedTick = m_CacheTick;
            return m_CpuSkinScratch;
        }
        /// The breakdown, walked from the cache: each rest stream in
        /// m_RestStreams once, each entry once. Its GPU categories sum to
        /// m_CacheBytes, which tests hold it to.
        [[nodiscard]] GroomRenderStats::MemoryBreakdown CollectMemoryBreakdown() const;
        /// The coat's box in groom object space in THIS pose (#1323): the posed
        /// roots padded by the stream's reach for a GPU-deformed coat, the build
        /// bounds otherwise. False when there is nothing to bound.
        [[nodiscard]] bool PosedObjectBounds(const GroomStrandRequest& request, const CacheEntry& entry,
                                             glm::vec3& outMin, glm::vec3& outMax) const;
        /// Resets the stats and advances the tick, unconditionally: the lazy
        /// start AcquireShadowCaster and Execute take when no BeginFrame did.
        void StartFrame();
        void EvictToBudget();
        /// The budget's demotion step (#1660), after EvictToBudget's eviction.
        void UpdateCacheDemotions();
        void FinishStreamingFrame();

        // -- Rest streams prepared on a worker (#1839) --------------------------
        /// The eager-mode half of ResolveStreamingRequest: a bound coat whose
        /// rest stream is not built, and which drew another tier whose stream
        /// is, keeps drawing that tier while a worker prepares the new one.
        void ResolveRestPreparation(GroomStrandRequest& request);
        [[nodiscard]] bool RestStreamResident(u64 key, const GroomBindingAsset* binding,
                                              const GroomStrandBuildSettings& build) const;
        /// A prepared stream handed to AcquireRestStream: the payload, its
        /// vertices already on the GPU, and its staging ticket (released by
        /// the caller once the payload is dropped).
        struct TakenRestPreparation
        {
            Ref<FPreparedGroomGeometry> Prepared;
            Ref<VertexBuffer> Vertices;
            u64 StagingTicket = 0;
            u32 UploadFrames = 0;
        };
        [[nodiscard]] TakenRestPreparation TakeRestPreparation(const GroomStrandRequest& request, u64 key);
        /// Sends prepared vertices to the GPU, kRestUploadBytesPerFrame a frame,
        /// at the top of Execute before anything is bound (an upload on Vulkan
        /// is a recorded copy, which a rendering scope cannot hold).
        void AdvanceRestUploads();
        void PruneRestPreparations();
        void ReleaseRestPreparations();
        [[nodiscard]] u32 RestPreparationsInFlight() const;
        /// Records the tier a coat draws, for its next crossing to keep.
        void RememberDrawnTier(const GroomStrandRequest& request, u64 restKey);
        /// RememberDrawnTier for a coat the worker path serves (ResolveRestPreparation's
        /// own test), called once a tier is acquired for its draw. A grant no
        /// coat acquires records nothing.
        void RememberAcquiredTier(const GroomStrandRequest& request, u64 restKey);
        /// A worker request larger than the whole staging budget (the queue's or
        /// a host's) never fits, however long it waits.
        [[nodiscard]] bool CoatPreparationNeverFits(const FRepresentationDescriptor& descriptor) const;
        [[nodiscard]] static constexpr u64 RestPreparationLoadKey(u64 restKey) noexcept
        {
            return restKey ^ 0x1839524553545052ull;
        }

        void CompleteStreamingUpload(u64 key, u64 uploadBytes, u64 uploadMicroseconds, u64 physicalBytes, u32 roots);
        void CompleteStreamingEntityUpload(u64 key, u64 physicalBytes, bool integrated);
        [[nodiscard]] Ref<FPreparedGroomGeometry> PreparedStreamingGeometry(const GroomStrandRequest& request) const;
        [[nodiscard]] bool AdmitStreamingEntity(GroomStrandRequest& request, u64 streamKey, bool floor);

        struct FStreamingDetail
        {
            Ref<GroomAsset> Groom;
            Ref<GroomBindingAsset> Binding;
            FRepresentationDescriptor Descriptor;
            Ref<FPreparedGroomGeometry> Prepared;
            u64 StagingTicket = 0;
            u64 LastWanted = 0;
            bool Admitted = false;
            bool Floor = false;
            bool EntityState = false;
            bool Integrated = false;
            bool WarnedNeverFits = false;
            u32 RootCount = 0;
            u64 LayoutKey = 0;
            u64 IntegratedLayoutKey = 0;
            u64 UploadAdmittedFrame = std::numeric_limits<u64>::max();
            u64 UploadAdmittedTick = std::numeric_limits<u64>::max();
        };
        FRepresentationLoadQueue m_StreamingLoads;
        std::unordered_map<u64, FStreamingDetail> m_StreamingDetails;
        std::unordered_map<const GroomAsset*, Ref<GroomAsset>> m_StreamingBaseAssets;
        std::unordered_map<const GroomBindingAsset*, Ref<GroomBindingAsset>> m_StreamingBaseBindings;
        FGroomStreamingStats m_StreamingStats;
        /// No frame has begun streaming since the last world reset: the next
        /// BeginStreamingFrame starts a frame whatever its index.
        static constexpr u64 kNoStreamingFrame = std::numeric_limits<u64>::max();
        u64 m_StreamingFrame = 0;
        u32 m_StreamingFallbackStrands = 256;
        bool m_StreamingEnabled = false;

        // A view of the frame's requests, never an owner: see SetRequests.
        std::span<const GroomStrandRequest> m_Requests;
        GroomFrameState m_FrameState;
        GroomRenderStats m_Stats;

        std::unordered_map<u64, CacheEntry> m_Cache;
        /// Shared rest streams (#1427), keyed by RestStreamKey.
        std::unordered_map<u64, Ref<GroomRestStream>> m_RestStreams;
        /// Rest streams whose upload was refused (#1608), by RestStreamKey:
        /// said once and not rebuilt, for their coat draws on the CPU path.
        std::unordered_set<u64> m_RefusedRestStreams;

        /// Rest streams being prepared on a worker (#1839), by RestStreamKey,
        /// through m_StreamingLoads under RestPreparationLoadKey. They enter
        /// m_RestStreams only when built, so every consumer of that map (the
        /// budget, the memory walk, the demotions) sees only what exists.
        struct RestPreparation
        {
            /// Null while queued or running.
            Ref<FPreparedGroomGeometry> Prepared;
            /// The identities it was prepared from: a groom or binding
            /// reloaded under the same handle prepares again.
            Ref<GroomAsset> Groom;
            Ref<GroomBindingAsset> Binding;
            const GroomLodLevel* LodLevel = nullptr;
            GroomStrandBuildSettings Settings;
            u64 StagingTicket = 0;
            /// Its vertices on their way to the GPU (#1839): one whole-buffer
            /// creation of a 248 MiB stream cost a GL frame 928 ms, where the
            /// inline build's staged chunks did not. Built once all are sent.
            std::optional<ImmutableVertexBufferUpload> Upload;
            Ref<VertexBuffer> UploadedVertices;
            u32 UploadFrames = 0;
            /// The resolve tick a coat last asked for it. One no coat asked for
            /// this frame or the last is dropped: a view that does not draw
            /// the coat may run before the one that does.
            u64 LastWanted = 0;
            /// The worker produced nothing, or its upload failed: the coat is
            /// built inline instead.
            bool Failed = false;
        };
        std::unordered_map<u64, RestPreparation> m_RestPreparations;
        /// The tier each bound coat last resolved to draw (by ArrivalKey), so a
        /// coat whose next tier is being prepared keeps drawing this one.
        /// Usable only while its rest stream is still built.
        struct DrawnTier
        {
            const GroomAsset* Groom = nullptr;
            const GroomBindingAsset* Binding = nullptr;
            const GroomLodLevel* LodLevel = nullptr;
            GroomRepresentation Representation = GroomRepresentation::Strand;
            u32 VisibilityStep = 0;
            f32 VisibilityFraction = 1.0f;
            /// The shadow step it drew with: a held card tier takes none (the
            /// card branch of GroomLod), and the incoming strand decision's step
            /// would bake the held volume coarser, which is a rebuild.
            u32 ShadowStep = 0;
            GroomStrandBuildSettings Build;
            /// The coat the stream was built with: a coat setting being dragged
            /// changes the digest, and the kept stream must not be read with
            /// the new one (its pose segments would describe other strands).
            GroomCoatSettings Coat;
            u64 RestKey = 0;
            u64 LastWanted = 0;
        };
        std::unordered_map<u64, DrawnTier> m_DrawnTiers;
        /// This frame's prepared streams let through to be built (at most
        /// kRestIntegrationsPerFrame, each shared by every coat asking).
        std::unordered_set<u64> m_RestIntegrationsGranted;
        GroomRenderStats::RestPreparationStats m_RestPreparationStats;
        /// Advances once per frame BeginStreamingFrame starts.
        u64 m_RestResolveTick = 0;
        /// What this frame may still upload (AdvanceRestUploads), set by
        /// BeginStreamingFrame: a frame with several views uploads once.
        u64 m_RestUploadBudgetLeft = 0;
        bool m_ReportedRestPreparationRefusal = false;
        bool m_RestPreparationOnWorker = true;
        std::function<void()> m_RestPreparationRunningHook; // SetRestPreparationRunningHook

      public:
        /// Rest streams prepared at once, from the queue to the frame that
        /// builds them. Each holds its whole vertex array on the CPU until then
        /// (a horse coat's 140 MiB), so the count bounds that transient; a coat
        /// waiting for a slot keeps its tier.
        static constexpr u32 kRestPreparationsInFlight = 2;
        /// Prepared streams built a frame: creating a stream's buffers is the
        /// main thread's share of it.
        static constexpr u32 kRestIntegrationsPerFrame = 1;
        /// Prepared vertices uploaded a frame, in chunks of the inline build's
        /// 16 MiB: a horse coat's 140 MiB stream takes five frames.
        static constexpr u64 kRestUploadBytesPerFrame = 32ull * 1024ull * 1024ull;
        /// A coat not resolved for this many frames forgets the tier it drew.
        static constexpr u64 kDrawnTierIdleTicks = 600;

      private:
        // 1 GiB (#1533): above one hero coat. The showcase dog alone holds
        // 651 MiB in use (Dog_Cost.txt's memory table, 474 MiB of it strand
        // vertices), so the 256 MiB this started at could evict nothing and
        // the scene logged the over-budget warning every time it opened. The
        // budget bounds what coats NOT drawn this frame may keep; it never
        // stops a coat being drawn.
        u64 m_CacheBudgetBytes = 1024ull * 1024ull * 1024ull;
        u64 m_CacheBytes = 0;
        GroomCacheBudgetWarningGate m_CacheBudgetWarning;
        /// The coats demoted to cards so the budget holds (#1660).
        GroomCacheDemotions m_CacheDemotions;
        /// One coat's draw of one entry since the last demotion step: an
        /// unbound groom's herd mates share one entry, so what the demotion
        /// needs is the coat's, not the entry's. Entries are validated against
        /// the cache before they are read.
        struct CacheDemotionDraw
        {
            const CacheEntry* Entry = nullptr;
            i32 EntityID = -1;
            f32 PixelSize = 0.0f;
            bool StrandTier = false;
            /// Drawn as a cross-fade's outgoing tier (#1612).
            bool Fading = false;
            /// A card level, representation LOD on, not streamed, not fading.
            bool Demotable = false;
            /// The physical frame it was drawn in, plus one, and the demotion
            /// step count then (GroomCacheDemotions::Coat::Frame and Step).
            u64 Frame = 0;
            u64 Step = 0;
        };
        TArray<CacheDemotionDraw> m_CacheDemotionDraws;
        /// The demotion step runs once per PHYSICAL frame (a pass runs once per
        /// view): the frame index and pass tick it last ran at, and the frames
        /// it has run, which is the clock its holds count in.
        u64 m_CacheDemotionFrameIndex = 0;
        u64 m_CacheDemotionPassTick = 0;
        u64 m_CacheDemotionFrames = 0;
        /// The most the cache held after eviction in any view since the last
        /// step: a later view's overage counts in the next step.
        u64 m_CacheDemotionPeakBytes = 0;
        /// A demotion was made since the last transient line: the overage that
        /// follows is the demotion taking effect, and the line says so.
        bool m_CacheTransientFollowsDemotion = false;
        /// The frame's demotion result, for the stats of its later views.
        GroomCacheDemotions::Result m_CacheDemotionResult;
        /// The demotion count last logged, so the log says it on change.
        u32 m_CacheDemotionsLogged = 0;
        /// A run of frames over budget that demoted nobody (fading tiers, a
        /// camera cut's arrivals): its first tick (0 when none) and its peak,
        /// said once when it ends.
        u64 m_CacheTransientSinceTick = 0;
        u64 m_CacheTransientPeakBytes = 0;
        u64 m_CacheTransientPeakFadingBytes = 0;

        // ── Staged first builds (#1591) ───────────────────────────────────
        // A scene opens with every bound coat uncached. Built in one frame, the
        // #1259 acceptance scene's 44 coats took seconds and gigabytes before
        // any eviction could run; a few a frame, the load is spread across its
        // first frames and each frame stays short enough for the editor's
        // main-thread waits.
      public:
        static constexpr u32 kFirstBuildsPerFrame = 8;
        static constexpr u32 kRestStreamBuildsPerFrame = 1;

      private:
        /// This frame's verdict per arriving coat (ArrivalKey), cleared by
        /// StartFrame.
        std::unordered_map<u64, GroomFirstBuildVerdict> m_FirstBuildVerdicts;
        /// The coats the cache holds an entry for, by ArrivalKey, taken when
        /// the frame starts.
        std::unordered_set<u64> m_CachedArrivals;
        u32 m_FirstBuildsThisFrame = 0;
        u32 m_RestStreamBuildsThisFrame = 0;
        bool m_StagingWave = false;
        u64 m_StagingWaveStartTick = 0;
        u32 m_StagingWavePeak = 0;

        /// The cache's OWN monotonic tick, not GroomFrameState::FrameIndex.
        /// That one is the stochastic sample index and is deliberately wrapped
        /// (`& 0xFFFFF` in RenderPipeline), so an entry used just before the
        /// wrap reads as a million frames old and is evicted, while one from
        /// the previous cycle reads as newly used and stays. A 64-bit counter
        /// that only this pass advances cannot do either.
        u64 m_CacheTick = 0;

        /// Rebuilds `entry`'s coat volume if the request needs one and the
        /// resident bake is not already right. Returns the decision, so the
        /// caller records the reason rather than re-deriving it.
        ///
        /// `drawnPose` is this frame's drawn pose for a bound groom (empty
        /// otherwise); see AcquireDrawnPose. `bakeAtRest` bakes a bound groom
        /// from its rest curves instead, once (#1533): its draw looks the
        /// volume up at each fragment's bind point.
        [[nodiscard]] GroomCoatShadowDecision AcquireCoatVolume(const GroomStrandRequest& request, CacheEntry& entry,
                                                                u32& residentVolumes,
                                                                std::span<const GroomCoatShadow::CoatSegment> drawnPose,
                                                                bool bakeAtRest);

        /// Bakes `segments` into `entry`'s coat volume. The one place a volume
        /// is created, for the rest-curve bake and the drawn-pose bake alike, so
        /// the two cannot disagree about packing, format or byte accounting.
        /// Returns false, leaving the resident volume untouched, when the bake
        /// produced nothing.
        /// Sets CoatBakeStride from the current rebake policy and the coat's
        /// measured occupancy (#1445).
        void RefreshCoatBakeStride(CacheEntry& entry, u32 resolution) const noexcept;

        /// The coat-LOD step and resolution this frame gives `request`'s coat,
        /// with the hysteresis state it would leave: computed, not applied, so
        /// the drawn pose can take the stride for the resolution AcquireCoatVolume
        /// will then bake at (#1594).
        struct CoatLodChoice
        {
            u32 Requested = 0;
            u32 StableFrames = 0;
            u32 LodStep = 0;
            u32 Resolution = 0;
        };
        [[nodiscard]] CoatLodChoice ChooseCoatLod(const GroomStrandRequest& request, const CacheEntry& entry) const;

        /// GroomCardFibreByGroup for this request's LOD level, measured once
        /// per level and shared by every entry and stream that draws it.
        const std::vector<f32>& CardFibreByGroup(const GroomStrandRequest& request);

        /// The entry's CoatFibreScales for this request's LOD level, measured
        /// once per level; empty on the strand tier.
        const std::vector<f32>& CardFibreScales(const GroomStrandRequest& request, CacheEntry& entry);

        /// Multiplies a card level's rest pose by GroomCardFibreScales; a
        /// no-op on the strand tier. Every GPU-path pose goes through it.
        void ScaleRestPoseToCardFibre(const GroomStrandRequest& request, std::vector<GroomRestPoseSegment>& pose);

        /// Per LOD level, the per-group fibre table (#1428). Keyed on the level
        /// AND its size, so a recooked level at a reused address is measured
        /// again rather than served its predecessor's factors.
        struct CardFibreTable
        {
            const GroomLodLevel* Level = nullptr;
            u32 Curves = 0;
            sizet Points = 0;
            std::vector<f32> ByGroup;
        };
        std::vector<CardFibreTable> m_CardFibreTables;

        // `body`, for a rest bake over a bound surface (#1533), is marked into
        // the volume after the coat; see GroomCoatShadow::MarkBodyInDensityVolume.
        /// `prepared`: a volume a worker binned and packed (#1895), installed
        /// in place of binning `segments` here.
        bool BakeCoatVolume(CacheEntry& entry, std::span<const GroomCoatShadow::CoatSegment> segments,
                            u32 resolution, bool ring, u32* outOccupiedVoxels = nullptr,
                            const GroomDeformationInputs* body = nullptr, f32 radiusExtent = 1.0f,
                            FPreparedCoatVolume* prepared = nullptr);

        /// The CPU path's rebuilt stream for the groom being processed, reused
        /// across draws so a bound coat does not allocate it twice. Empty on the
        /// GPU path, which never builds one.
        std::vector<GroomStrandVertex> m_DeformedVertices;
        /// The drawn pose handed to the coat bake, reused across draws.
        std::vector<GroomCoatShadow::CoatSegment> m_DrawnPose;
        /// The CPU path's FULL drawn pose, before the bake subset (#1445).
        std::vector<GroomCoatShadow::CoatSegment> m_DrawnPoseFull;
        /// The bake's scratch, reused across bakes so a coat that rebakes every
        /// frame does not allocate its segments, its volume and its packed
        /// texels every frame (#1445).
        std::vector<GroomCoatShadow::CoatSegment> m_CoatSegments;
        std::vector<GroomRestCentreline> m_RestCentrelines;
        GroomCoatShadow::DensityVolume m_CoatVolumeScratch;
        std::vector<u16> m_CoatPackHalf;
        std::vector<f32> m_CoatPackFloat;
        /// THE BODY A REST BAKE MARKED, kept for the bakes after it (#1559). A
        /// tier rebuilt, or two entries of one tier, marked the same body into
        /// the same grid again on the main thread: 150-200 ms each on the breeds,
        /// the stutter a playing dog's coat showed at its LOD changes. Keyed on
        /// everything the marking reads -- the surface's positions and indices,
        /// the grid and the sky cells near the coat -- with its transform into
        /// the coat matched within a hundredth of a voxel (#1646), so a hit is
        /// the same answer to within a few u8 steps on the skin. At least
        /// kCoatBodyBakesAlwaysKept, and past that up to kCoatBodyBakeBytes of
        /// them, the oldest out first: the acceptance herd's coats sit on 28
        /// grids (a handful of coat bounds, four LOD steps), about 10 MiB, which
        /// four evicted before their next use; a dog's tiers are large grids, which
        /// a byte bound alone evicted before the dog came back. All given back
        /// after kCoatBodyIdleFrames without a bake.
        struct CoatBodyBake
        {
            u64 Key = 0;
            glm::mat4 SurfaceToGroom{ 1.0f };
            std::vector<glm::u8vec4> Body;
            u32 MarkedVoxels = 0;
            u64 LastUsedTick = 0;
        };
        static constexpr sizet kCoatBodyBakesAlwaysKept = 4;
        static constexpr u64 kCoatBodyBakeBytes = 32ull * 1024ull * 1024ull;
        static constexpr u64 kCoatBodyIdleFrames = 3600;
        std::vector<CoatBodyBake> m_CoatBodyBakes;
        u64 m_CoatBodyUsedTick = 0;

        /// The shared rest bakes (#1594), a handful at a time: a herd's coats
        /// at each resolution they draw at. See SharedCoatVolume.
        TArray<Ref<SharedCoatVolume>> m_SharedCoatVolumes;
        /// The key a rest bake of `request` at `resolution` would have, over
        /// `body` (null for a coat with no bound surface). The body's hash is
        /// kept on `entry` for the surface it came from.
        [[nodiscard]] SharedCoatVolumeKey MakeSharedCoatVolumeKey(const GroomStrandRequest& request, CacheEntry& entry,
                                                                  u32 resolution, const GroomDeformationInputs* body) const;
        /// The shared bake with `key`, placed within the body tolerance of
        /// `body`; null when there is none.
        [[nodiscard]] Ref<SharedCoatVolume> FindSharedCoatVolume(const SharedCoatVolumeKey& key,
                                                                 const GroomDeformationInputs* body) const;
        /// Points `entry` at `shared`, giving back the volume it held of its own
        /// (and its slot in `residentVolumes`).
        void AttachSharedCoatVolume(CacheEntry& entry, const Ref<SharedCoatVolume>& shared, u32& residentVolumes);
        /// Moves the volume `entry` has just baked into a new shared bake under
        /// `key`, and attaches `entry` to it. False, publishing nothing, when
        /// the body's placement cannot be matched (a surface with no bounds).
        bool PublishSharedCoatVolume(CacheEntry& entry, const Ref<GroomAsset>& asset, const SharedCoatVolumeKey& key,
                                     const GroomDeformationInputs* body);
        /// Drops every shared bake no entry holds, and its bytes.
        void PruneSharedCoatVolumes();

        /// A COAT'S REST WALK, KEPT ACROSS RESOLUTIONS (#1594). A rest bake
        /// walks the coat's drawn strands at rest (BuildGroomRestCentrelines),
        /// which no resolution changes, yet every coat-LOD step change walked
        /// it again: 35-85 ms a bake at a camera cut. Kept per walk -- the
        /// asset, its build and coat digest, the streamed level -- as segments
        /// without the width scale, with the occupancy the walk's first full
        /// bake measured, from which later bakes take their subset (the pose
        /// bake's rule 4). At least kRestWalksAlwaysKept, and past that as many
        /// as fit kRestWalkBytes, the least recently used out first; all given
        /// back after kCoatBodyIdleFrames without a bake.
        struct RestWalk : public RefCounted
        {
            u64 Handle = 0;
            Ref<GroomAsset> Asset;
            u32 MaxStrands = 0;
            u32 MaxSegments = 0;
            u32 MaxWidthCompensationBits = 0;
            u64 CoatDigest = 0;
            u64 StreamingKey = 0;
            bool GuidesOnly = false;
            /// The drawn strands' walk (coat authoring) or the asset sampled at
            /// the strand budget's stride (none): the two sources of a rest bake.
            bool Authored = false;
            /// The asset's curves and points when it was walked: an asset filled
            /// in place under the same address (a streamed level arriving) is
            /// another walk.
            u32 CurveCount = 0;
            u32 PointCount = 0;
            TArray<GroomCoatShadow::CoatSegment> Segments;
            u32 OccupiedVoxels = 0;
            u32 OccupancyResolution = 0;
            u64 UsedTick = 0;
            [[nodiscard]] u64 Bytes() const noexcept
            {
                return static_cast<u64>(Segments.GetAllocatedSize());
            }
        };
        static constexpr i32 kRestWalksAlwaysKept = 2;
        static constexpr u64 kRestWalkBytes = 64ull * 1024ull * 1024ull;
        TArray<Ref<RestWalk>> m_RestWalks;
        u64 m_RestWalkUsedTick = 0;
        /// The rest walk `request` draws, found or walked.
        /// The kept walk for this request's budget, or null; a new one, not yet
        /// kept; and keeping one, under the walks' byte bound (#1895 shares
        /// them with a worker's rest bake).
        [[nodiscard]] RestWalk* FindRestWalk(const GroomStrandRequest& request, bool authored);
        [[nodiscard]] Ref<RestWalk> MakeRestWalk(const GroomStrandRequest& request, bool authored) const;
        void KeepRestWalk(const Ref<RestWalk>& walk);
        RestWalk& AcquireRestWalk(const GroomStrandRequest& request, const GroomCoatContext& coat);

        // ── A coat's rest volume baked on a worker (#1895) ─────────────────
        //
        // A coat baked at rest that changes tier draws its previous tier's
        // shared bake (CacheEntry::CoatBorrowed) while a worker walks, bins
        // and packs the new tier's (PrepareGroomRestCoatVolume); the frame it
        // lands marks the body, uploads and publishes it.
        struct CoatPreparation
        {
            Ref<FPreparedCoatVolume> Prepared;
            /// The kept walk the job read (its segments), or null: then the
            /// worker walked, and the walk comes back with the volume.
            Ref<RestWalk> Walk;
            u64 StagingTicket = 0;
            u64 LastWanted = 0;
            bool Failed = false;
            /// Installed at least once: kept for herd mates on other bodies
            /// (each marks its own body into it), no longer in flight.
            bool Installed = false;
            /// A pose bake's binding object (null for a rest bake, which herd
            /// mates share): a binding replaced under the same handle installs
            /// nothing baked from the old one.
            const GroomBindingAsset* Binding = nullptr;
        };
        /// By the bake's key (CoatPreparationKey): herd mates changing to one
        /// tier wait on one preparation.
        std::unordered_map<u64, CoatPreparation> m_CoatPreparations;
        /// Each coat's (ticket's) entry whose own volume it last drew: what a
        /// tier change draws while its own bakes. By cache key, so nothing here
        /// holds a texture (or the lender's ring could never be rewritten in
        /// place); the asset's address and size say it is the same asset.
        struct CoatDonor
        {
            u64 CacheKey = 0;
            /// Held, so its address cannot be another asset's while this can match.
            Ref<GroomAsset> Asset;
            u32 CurveCount = 0;
            u32 PointCount = 0;
            u64 LastWanted = 0;
        };
        std::unordered_map<u64, CoatDonor> m_CoatDonors;
        u32 m_CoatInstallsThisFrame = 0;
        static constexpr u32 kCoatPreparationsInFlight = 2;
        static constexpr u32 kCoatInstallsPerFrame = 1;
        /// Frames a coat's donor outlives its last draw: a tier change takes
        /// it the frame it happens, and held longer it would keep an old
        /// bake's bytes in the cache.
        static constexpr u64 kCoatDonorIdleTicks = 2;
        /// Frames a posed coat draws a borrowed pose bake before it is stale: a
        /// worker lands in two or three, and this bounds a walking coat's
        /// borrowed shadow to well under a second at the frame rates measured.
        static constexpr u64 kBorrowedPoseTicks = 8;
        [[nodiscard]] static u64 CoatPreparationKey(const SharedCoatVolumeKey& key) noexcept;
        /// A pose bake's: its entry's, at the grid, width and subset it bakes.
        [[nodiscard]] static u64 PoseCoatPreparationKey(u64 cacheKey, u32 resolution, f32 widthScale,
                                                        u32 poseStride) noexcept;
        /// The coat's previous tier's entry, while it holds a drawable volume of
        /// the kind this bake needs and is not `ownKey`; null otherwise.
        [[nodiscard]] CacheEntry* FindCoatDonor(const GroomStrandRequest& request, u64 ticket, u64 ownKey,
                                                bool fromPose);
        /// `entry` draws `donor`'s volume until its own lands (CoatBorrowed).
        void BorrowCoatVolume(CacheEntry& entry, CacheEntry& donor, u64 donorKey, u32& residentVolumes);
        /// The coat's own key across its tiers: its entity and asset (see the
        /// rebuild budget in AcquireCoatVolume), or the cache key for a request
        /// with no entity.
        [[nodiscard]] u64 CoatTicket(const GroomStrandRequest& request, const CacheEntry& entry) const;
        [[nodiscard]] static constexpr u64 CoatPreparationLoadKey(u64 key) noexcept
        {
            return key ^ 0x1895434f41545650ull; // its own range in the shared load queue
        }
        [[nodiscard]] u32 CoatPreparationsInFlight() const;
        void PruneCoatPreparations();
        void ReleaseCoatPreparations();
        /// Drops every walk whose asset only the walk still holds.
        void PruneRestWalks();

        /// THE PER-FRAME REBUILD BUDGET (#1594): CoatRebakePolicy::
        /// MaxRebuildsPerFrame bakes a frame, the rest deferred in order. Its
        /// frame is GroomFrameState::FrameIndex, which every view of one frame
        /// shares, with the pass tick as its guard against a host that never
        /// advances it (CoatRebuildBudget::kMaxPassesPerFrame).
        GroomCoatShadow::CoatRebuildBudget m_CoatRebuildBudget;
        /// The deferral counts into the stats, and the log line when a wave of
        /// deferred rebuilds starts and when it has drained.
        void ReportCoatRebuildBudget();
        bool m_CoatDeferralWave = false;
        u64 m_CoatDeferralWaveStartTick = 0;
        u32 m_CoatDeferralWavePeak = 0;
        u64 m_CoatDeferralWaveTotal = 0;
        /// The frame's deferrals already added to the wave: every view's pass
        /// reports the frame's running count, so only what is new is added.
        u32 m_CoatDeferralsReported = 0;
        /// THE SCRATCH IS GIVEN BACK WHEN IT IDLES (#1533). Each group keeps the
        /// capacity of the largest job it served, so a coat that rebakes or
        /// re-poses every frame never reallocates; a coat that did its job once
        /// -- a rest bake, a static coat's one bake -- would otherwise pin that
        /// peak for the session, outside every budget. A group unused for this
        /// many frames is released (see Execute's end).
        static constexpr u64 kScratchIdleFrames = 120;
        u64 m_BakeScratchUsedTick = 0;       ///< m_CoatSegments, m_RestCentrelines, the volume and its packing
        u64 m_PoseScratchUsedTick = 0;       ///< m_DrawnPose(Full), m_DeformedVertices, m_CpuRootScratch
        u64 m_EvaluationScratchUsedTick = 0; ///< m_CasterPoseScratch, m_CpuSkinScratch, m_GuideExpansion

        GroomCoatShadow::CoatRebakePolicy m_CoatRebakePolicy;
        bool m_GpuDeformation = true;

        /// Bound at SSBO_GROOM_DEFORMATION for every draw that reads no frame
        /// buffer. The binding is shared with the terrain VT under a
        /// rebound-per-use rule, so a draw that left it alone would inherit
        /// whatever the last user bound — and on Vulkan a declared block with no
        /// occupant is a logged error, not a zero read.
        Ref<StorageBuffer> m_DeformPlaceholder;
        /// Latched so a device that cannot create deformation buffers logs once.
        bool m_ReportedDeformBufferFailure = false;
        /// True while Execute's RootFrames loop runs, so UploadDeformation opens
        /// its Upload / Dispatch brackets there (#1589) and not under
        /// whichever pass acquired the coat first, where they would nest past
        /// GPUPassTimerPool::kMaxSubPassDepth.
        bool m_BracketDeformUpload = false;

        /// The GPU root evaluation (#1533 E1): its kernel and its params block,
        /// created on first use. A kernel that fails to load is said once and
        /// the drawn roots are then evaluated on the CPU instead.
        Ref<ComputeShader> m_RootFrameShader;
        Ref<UniformBuffer> m_RootFrameParams;
        bool m_RootFrameShaderFailed = false;
        /// The GPU guide expansion (#1589), the same way: created on first use;
        /// a kernel that fails to load is said once, and the stand-ins are then
        /// expanded on the CPU and sent dense, as before #1589.
        Ref<ComputeShader> m_GuideExpansionShader;
        Ref<UniformBuffer> m_GuideExpansionParams;
        bool m_GuideExpansionShaderFailed = false;
        /// The stand-ins expanded on the CPU for a CPU reader of a coat this
        /// frame -- the caster padding, the CPU-deformed path -- reused coat
        /// after coat (#1589).
        GroomGuideExpansion m_GuideExpansion;
        /// The drawn roots evaluated on the CPU for a request that left them to
        /// the GPU, when the pass takes a CPU path after all.
        TArray<GroomRootTransform> m_CpuRootScratch;
        /// Each groom's clump growth per base curve (ComputeGroomClumpGrowth,
        /// #1615), keyed by asset, coat digest and guides-only: a wet coat's
        /// tufts, walked once rather than per relayout or per CPU-path frame.
        std::unordered_map<u64, std::vector<glm::vec3>> m_ClumpGrowth;
        [[nodiscard]] const std::vector<glm::vec3>& AcquireClumpGrowth(const GroomStrandRequest& request);
        /// The per-frame evaluations' working storage (#1533 review): the
        /// caster pose's, and the CPU root evaluation's skinned surface. Each
        /// keeps the capacity of the largest coat it served, so a coat posed
        /// every frame allocates nothing; both are given back with the pass and
        /// once unused for kScratchIdleFrames frames, and counted once in the
        /// evaluation-scratch ledger (GroomEvaluationScratch.h).
        GroomCasterPoseScratch m_CasterPoseScratch;
        GroomSurfaceSkinScratch m_CpuSkinScratch;

        /// Set by BeginFrame, consumed at the top of Execute (#1323). While it
        /// is set a lazy BeginFrame is a no-op, so the shadow pass and the
        /// strand pass share one tick; once Execute has consumed it the next
        /// consumer starts the next frame.
        bool m_FrameBegun = false;
        /// The caster tallies last written to the log, so the line fires on a
        /// change rather than every frame.
        GroomShadowCasterStats m_LastReportedShadowStats;

        /// Coat volumes currently held across the WHOLE cache, not just the
        /// ones drawn this frame. Counting live draws instead let the resident
        /// set exceed its cap: a groom that stopped being visible kept its
        /// volume, was not counted, and the next newcomer was still granted a
        /// slot — so alternating groups of eight coats retained more than
        /// kMaxResidentCoatVolumes textures indefinitely.
        [[nodiscard]] u32 CountResidentCoatVolumes() const noexcept;
        /// The bytes those volumes hold, against kMaxResidentCoatVolumeBytes.
        [[nodiscard]] u64 CountResidentCoatVolumeBytes() const noexcept;

        /// Frees the least-recently-used coat volume that is NOT in use this
        /// frame, so a newly visible coat can take its slot, and returns the
        /// bytes it freed. nullopt when every resident volume belongs to a
        /// groom drawn this frame, which is the honest "budget really is full"
        /// case.
        std::optional<u64> ReclaimLeastRecentlyUsedCoatVolume();

        Ref<Shader> m_Shader;
        Ref<UniformBuffer> m_ParamsUBO;
        // The Forward+ parameters this frame's coats read (#1618), re-uploaded
        // from TiledForwardPlus's snapshot before the draws.
        Ref<UniformBuffer> m_ForwardPlusUBO;
        Ref<Framebuffer> m_SceneFramebuffer;
        RGTextureHandle m_IntersectionDepth{};
        RGTextureHandle m_IntersectionEntity{};
        RGTextureHandle m_IntersectionWaterDepth{};
        [[nodiscard]] bool UsesSoftIntersections() const noexcept;

        /// A 1x1x1 zero volume, bound whenever a draw has no coat volume of its
        /// own. A dangling sampler is undefined behaviour, not a zero read, so
        /// something valid is bound ALWAYS and the routing lane — never the
        /// binding — decides whether it is sampled. Same discipline, same
        /// reason, as VolumetricFogPass's density-volume placeholder.
        Ref<Texture3D> m_CoatPlaceholder;
        /// The body's (#1533): no body, and the sky open on every side.
        Ref<Texture3D> m_CoatBodyPlaceholder;

        // Last reported dominant fallback, so the log line fires on a CHANGE
        // of reason rather than once per frame.
        GroomCompositionFallbackReason m_LastReportedReason = GroomCompositionFallbackReason::None;
        /// Bald grooms (TemporalResolveUnavailable) last reported, latched on
        /// their own so the warning fires whatever reason dominates (#1429).
        u32 m_LastReportedBaldGrooms = 0;
    };
} // namespace OloEngine
