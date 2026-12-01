#pragma once

#include "OloEngine/Containers/Array.h"

// =============================================================================
// GroomStrandRequest.h — one groom the frame wants drawn. Issue #1246.
//
// The producer/transport/consumer split is the one RayTracedShadowLightRequest
// established (Renderer/Shadow/ShadowTechnique.h): Scene publishes these
// because it is the only place that holds both the component and the resolved
// asset; Renderer3D carries them; GroomRenderPass decides what each one
// actually gets, because it is the only place that knows what the frame
// resolved. The struct lives beside the groom rather than beside the pass so
// none of the three has to include the render-graph headers to speak about it.
//
// THE ASSET IS RESOLVED BY THE PRODUCER, not by the pass. Two reasons, and the
// second is the one that bites: an AssetManager lookup on the render thread is
// a lock the frame does not need, and a groom built at runtime lives in the
// manager's memory-asset map and in no registry at all — which is exactly the
// case a pass re-resolving by handle got wrong for the debug preview (see
// Scene.cpp's note on IsAssetHandleValid).
// =============================================================================

#include "OloEngine/Asset/Asset.h"
#include "OloEngine/Core/Base.h"
#include "OloEngine/Core/Ref.h"
#include "OloEngine/Groom/GroomBinding.h"
#include "OloEngine/Groom/GroomDeformation.h"
#include "OloEngine/Groom/GroomGuideInfluence.h"
#include "OloEngine/Groom/GroomGuideSimulation.h"
// The COMPLETE GroomAsset, not a forward declaration: Ref<T> needs T to be a
// complete RefCounted to construct, copy or destroy, so a forward declaration
// here fails in every translation unit that merely HOLDS one of these — which
// after Renderer3D.h includes it is most of the renderer.
#include "OloEngine/Groom/GroomAsset.h"
#include "OloEngine/Groom/GroomCoat.h"
#include "OloEngine/Groom/GroomCoatShadow.h"
#include "OloEngine/Groom/GroomFibreScattering.h"
#include "OloEngine/Groom/GroomStrandMesh.h"
#include "OloEngine/Groom/GroomVisibility.h"
#include "OloEngine/Groom/GroomWetness.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace OloEngine
{

    enum class EGroomStreamingFallback : u8
    {
        None,
        Pending,
        ResidentBudget,
        UploadBudget,
        PreparationFailed,
        StagingBudget,
        CpuDeformationReference
    };

    struct GroomStrandRequest
    {
        /// The cooked groom. Never null in a published request — Scene drops
        /// the entity rather than forwarding a null, so the pass has no
        /// "asset missing" branch to get wrong.
        Ref<GroomAsset> Groom;

        /// The asset's handle, carried ONLY as the strand-buffer cache key.
        /// A memory-only groom has a handle too, so this is a usable key even
        /// where the registry knows nothing about the asset.
        AssetHandle Handle = 0;

        /// Composed world transform, and the same from last frame. The
        /// previous one drives the velocity buffer; it aliases the current one
        /// on an entity's first frame, so velocity starts at zero rather than
        /// undefined.
        glm::mat4 Transform{ 1.0f };
        glm::mat4 PreviousTransform{ 1.0f };

        /// Neutral albedo, used when this groom carries NO fibre material —
        /// #1246's unlit coat, which is still what a groom without a
        /// GroomFibreComponent renders.
        glm::vec3 Color{ 0.55f, 0.48f, 0.42f };

        // ── Fibre scattering (#1249's sibling, #1247) ────────────────
        //
        // DERIVED HERE, on the producer side, for the same reason the asset and
        // the deformation are: MakeGroomFibreParams runs a pow, a log and a sin
        // per groom, and the render thread should receive an answer rather than
        // an authoring struct to interpret. It also means the editor preview,
        // the evidence tests and the pass all light from the same bytes.

        /// True when this groom has a fibre material at all. False renders the
        /// neutral ramp, so a scene authored before this feature is unchanged.
        bool Lit = false;

        /// The derived BCSDF parameters. Meaningless unless `Lit`.
        GroomFibreParams Fibre;

        /// Which contribution to render — the separated diagnostic lobes.
        GroomFibreDebugMode FibreDebug = GroomFibreDebugMode::Full;

        /// Root-to-tip brightness floor, the same geometric ramp the debug
        /// preview uses. 1.0 is a flat colour.
        f32 RampFloor = 0.35f;

        /// Multiplies the cooked object-space diameters. An authoring lever
        /// for grooms exported at a different unit scale, not a quality knob.
        f32 WidthScale = 1.0f;

        /// Alpha cutoff for the OpaqueRibbon tier.
        f32 AlphaCutoff = 0.5f;

        f32 IntersectionFadeDistance = 0.0f;
        f32 IntersectionProtectedRoot = 0.25f;
        bool SoftIntersections = true;
        bool AutomaticIntersectionDistance = true;

        /// What this groom ASKED for. What it gets is
        /// SelectGroomComposition's answer, which the pass records.
        GroomCompositionMode RequestedMode = GroomCompositionMode::StochasticAlpha;

        /// Editor picking id.
        i32 EntityID = -1;
        i32 IntersectionBodyEntityID = -1;

        /// The coat's wetness this frame (#1615): dry by default, so a coat
        /// without a GroomWetnessComponent draws exactly as it did. The fibre
        /// reads Wetness and WetResponse's optical half per vertex; a deformed
        /// coat's strands are laid down by its geometric half, along WetGravity
        /// (unit gravity in groom object space).
        GroomWetnessFrame Wetness;
        GroomWetResponse WetResponse;
        glm::vec3 WetGravity{ 0.0f, -1.0f, 0.0f };

        /// How much of the groom to turn into geometry.
        GroomStrandBuildSettings Build;

        // ── Surface binding (#1249) ──────────────────────────────────
        //
        // Null / empty for an unbound groom, which is what makes the unbound
        // path the one that existed before this issue rather than a special case
        // of a new one.
        //
        // The DEFORMATION IS EVALUATED BY THE PRODUCER, not by the pass, for the
        // same two reasons the asset is (see the file header): it needs the
        // scene's bone palettes and the target entity's mesh, neither of which
        // the render thread may touch, and the evaluation is CPU work that must
        // not sit inside a pass. The pass receives an answer and turns it into
        // geometry.

        /// The binding these transforms were produced from. Held so the pass can
        /// read each curve's rest frame, which is half of the rigid transfer.
        Ref<GroomBindingAsset> Binding;

        /// One entry per CURVE of `Groom`, or empty. Sized by
        /// EvaluateGroomRootTransforms, which fills the whole array precisely so
        /// an index into it is always safe.
        TArray<GroomRootTransform> RootTransforms;

        /// What the evaluation did, forwarded to the renderer's statistics panel
        /// so "why is this coat at the bind pose" is answerable from the editor.
        GroomDeformationStats DeformationStats;

        /// THE DRAWN ROOTS ARE THE GPU'S (#1533 E1). Set when the producer left
        /// every drawn strand's root for GroomRenderPass to evaluate on the GPU
        /// (compute/GroomRootFrames.comp) and evaluated on the CPU only what the
        /// CPU itself needs: the simulation's guides. `RootTransforms` still
        /// spans the groom, but only those entries are Valid.
        ///
        /// `GpuRootInputs` is the evaluation the producer would have run,
        /// borrowed for the frame -- the surface, the influences and both bone
        /// palettes, all of which outlive the frame's render. A consumer that
        /// needs the drawn roots on the CPU (the CPU-deformed reference, a
        /// ray-tracing proxy) evaluates them from it through
        /// GroomCpuRootTransforms rather than reading entries nobody wrote.
        bool GpuRootFrames = false;
        GroomDeformationInputs GpuRootInputs{};
        /// The bound surface's identity and generation, so the pass re-sends
        /// the surface it keeps on the GPU when the body changes under a coat.
        u64 GpuRootSurfaceKey = 0;
        /// A morphing body's vertex positions, hashed (0 for a body with no
        /// morph): a morph rewrites the rest positions in place with no
        /// generation bump, so the pass re-sends the surface's vertices -- and
        /// only those -- when this changes.
        u64 GpuRootMorphKey = 0;
        /// The body AT REST, for the coat's rest bake (#1559): the bound
        /// surface's own view, or on a morphing body the same triangles over
        /// the morph's base positions. A rest bake is looked up at each strand's
        /// rest position, so the body it marks is the unmorphed one. Marked from
        /// the morphed surface, every blink or pant was a different body, and
        /// the pass's body bakes, keyed on its positions, never hit: 150 ms each
        /// time a Bernese's coat volume was made again.
        GroomSurfaceView CoatRestBody{};

        /// Why this groom is NOT bound, when it asked to be. None on a groom
        /// that never asked and on one that attached — the two are distinguished
        /// by `Binding` being null, which is what keeps a scene full of unbound
        /// grooms from reading as a scene full of refusals.
        GroomBindingRejectReason BindingReject = GroomBindingRejectReason::None;

        // ── Coat self-shadowing (#1248) ──────────────────────────────
        //
        // What the coat ASKED for. What it gets is SelectGroomCoatShadow's
        // answer, which depends on what the frame resolved and is recorded in
        // GroomCoatShadowStats — the same producer/transport/consumer split the
        // composition mode above already uses.
        //
        // The representation itself is NOT carried here. It is a GPU resource
        // with a lifetime longer than a frame, so it lives in the pass's cache
        // beside the strand geometry and is keyed the same way; a request
        // carrying one would either copy a volume per frame or hand the render
        // thread an owning reference to something the scene could free.

        /// The requested GroomCoatShadow::CoatShadowMode.
        GroomCoatShadow::CoatShadowMode CoatShadow = GroomCoatShadow::CoatShadowMode::None;

        /// Per-crossing extinction: how opaque one fibre is to direct light.
        /// DIMENSIONLESS and deliberately not the pigment — the pigment already
        /// attenuates inside each fibre in #1247's model, and applying it twice
        /// is the double-count the issue's scope note forbids.
        ///
        /// 1.0 HERE IS NOT THE AUTHORED DEFAULT, which is 4.0 since #1360. This
        /// is a request struct: every real request carries the value
        /// MakeGroomCoatKappa returned from the component, and this initialiser
        /// only decides what a default-constructed request means. It is left at
        /// the neutral 1.0 rather than tracking the component, because a request
        /// nobody filled in should not silently claim a coat four times as
        /// opaque as the one it never read.
        f32 CoatKappa = 1.0f;

        /// The coat volume's resolution policy. The resolution actually used is
        /// this policy's answer at the coat's apparent size, after hysteresis —
        /// see GroomCoatShadow::SelectCoatLodStep.
        GroomCoatShadow::CoatLodPolicy CoatLod{};

        /// March step in VOXELS. 3 is the measured selection: it is at or within
        /// noise of the error minimum on both reference coats and costs a third
        /// of the taps of a one-voxel march. See finding 2 in
        /// docs/analysis/groom-coat-self-shadowing-1248.md.
        f32 CoatStepVoxels = 3.0f;

        /// Dual scattering on the coat volume (#1533,
        /// GroomCoatShadowComponent::m_MultipleScattering). Read only where the
        /// volume is built and bound.
        bool CoatMultipleScattering = true;

        /// Bake the coat volume at rest and look it up through each root's
        /// motion (#1533, GroomCoatShadowComponent::m_BakeAtRest). Honoured only
        /// for a GPU-deformed draw, the one whose vertices carry a bind point.
        bool CoatBakeAtRest = false;

        /// Wall-clock microseconds the Scene spent publishing this request's
        /// bound pose on the CPU (#1533 E4): choosing the drawn curves, and
        /// evaluating each drawn root's transform on the skinned surface. Kept
        /// out of GroomDeformationStats, whose equality tests compare counts.
        u64 CurveSelectMicroseconds = 0;
        u64 RootEvaluateMicroseconds = 0;

        // ── Scene shadow routing (#1323) ─────────────────────────────
        //
        // Whether this groom takes part in the engine's shadow TECHNIQUES, in
        // each direction. Both default OFF and the absence of
        // GroomSceneShadowComponent leaves them off, which is the #1252
        // behaviour — so a scene authored before this existed renders exactly
        // as it did, and every capture the earlier groom issues committed still
        // means what it meant. Same rule, same reason, as the coat, the binding
        // and the LOD above.
        //
        // THE TWO ARE INDEPENDENT ON PURPOSE. They are different mechanisms
        // that fail differently: casting is a sixth caster family in
        // ShadowRenderPass and shows up as a shadow on the BODY; receiving is a
        // cascade lookup in GroomStrand.glsl and shows up as a coat that goes
        // dark in shade. Being able to turn one off is what makes an A/B of the
        // other a measurement rather than a picture of both.

        /// Rasterise this groom from the light, into every directional
        /// technique the frame is running plus the local-light atlas.
        bool CastsSceneShadow = false;

        /// Sample the scene's shadow term in the strand shader.
        bool ReceivesSceneShadow = false;

        /// The coat's padded bounds are in the culling view (#1618), as
        /// opposed to a coat submitted only because its shadow reaches the
        /// view. Only an in-view coat draws pixels the depth-aware light cull
        /// cannot see, so only it stands that cull down. True when the view
        /// does not cull grooms.
        bool InView = true;

        /// The width floor, in TEXELS of the shadow target, a strand is
        /// rasterised at from the light. One texel is the default and the
        /// derivation: below it a strand crosses a texel centre essentially
        /// never and the coat casts nothing at all. Above it the coat's shadow
        /// thickens, which is an authoring lever for a coat that reads too thin
        /// at distance and not a quality knob. See Groom/GroomShadowWidening.h.
        f32 ShadowWidthTexels = 1.0f;

        // ── Coat authoring (#1251) ───────────────────────────────────
        //
        // Disabled by default, so a groom with no GroomCoatComponent builds
        // exactly the geometry it built before this issue. Assembled by Scene
        // through MakeGroomCoatSettings — the one boundary the component's
        // fields cross — with the two maps resolved to CPU pixels there, because
        // the readback is a graphics call the render thread must not make and
        // because the answer is the same on every frame.
        //
        // The per-group TABLE is not carried here: it belongs to the asset, and
        // `Groom` is already in this request. The pass builds a GroomCoatContext
        // from the two at the point of use, which is the only place both are
        // certainly alive.
        GroomCoatSettings Coat;

        // == Guide simulation (#1250) ==
        //
        // Absent by default, so a groom with no GroomSimulationComponent builds
        // exactly the geometry it built before this issue -- the same shape the
        // coat and the binding above already use.
        //
        // STEPPED BY THE PRODUCER, not by the pass, for the three reasons the
        // deformation is: it needs the scene's bone palettes and the target's
        // mesh, neither of which the render thread may touch; it is per-frame
        // CPU work that must not sit inside a pass; and it must run exactly once
        // per frame, while a pass runs once per CAMERA. That last one is not a
        // performance argument -- a coat stepped twice for a second viewport
        // would advance at twice the rate in a split-screen scene, and the two
        // views would then disagree about where the fur is.

        /// The asset's guide-to-strand influence table, shared by every entity
        /// wearing this groom. Null when this groom is not simulated.
        Ref<GroomGuideInfluenceTable> Influence;

        /// This frame's and last frame's OBJECT-space guide displacements, laid
        /// out by `SimulationGuideOffsets`. Empty when not simulated.
        TArray<glm::vec3> SimulationDisplacements;
        TArray<glm::vec3> SimulationPrevDisplacements;
        TArray<u32> SimulationGuideOffsets;

        /// Table slot -> this frame's guide index, or GroomNoGuide for a slot
        /// the budget did not simulate. Sized by the table's guide count, so a
        /// strand's slot lookup is always in range.
        TArray<u32> SimulationGuideOfSlot;
        /// Guide index -> table slot, the inverse of the above.
        TArray<u32> SimulationSlotOfGuide;

        /// Every slot's stand-ins (#1509) for this budget, shared with the
        /// producer and every later frame at the same budget; null when every
        /// slot was simulated. Published instead of their expansion (#1589):
        /// the GPU expands them where it draws the coat, and a CPU reader
        /// through GroomGuideExpansion. See GroomStrandSimulation::StandIns.
        Ref<GroomGuideStandInSet> SimulationStandIns;

        /// What the step did, forwarded to the renderer's statistics panel so
        /// "why is this coat not moving" is answerable from the editor.
        GroomSimulationStats SimulationStats;

        /// The declared length tolerance the stats above should be read
        /// against. Carried rather than re-read from the component, because the
        /// panel that shows the measurement must show the contract it was taken
        /// against and not this build's default.
        f32 SimulationStretchTolerance = GroomSimulationLimits::DefaultStretchTolerance;

        /// The fitted body proxy, WORLD space, for the debug view. Empty when
        /// the view is off -- a capsule list per groom per frame is not carried
        /// across the bus to be ignored.
        TArray<GroomCollider> SimulationColliders;

        /// The requested debug view. What it can actually DRAW depends on the
        /// editor debug flags, which the pass checks, so this is a request in
        /// exactly the sense CoatShadow and RequestedMode are.
        GroomSimulationDebugView SimulationDebug = GroomSimulationDebugView::None;

        // ── Representation LOD (#1252) ───────────────────────────────
        //
        // Disabled by default, so a groom with no GroomLodComponent builds
        // exactly the geometry it built before this issue — the same shape the
        // coat, the binding and the simulation above already use.
        //
        // DECIDED BY THE PRODUCER, not by the pass, and this one is the least
        // obvious of the four. The other three are producer-side because they
        // need scene data the render thread may not touch; this one is because
        // the decision has to be made ONCE and then drive THREE consumers that
        // do not share a call stack: the strand geometry and the shadow volume
        // are the pass's, and the guide budget is spent in Scene before any
        // pass runs. Deciding in the pass would mean the simulation budget was
        // either a frame behind or derived from a second, parallel evaluation —
        // and two evaluations of a hysteretic decision drift by construction,
        // because each advances its own counters.
        //
        // It is also why the LOD STATE lives in Scene keyed by UUID rather than
        // in the pass's cache: a pass runs once per CAMERA, so a split-screen
        // scene would advance the hold twice per frame and halve it.

        /// This groom's apparent size, in pixels of the render target's
        /// HEIGHT, from EstimateProjectedPixelSize against the engine's LOD
        /// view. Zero when the frame resolved no usable view.
        ///
        /// CARRIED SEPARATELY FROM `Lod.PixelSize`, which is the same number
        /// but only for a groom that opted into representation LOD: a groom
        /// with no GroomLodComponent gets IdentityGroomLodDecision, whose
        /// PixelSize is zero because no decision was made at one. The
        /// ray-tracing proxy (#1253) has to pick a tier for EVERY groom,
        /// opted in or not, so it needs the measurement rather than the
        /// decision's record of it. Computed once, by the producer, and fed
        /// to both.
        f32 ApparentPixelSize = 0.0f;

        /// The authored policy, sanitised. Carried rather than re-read from the
        /// component because the panel that shows a decision must show the
        /// contract it was taken against, and because the pass needs the
        /// compensation cap to apply it.
        GroomLodPolicy LodPolicy;

        /// This frame's answer: the tier, the three budget steps, and the first
        /// reason it is not the tier apparent size asked for.
        GroomLodDecision Lod = IdentityGroomLodDecision();

        /// The cooked level the decision selected, or NULL for the strand tier.
        ///
        /// A RAW POINTER INTO `Groom`, which this request holds alive by Ref for
        /// its whole lifetime — so the pointer cannot outlive the table it
        /// points into. A Ref to the level is not available (a level is a plain
        /// member of the asset, not a RefCounted of its own) and copying one
        /// per frame would be a megabyte of memcpy per groom.
        const GroomLodLevel* LodLevel = nullptr;

        /// The dithered cross-fade mask (#1612). Role None on every request
        /// but a fading coat's two: the PRIMARY (the tier the decision
        /// selected, Incoming) and a SECONDARY copy carrying the tier it is
        /// leaving (Outgoing). Every pass that rasterises a tier discards the
        /// fragments its mask does not keep (oloGroomCrossFadeKeeps), so the
        /// pair covers each pixel exactly once. The secondary is the same coat:
        /// the pass and the shadow casters count it as cost, never as a second
        /// groom, and the ray-traced proxy skips it.
        GroomCrossFadeRole CrossFadeRole = GroomCrossFadeRole::None;
        /// The incoming tier's share, t in (0, 1); 1 when not fading.
        f32 CrossFadeThreshold = 1.0f;
        /// Set by GroomRenderPass::ResolveStreamingRequest when it kept the coat
        /// on the tier it drew while its next tier's rest stream is prepared on
        /// a worker (#1839). A cross-fade must not run its window on the kept
        /// tier, so Scene closes it and starts it again when the coat changes.
        bool RestStreamHeld = false;

        /// The PRIMARY's roots, for an Outgoing copy (#1612): a view of the
        /// heap block behind the primary's RootTransforms, which lives in the
        /// same frame's request list. A request is relocated bitwise and its
        /// TArray header moves with it, but the block it owns does not, so the
        /// view survives the list growing. Empty on every other request. A copy
        /// of the array would be a curve-count memcpy per fading coat per frame
        /// -- 12 MB on a 200k-strand coat, the cost the producer's swap exists
        /// to avoid.
        ///
        /// COPYING A REQUEST COPIES THE VIEW, still into the source primary.
        /// The producer moves its list (no copy); Renderer3D's copying
        /// SetGroomStrandRequests re-points each partner at its copied primary.
        /// Anything else that copies a partner must do the same.
        std::span<const GroomRootTransform> CrossFadeRootTransforms{};

        /// The roots this request draws from: its own, or its primary's.
        [[nodiscard]] std::span<const GroomRootTransform> DrawnRoots() const noexcept
        {
            if (!CrossFadeRootTransforms.empty())
            {
                return CrossFadeRootTransforms;
            }
            return { RootTransforms.GetData(), static_cast<sizet>(RootTransforms.Num()) };
        }

        /// True for the Outgoing copy of a fading coat: everything per GROOM
        /// (counters, the proxy, the "another coat casts" bit) skips it.
        [[nodiscard]] constexpr bool IsCrossFadeSecondary() const noexcept
        {
            return CrossFadeRole == GroomCrossFadeRole::Outgoing;
        }

        // Residency changes the effective build before binding/simulation select
        // roots. Every consumer (beauty, shadow and RT) receives that same answer.
        u64 StreamingKey = 0;
        u64 StreamingEntityKey = 0;
        u32 StreamingSurfaceVertices = 0;
        u32 StreamingBones = 0;
        u32 StreamingGuideSlots = 0;
        u32 StreamingDisplacementPoints = 0;
        u32 StreamingRequestedStrands = 0;
        GroomRepresentation StreamingRequestedRepresentation = GroomRepresentation::Strand;
        EGroomStreamingFallback StreamingFallback = EGroomStreamingFallback::None;
        bool StreamingEnabled = false;
        bool StreamingFloor = false;
        bool StreamingPending = false;

        /// The curve set the pass should build from: the level if one was
        /// selected, the base groom otherwise. Assembled at the point of use
        /// for GroomStrandSimulation's reason — a request is MOVED, and a span
        /// stored beside the vector it points into would dangle the moment the
        /// vector reallocated.
        [[nodiscard]] GroomBuildSource BuildSource() const noexcept
        {
            if (LodLevel != nullptr && Groom)
            {
                return GroomBuildSource::FromLevel(*Groom, *LodLevel);
            }
            return Groom ? GroomBuildSource::FromAsset(*Groom) : GroomBuildSource{};
        }

        /// The view over the simulation arrays and the stand-in set above,
        /// assembled at the point of use.
        ///
        /// A FUNCTION rather than a stored view, because a GroomStrandRequest is
        /// MOVED (Scene builds it, pushes it into a vector and hands the vector
        /// to Renderer3D) and a span stored beside the vector it points into
        /// would dangle the moment the vector reallocated. Assembling it here
        /// costs nothing and cannot be stale.
        [[nodiscard]] GroomStrandSimulation Simulation() const noexcept
        {
            GroomStrandSimulation simulation;
            if (!Influence)
            {
                return simulation;
            }
            simulation.Influence = Influence.Raw();
            simulation.GuideOfSlot = std::span{ SimulationGuideOfSlot.GetData(), static_cast<sizet>(SimulationGuideOfSlot.Num()) };
            simulation.Displacements.GuideOffsets = std::span{ SimulationGuideOffsets.GetData(), static_cast<sizet>(SimulationGuideOffsets.Num()) };
            simulation.Displacements.Displacements = std::span{ SimulationDisplacements.GetData(), static_cast<sizet>(SimulationDisplacements.Num()) };
            simulation.Displacements.PrevDisplacements = std::span{ SimulationPrevDisplacements.GetData(), static_cast<sizet>(SimulationPrevDisplacements.Num()) };
            simulation.Displacements.SlotOfGuide = std::span{ SimulationSlotOfGuide.GetData(), static_cast<sizet>(SimulationSlotOfGuide.Num()) };
            simulation.StandIns = SimulationStandIns.Raw();
            return simulation;
        }
    };

    // Published per frame into a TArray, so growth relocates it BITWISE.
    // Every member is a Ref, a TArray, a POD or an enum: the owning ones all
    // point at separately allocated blocks and nothing points back into the
    // request. Derived member-by-member rather than asserted, so a field that
    // is not relocatable breaks the build here instead of corrupting a frame.
    template<>
    struct TIsTriviallyRelocatable<GroomStrandRequest>
    {
        static constexpr bool Value = TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Groom)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Handle)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Transform)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::PreviousTransform)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Color)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Lit)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Fibre)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::FibreDebug)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::RampFloor)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::WidthScale)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::AlphaCutoff)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::RequestedMode)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::EntityID)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Build)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Binding)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::RootTransforms)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::DeformationStats)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::GpuRootFrames)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::GpuRootInputs)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::GpuRootSurfaceKey)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::GpuRootMorphKey)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CoatRestBody)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::BindingReject)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CoatShadow)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CoatKappa)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CoatLod)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CoatStepVoxels)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CastsSceneShadow)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::ReceivesSceneShadow)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::ShadowWidthTexels)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Coat)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Influence)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationDisplacements)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationPrevDisplacements)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationGuideOffsets)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationGuideOfSlot)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationSlotOfGuide)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationStandIns)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationStats)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationStretchTolerance)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationColliders)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::SimulationDebug)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::ApparentPixelSize)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::LodPolicy)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::Lod)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::LodLevel)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CrossFadeRole)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CrossFadeThreshold)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::RestStreamHeld)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::CrossFadeRootTransforms)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingKey)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingEntityKey)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingSurfaceVertices)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingBones)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingGuideSlots)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingDisplacementPoints)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingRequestedStrands)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingRequestedRepresentation)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingFallback)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingEnabled)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingFloor)> &&
                                      TIsTriviallyRelocatable_V<decltype(GroomStrandRequest::StreamingPending)>;
    };

    /// What a streamed coat's TEMPORAL HISTORY is compared on across frames: 0
    /// while the coat draws what its own LOD asked for, whatever tier and
    /// budget that is, and 1 while residency DEMOTED it to the floor.
    ///
    /// Demoted means StreamingFallback names a reason. StreamingFloor alone is
    /// not it: the resolve also takes the floor branch when the LOD's own
    /// request already IS the floor (a card tier at the cooked card count), and
    /// nothing was demoted there. And while demoted, the floor's own key moves
    /// with the LOD's budget; that is a tier change like any other, not a
    /// residency one.
    ///
    /// NOT StreamingKey itself. That key names the GEOMETRY, so it mixes the
    /// tier and the strand budget, and comparing on it read every LOD hand-over
    /// and every visibility halving of a streamed coat as a residency change:
    /// the coat dropped its deformation history and the whole frame's TAA and
    /// ray-traced shadow history were invalidated, a full-screen flicker at each
    /// hand-over that an unstreamed coat on the same tier change never had. A
    /// tier change draws a new stream with correct motion from the previous
    /// pose; only a swap between the detail and the floor is the discontinuity
    /// the reset exists for.
    [[nodiscard]] inline u64 GroomStreamingResidencyToken(const GroomStrandRequest& request) noexcept
    {
        return request.StreamingFallback != EGroomStreamingFallback::None ? 1u : 0u;
    }

    /// Makes `partner` -- the Outgoing copy of a fading coat (#1612), carrying
    /// its own tier and its own streaming resolve -- into a copy of `primary`
    /// after the producer deformed it, keeping only what is the partner's own.
    ///
    /// A COPY AND A SHORT RESTORE, NOT A MIRROR of what deformation writes. The
    /// partner is the same coat: whatever the producer sets on the primary (the
    /// binding, the root inputs and history, the guide displacements, the body
    /// it ignores for soft intersection, and any field added later) is the
    /// partner's too. What is its own is the tier and its residency, and that
    /// list is short and stable. The first version mirrored instead, and missed
    /// the body: the outgoing tier's soft intersection faded it at the skin.
    ///
    /// The roots are not copied: `primary` keeps its array and `partner` views
    /// it (CrossFadeRootTransforms).
    inline void AdoptGroomCrossFadePrimary(GroomStrandRequest& partner, GroomStrandRequest& primary)
    {
        GroomStrandRequest own = std::move(partner);
        TArray<GroomRootTransform> roots = std::move(primary.RootTransforms);
        partner = primary;
        primary.RootTransforms = std::move(roots);
        partner.CrossFadeRootTransforms = primary.DrawnRoots();
        partner.CrossFadeRole = own.CrossFadeRole;
        partner.CrossFadeThreshold = own.CrossFadeThreshold;
        partner.RestStreamHeld = own.RestStreamHeld;
        partner.Lod.Representation = own.Lod.Representation;
        partner.Lod.VisibilityStep = own.Lod.VisibilityStep;
        partner.Lod.VisibilityFraction = own.Lod.VisibilityFraction;
        partner.LodLevel = own.LodLevel;
        partner.Build = own.Build;
        partner.StreamingKey = own.StreamingKey;
        partner.StreamingEntityKey = own.StreamingEntityKey;
        partner.StreamingRequestedStrands = own.StreamingRequestedStrands;
        partner.StreamingRequestedRepresentation = own.StreamingRequestedRepresentation;
        partner.StreamingFallback = own.StreamingFallback;
        partner.StreamingEnabled = own.StreamingEnabled;
        partner.StreamingFloor = own.StreamingFloor;
        partner.StreamingPending = own.StreamingPending;
    }

    /// The cross-fade lane every shader that rasterises a groom tier reads
    /// (#1612): x = the incoming tier's share t, y = the role (0 none, 1
    /// incoming keeps h < t, 2 outgoing keeps h >= t). (1, 0) draws every
    /// fragment, which is every request that is not fading. A threshold that is
    /// not a usable number draws the tier whole rather than dropping it.
    [[nodiscard]] inline glm::vec4 MakeGroomCrossFadeLane(const GroomStrandRequest& request) noexcept
    {
        if (request.CrossFadeRole == GroomCrossFadeRole::None)
        {
            return { 1.0f, 0.0f, 0.0f, 0.0f };
        }
        const f32 t = std::isfinite(request.CrossFadeThreshold) ? std::clamp(request.CrossFadeThreshold, 0.0f, 1.0f)
                                                                : 1.0f;
        return { t, static_cast<f32>(request.CrossFadeRole), 0.0f, 0.0f };
    }

    /// The drawn roots on the CPU (#1533 E1): the request's own transforms when
    /// the producer evaluated them, otherwise `curves` (BASE curve indices, or
    /// every curve for std::nullopt) evaluated into `scratch` from the inputs the
    /// producer handed over, every other entry a default (Valid false) one.
    /// Indexed by curve and spanning the groom either way, so a caller indexes it
    /// exactly as it indexes `RootTransforms`.
    ///
    /// A caller that already holds the curves it draws (a stream's root slots)
    /// passes them; one that would have to walk the groom to find them passes
    /// std::nullopt, because on a 410k-curve coat that walk costs more than
    /// evaluating every root in parallel.
    ///
    /// `onlyCurvesDefined`: the caller reads `curves` alone, so only those
    /// entries of `scratch` are reset and written (EvaluateGroomRootTransforms).
    /// `skinScratch` is the caller's own (GroomEvaluationScratch.h).
    [[nodiscard]] inline std::span<const GroomRootTransform> GroomCpuRootTransforms(const GroomStrandRequest& request,
                                                                                    std::optional<std::span<const u32>> curves,
                                                                                    TArray<GroomRootTransform>& scratch,
                                                                                    GroomSurfaceSkinScratch& skinScratch,
                                                                                    bool onlyCurvesDefined = false)
    {
        if (!request.GpuRootFrames || !request.Groom || !request.Binding)
        {
            return request.DrawnRoots();
        }
        (void)EvaluateGroomRootTransforms(*request.Groom, *request.Binding, request.GpuRootInputs, curves, scratch,
                                          skinScratch, onlyCurvesDefined);
        return { scratch.GetData(), static_cast<sizet>(scratch.Num()) };
    }

} // namespace OloEngine
