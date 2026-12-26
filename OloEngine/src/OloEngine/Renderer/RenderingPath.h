#pragma once

#include "OloEngine/Core/Base.h"
#include "OloEngine/Renderer/MaterialFiltering.h"
#include "OloEngine/Renderer/MountainShadeQuality.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace OloEngine
{
    // @brief Selects the high-level rendering strategy for the scene.
    //
    // The engine ships Forward, Forward+ and Deferred paths. Deferred reuses
    // the Forward+ tile-culling infrastructure to drive the tiled-deferred
    // lighting pass — selecting Deferred implicitly activates the tile
    // culling compute so the G-Buffer lighting shader can sample per-tile
    // light lists.
    //
    // The enum is intentionally extensible so that future paths
    // (Visibility Buffer, Hybrid RT, etc.) can be added without
    // restructuring the existing pipeline.
    enum class RenderingPath : u8
    {
        Forward,     // Classic forward: all lights via UBO loop (low overhead, < ~8 lights)
        ForwardPlus, // Tiled Forward+: compute-culled per-tile light lists (scales to 256+ lights)
        Deferred,    // G-buffer + tiled deferred lighting (reuses the Forward+ tile-culling compute)

        // ----- Future paths (reserved, not yet implemented) -----
        // VisibilityBuffer, // Visibility buffer + material resolve
        //
        // HybridRT was reserved here for ray-traced shadows/GI and is NOT
        // being promoted (issue #1056). Hybrid ray tracing turned out not to
        // be a PATH: the ray-traced shadow tier keeps the deferred G-Buffer,
        // the deferred lighting shader and every pass around them, and changes
        // only which mechanism answers the visibility question. Encoding that
        // here would multiply the enum combinatorially (Deferred x shadow
        // technique x a future reflections tier) and, concretely, would change
        // the meaning of the ~70 `Path == RenderingPath::Deferred` predicates
        // in the tree, each of which means "is there a G-Buffer" and would
        // silently start answering "no" on the hybrid path.
        //
        // The seam that DID need to exist is OloEngine::ShadowTechnique
        // (Renderer/Shadow/ShadowTechnique.h), on ShadowSettings — the same
        // call Virtual Shadow Maps made, for the same reason. The row stays
        // commented out to record that, rather than being deleted as if the
        // question had never been asked.
    };

    // Every implemented path, in enum order.
    inline constexpr std::array<RenderingPath, 3> kRenderingPaths{ RenderingPath::Forward, RenderingPath::ForwardPlus,
                                                                   RenderingPath::Deferred };

    // The on-disk spelling of a path: a scene's `RenderingPath` key (issue
    // #1601) and a benchmark manifest's `RendererSettings.Path`. One table, so
    // the two files cannot drift apart.
    [[nodiscard]] constexpr const char* ToToken(RenderingPath path) noexcept
    {
        switch (path)
        {
            case RenderingPath::Forward:
                return "Forward";
            case RenderingPath::ForwardPlus:
                return "ForwardPlus";
            case RenderingPath::Deferred:
                return "Deferred";
        }
        return "";
    }

    // Exact, case-sensitive match against ToToken's spellings; nullopt for
    // anything else, so a caller can refuse an unknown value instead of
    // quietly falling back to Forward.
    [[nodiscard]] constexpr std::optional<RenderingPath> TryParseRenderingPath(std::string_view token) noexcept
    {
        for (const RenderingPath path : kRenderingPaths)
        {
            if (std::string_view(ToToken(path)) == token)
                return path;
        }
        return std::nullopt;
    }

    // The accepted spellings, joined, for a refusal message: built from the
    // same table so the message cannot list a different set than the parser.
    [[nodiscard]] inline std::string RenderingPathTokenList(std::string_view separator = ", ")
    {
        std::string list;
        for (const RenderingPath path : kRenderingPaths)
        {
            if (!list.empty())
                list += separator;
            list += ToToken(path);
        }
        return list;
    }

    // @brief Deferred renderer configuration.
    //
    // Exposed in RendererSettingsPanel when Path == Deferred. Full pipeline
    // support (G-Buffer write, lighting, decals, MSAA, OIT) arrives in
    // subsequent phases; the struct ships now so settings can be serialized
    // and so UI controls have a stable target.
    struct DeferredSettings
    {
        // Multisample sample count for the G-Buffer. 1 = no MSAA.
        // Supported values: 1, 2, 4, 8 — validated at G-Buffer creation time.
        u32 MSAASampleCount = 1;

        // Per-sample deferred lighting. When true (and MSAASampleCount > 1),
        // DeferredLightingPass selects the MSAA shader variant and evaluates
        // PBR lighting for every sub-sample, averaging the result. This
        // produces correct anti-aliasing at material boundaries at the cost
        // of roughly Nx shading rate on covered pixels. When false, the
        // G-Buffer is resolved pre-lighting (hardware edge averaging only).
        bool PerSampleLighting = true;

        // Debug view of a single G-Buffer channel (0 = off, 1 = albedo,
        // 2 = normal, 3 = roughness/metallic/AO, 4 = emissive, 5 = velocity).
        u32 DebugChannel = 0;

        // Route decal pass into G-Buffer writes instead of post-lighting.
        bool GBufferDecalsEnabled = true;

        // Enable light-probe contribution to the deferred ambient term.
        // When true, `DeferredLighting.glsl` samples the active light-probe
        // volume's SH coefficients (bound by `Scene::OnUpdateRender`) and
        // blends them trilinearly with the global IBL cubemap. When false
        // (or when no volume is active), the shader falls back to the
        // global IBL cubemap only. Runtime-switchable.
        bool EnableLightProbes = true;
    };

    // @brief Global renderer settings that live alongside PostProcessSettings.
    //
    // Exposed in the editor via RendererSettingsPanel, persisted per-scene
    // or per-project. Controls pipeline-level knobs like the rendering path,
    // culling strategy, and debug overlays.
    struct RendererSettings
    {
        // --- Rendering path ---
        RenderingPath Path = RenderingPath::Forward;

        // --- Culling ---
        bool FrustumCullingEnabled = true;
        // Temporal occlusion culling for single meshes: an entity whose bounding
        // box was hidden when last tested is not drawn, and is tested again every
        // few frames (Occlusion/OcclusionState.h). Off by default: a hidden object
        // comes back a few frames after it is uncovered.
        bool OcclusionCullingEnabled = false;
        // GPU Hi-Z occlusion cull for instanced static geometry (#431). Rejects
        // instances hidden behind the previous frame's depth pyramid before the
        // indirect draw. Off by default — one-frame-latent, so fast camera cuts
        // can briefly pop until the two-pass refinement lands.
        bool HZBOcclusionCullingEnabled = false;

        // --- Depth pre-pass ---
        bool DepthPrepassEnabled = false;

        // --- Mesh LOD selection (issue #711) ---
        // Estimated screen-space error, in pixels, that a generated LOD level may
        // introduce before it is rejected in favour of a finer one. 1 px makes LOD
        // switches imperceptible; larger values are a real performance lever.
        //
        // Applies only to LOD groups carrying generated per-level error
        // (LODGroup::HasErrorData()); hand-authored groups keep their distance
        // thresholds. The pixel estimate scales with render-target height, so this
        // value does NOT need retuning between 1080p and 4K.
        f32 LODPixelErrorThreshold = 1.0f;

        // --- Forward+ tuning (when Path == ForwardPlus or Auto) ---
        bool ForwardPlusAutoSwitch = true; // Auto-switch from Forward to Forward+ at threshold
        u32 ForwardPlusLightThreshold = 8;
        // Lower-bound hysteresis: once Forward+ is active, stay active until
        // the total light count drops to/below this value. Prevents per-frame
        // path oscillation when light counts hover around the upgrade
        // threshold. Ignored if >= ForwardPlusLightThreshold (no hysteresis).
        u32 ForwardPlusLightThresholdDown = 4;
        bool ForwardPlusDebugHeatmap = false;

        // --- Deferred tuning (when Path == Deferred) ---
        DeferredSettings Deferred;

        // --- Realtime DDGI (issue #632) ---
        // Master switch for the realtime probe-relighting pipeline. When off,
        // a Realtime/Hybrid LightProbeVolumeComponent behaves as Baked (the
        // baked SH path stays available); the DDGI passes upload a disabled
        // UBO and do no GPU work. Path-agnostic: DDGI irradiance feeds the
        // ambient ladder of BOTH the deferred and forward(+) lit passes.
        // DeferredSettings::EnableLightProbes remains the master toggle for
        // probe ambient as a whole (baked AND realtime).
        bool EnableDDGI = true;
        // Multiplier on the per-volume capture/relight budgets — the quality
        // tiering hook (Low tier forces DDGI off instead; see QualityTiering).
        f32 DDGIBudgetScale = 1.0f;

        // --- Realtime DDGI cascades (issue #707) ---
        // Camera-centred probe clipmap: N grids centred on the camera, each at
        // twice the previous one's spacing, cross-faded across a blend band.
        // GI then covers a large scene with NO authored probe volume at all,
        // which is the first acceptance criterion of #707.
        //
        // An AUTHORED LightProbeVolumeComponent still wins where one exists —
        // the two are not alternatives to choose between. An author who placed
        // a volume around a specific interior wants that volume's resolution
        // and bounds there, and the cascades cover everywhere they did not.
        bool DDGICascadesEnabled = false;
        // Probes per axis PER CASCADE. Dense storage is CascadeCount *
        // Resolution^3 probes, and the per-probe cost DEPENDS ON THE HIT-CACHE
        // RESOLUTION — which is the thing to state, because quoting one figure
        // without it is how the same field ends up described as both 68 MB and
        // 130 MB in different comments:
        //
        //   irradiance 8x8 RGBA16F x2 (ping-pong)  1024 B
        //   visibility 16x16 RG16F  x2 (ping-pong) 2048 B
        //   radiance   t*t   RGBA16F                512 B at t=8, 2048 B at t=16
        //   hit cache  t*t   RGBA8 + RGBA16F        768 B at t=8, 3072 B at t=16
        //                                          -------
        //   total                                  ~4.3 KB at t=8, ~8.0 KB at t=16
        //
        // The CASCADE path submits t=8 (DDGI::kHitCacheResolutionLow), so the
        // 4 x 16^3 default is ~68 MB. At the 16-texel cache an authored volume
        // uses it would be ~128 MB. PGI's 6 x 32^3 — the figure the issue
        // quotes — is ~0.8 GB at t=8 and ~1.5 GB at t=16.
        //
        // PGI can afford theirs because they RE-TRACE rays per update and store
        // no hit cache at all; this engine's capture is a rasterized hit-point
        // cache (ADR 0007), which is what buys per-frame relighting without ray
        // tracing and what makes the per-probe footprint large. Raise these only
        // with the arithmetic above in hand.
        i32 DDGICascadeCount = 4;
        i32 DDGICascadeResolution = 16;
        // Cascade 0's probe spacing in world units; cascade N is 2^N times it.
        // With the defaults the field reaches +-11 m at 1.5 m spacing and
        // +-90 m at 12 m spacing.
        f32 DDGICascadeBaseSpacing = 1.5f;
        // Fraction of a cascade's half-extent over which it cross-fades into
        // the next. 0 is a hard boundary and shows as a visible step.
        f32 DDGICascadeBlendBand = 0.2f;
        // Sparsity: relight only probes a shaded screen pixel or another live
        // probe's cached hit point asked for. This is what makes a cascaded
        // field affordable — without it every probe in every cascade relights
        // every frame.
        bool DDGISparsityEnabled = true;
        // Variable update rate: relight 1-in-N live probes per frame. Snapped
        // to 1 / 2 / 8 / 16 / 32 / 64 (DDGI::SnapUpdateRate). PGI's default is
        // 8 and so is this one.
        i32 DDGIUpdateRateDivisor = 8;
        // World radius around the camera whose probes are requested every frame
        // regardless of what the screen asked for — the floor under sparsity.
        f32 DDGICameraSeedRadius = 12.0f;

        // --- Multi-animal scheduling budgets (issue #1258) ---
        //
        // The population arbiter that sits ABOVE every per-entity ladder. A
        // groom's own LOD (#1252) and a mesh's own LOD (#711) each read one
        // entity's apparent size and are right about that entity; neither can
        // see that forty of them are asking for full rate at once. These knobs
        // are what shares the frame out between them.
        //
        // THE REAL OPT-IN IS THE COMPONENT, NOT THIS FLAG. An entity is a
        // candidate only if it carries an AnimalBudgetComponent, so a scene
        // authored before this feature renders identically however this is
        // set — which is why the quality tiers may safely turn it on for
        // everyone. This flag is the global kill switch and the A/B control
        // arm for every capture in this feature's evidence; it defaults off so
        // that a RendererSettings built without a tier applied schedules
        // nothing.
        bool AnimalSchedulingEnabled = false;
        // Never coarsen a Hero-role animal. A population that cannot be served
        // with the hero at full rate is REPORTED (AnimalSchedulerStats::
        // BudgetExceeded) rather than absorbed by quietly degrading it, because
        // absorbing it hides the one thing the budget exists to protect.
        bool AnimalProtectHero = true;
        // The whole population's per-frame allowance, in AnimalCostModel's
        // calibrated units (one unit is one microsecond on the calibration
        // machine, so 6000 is a 6 ms slice). The quality tier writes this — see
        // ApplyTieringToRendererSettings.
        f32 AnimalFrameBudgetUnits = 6000.0f;
        // Screen-space bound on a single pose update's displacement. This is
        // what makes a reduced animation tick rate invisible rather than
        // judder: an animal ticked at 1/2^k moves 2^k times as far between
        // poses, which is unnoticeable exactly while it stays sub-pixel.
        f32 AnimalMaxPoseStepPixels = 1.0f;
        // The fewest strands a VISIBLE coat may be built with. A floor, not a
        // target — below it a coat reads as a bald patch rather than as a
        // cheaper coat, which is the "invisible distant coats" failure the
        // issue names and the one an authoring session never sees.
        u32 AnimalMinVisibleStrands = 256;
        // Consecutive frames a coarser allocation must persist before it is
        // taken. Refining is immediate.
        u32 AnimalHoldFrames = 4;
        // The fairness bound: the most consecutive frames any one animal may
        // run below its desired step while a peer sits at its own. Enforced by
        // construction through the service order, not merely checked.
        u32 AnimalStarvationFrames = 8;
        // Weights, normalised, deciding how the allowance splits across the
        // four axes. Per axis rather than one pool so a population that is
        // expensive to simulate cannot eat the allowance that keeps its
        // silhouette.
        f32 AnimalDeformationWeight = 1.0f;
        f32 AnimalSimulationWeight = 1.0f;
        f32 AnimalVisibilityWeight = 1.0f;
        f32 AnimalShadowWeight = 1.0f;

        // --- Virtualized geometry (Nanite-style cluster LOD DAG, issue #629) ---
        // Master switch for the whole virtual-geometry path. Deferred-only regardless (the
        // pass is not even added to the graph outside Deferred), so this is an ADDITIONAL
        // gate, not the only one.
        //
        // When FALSE, a VirtualMeshComponent does not vanish — its MeshSource is submitted
        // through the CLASSIC mesh path instead (Scene.cpp, SubmitMeshSourceClassic). That
        // makes this a true A/B of the two renderers over an unchanged scene, which is what
        // it is for: when virtual geometry is the suspect in a visual bug, flip this and
        // compare, instead of hand-authoring a duplicate scene with the components swapped
        // (which is what debugging the Sponza foliage fringe actually required, and which is
        // its own source of error — a "control" scene that differs in some second, forgotten
        // way proves nothing).
        //
        // Note the classic path has no cluster LOD: the fallback draws the mesh at full
        // source density, so this is a correctness/diagnostic switch, not a performance one.
        bool VirtualGeometryEnabled = true;

        // Composite the active virtual-geometry debug view (cluster id / LOD / overdraw,
        // selected by VirtualMeshRegistry::SetDebugMode) over the lit viewport image.
        //
        // The debug image has always existed; until now it was written ONLY into the
        // "VirtualGeometryDebug" MCP capture target, so a human flipping the Statistics
        // panel's "Debug view" combo saw absolutely nothing change and reasonably concluded
        // the feature was broken. When this is on, the virtual geometry is replaced in-place
        // by its flat debug colour and everything else stays lit — so you can see which
        // objects in a real scene are virtualized, and how their clusters/LODs break down.
        //
        // No effect when the debug mode is Off. Ignored outside Deferred (there is no virtual
        // geometry to visualize there).
        bool VirtualDebugToViewport = true;

        // --- Transparency ---
        // Weighted-blended OIT for transparents (particles, decals). The OIT
        // shaders are path-agnostic — this is exposed at top level so it can
        // be toggled in Forward, Forward+, and Deferred paths.
        bool OITEnabled = false;

        // --- Temporal resolve requests (issue #1429) ---
        // A scene holding a groom on stochastic composition asks for a temporal
        // resolve every frame, and engine TAA runs for it even with the user's
        // TAAEnabled off — otherwise the groom falls back to a hard cutoff that
        // draws no sub-pixel hair and the coat renders bald. Turn this off only
        // to SEE that fallback (a comparison, a capture); it is a diagnostic,
        // not a quality knob, and it is deliberately not persisted.
        bool HonourSceneTemporalResolveRequests = true;

        // --- Bound-coat deformation (issue #1427) ---
        // A groom bound to an animating body is deformed in the strand VERTEX
        // SHADER from a stream built once and a small per-frame buffer. Off
        // rebuilds and re-uploads every deformed strand on the CPU each frame —
        // the path that existed before, kept as the reference the GPU path is
        // measured against. A diagnostic, like the switch above: the two draw
        // the same coat, and only one of them fits in a frame.
        bool GroomGpuDeformation = true;
        // --- Bound-coat roots on the GPU (issue #1533 E1) ---
        // With GroomGpuDeformation on, a coat whose drawn roots need nothing on
        // the CPU has them evaluated by a compute pass (GroomRootFrames.comp)
        // instead of skinned, packed and uploaded by the CPU every frame. Off is
        // the CPU evaluation, kept as the reference. A diagnostic, not persisted.
        bool GroomGpuRootFrames = true;
        // --- Groom detail bias (issue #1616) ---
        // Divides every pixel threshold a groom's detail is chosen by: the
        // GroomLodComponent tier edges and budget curves, the coat shadow's own
        // LOD and the ray-tracing proxy's tier. Above 1 a coat keeps its detail
        // farther away, below 1 it sheds it sooner. 1 is bit-identical to no
        // bias at all. The quality tier writes it (ApplyTieringToRendererSettings)
        // and the console variable OLO_GROOM_DETAIL_BIAS reads and writes this
        // field; it is sanitised where it is applied (SanitizeGroomDetailBias).
        f32 GroomDetailBias = 1.0f;
        // --- Snow surface detail (issue #2165) ---
        // How much of a published snow map's fine shape is shaded: 0 the snow's
        // colour and cover alone, 1 adds relief at one scale and single-scale
        // sparkle, 2 everything. The quality tier writes it.
        u32 SnowDetail = 2;

        // --- Material texture anisotropy (issue #2168) ---
        // Longest side of the footprint a mesh material's 2D maps are filtered
        // over, in samples: 1 is isotropic, where a floor seen at a flat angle
        // falls to a small mip and blurs. Which maps take it, and which never do:
        // Renderer/MaterialFiltering.h. Read at every bind, so a change shows in
        // the next frame. The quality tier writes it
        // (ApplyTieringToRendererSettings) and the console variable
        // OLO_MATERIAL_ANISOTROPY reads and writes this field; it is clamped where
        // it is applied (SanitizeMaterialAnisotropy).
        u32 MaterialAnisotropy = kMaterialAnisotropyDefault;
        // --- Shade between mountains (issue #2173) ---
        // Drawn only for a terrain with a recipe; nothing to pay without one. The
        // quality tier writes it.
        MountainShadeQuality MountainShade = MountainShadeQuality::High;
        // --- Groom LOD cross-fade (issues #1612, #1628) ---
        // Frames a hand-over is dithered across: both tiers are drawn through
        // complementary per-pixel masks while the incoming one's share ramps
        // 0 -> 1 (Groom/GroomLod.h). A tier is a representation AND a
        // visibility step, so a halving of the strand budget fades like the
        // strands -> cards hand-over does. 0 is the hard switch every
        // hand-over was before #1612. Twelve frames is 0.2 s at 60 Hz, which
        // spreads the measured 3.6% hard-switch step to under half a percent a
        // frame while TAA's history still integrates the dither.
        u32 GroomLodCrossFadeFrames = 12;
        // Coats that may cross-fade at once, whatever moved: a halving and a
        // representation hand-over share these slots, and a coat holds at most
        // one. A fading coat draws both tiers, so a transition frame costs at
        // most this many coats' outgoing tiers on top of the steady frame. The
        // dearest window is a halving, whose two tiers draw 1.5x the strands
        // of the finer one: on the dog's 11 m step GroomPass took 1.6-2.0x the
        // finer tier's time across the window (Vulkan, Release), where a card
        // hand-over adds the cards' few percent of the strands. A
        // hand-over past the cap hard-switches, as before, and is reported by
        // name (GroomLodFallbackReason::CrossFadeBudgetSpent). A window
        // already running keeps its slot; new hand-overs take the free ones in
        // scene order.
        u32 GroomLodMaxCrossFades = 4;

        // --- Debug overlays ---
        // Editor-only master switch. Kept process-global with the other renderer
        // debug settings so it survives Edit/Play/Simulate scene copies. Disabling
        // it suppresses every editor-authored viewport overlay, including component
        // gizmos that have no individual RendererSettings toggle.
        bool EditorDebugDrawsEnabled = true;
        bool WireframeOverlay = false;
        bool ShowGrid = true;
        bool ShowPhysicsColliders = false;
        bool ShowLightGizmos = true;
        // World-origin XYZ axis helper (small RGB axes at (0,0,0) plus negative-axis dashes).
        // Frequently mistaken for a light gizmo because the green Y axis reads as yellow in HDR.
        bool ShowWorldAxisHelper = true;
        // Yellow/cyan frustum wireframe drawn at every CameraComponent's transform. Useful when
        // composing scene cameras, noisy when you're just walking around the editor camera.
        bool ShowCameraFrustums = true;
        // Wireframe AABBs around every MeshComponent / ModelComponent entity. Drawn in
        // world space (axis-aligned to world axes, not the entity transform) so the box
        // is the same one used for frustum culling, not a per-instance OBB.
        bool ShowBoundingBoxes = false;
        // Selection outline is populated by EditorLayer rather than Scene, but is
        // part of the same clean-capture contract as the world-space gizmos.
        bool ShowSelectionOutline = true;
        // Audio, fog, streaming-volume and probe-volume authoring gizmos.
        bool ShowComponentGizmos = true;
        // Visualise the per-object screen-space velocity buffer in Forward
        // and Forward+ paths. Ignored in Deferred (which has its own
        // G-Buffer velocity debug channel — DeferredSettings::DebugChannel
        // = 5). When enabled, SceneRenderPass blits the scene FB's RG16F
        // velocity attachment into colour[0] right after scene rendering
        // (pre post-process), so the viewport shows the velocity buffer.
        bool DebugVelocityOverlayForward = false;

        // --- GPU-pushable shader debug draws (issue #725) ---
        // Master switch for the append channels ANY shader can push line / circle
        // / rectangle / AABB / box / cone / sphere primitives into, drawn at the
        // end of the SceneColor chain with one indirect call per type.
        //
        // Off by default and genuinely free while off: the channels collapse to
        // header-only with Capacity == 0, the render pass declares no graph
        // resources, and the GLSL push helpers early-out on one scalar load. The
        // channels do stay allocated + bound while off — that is what makes the
        // guard read defined rather than undefined behaviour on an unbound SSBO.
        //
        // This is the instrument for GPU-driven work: cull decisions, cluster
        // bounds and probe placements are computed on the GPU and otherwise never
        // come back, so the alternative is a debug colour output + reload +
        // screenshot loop.
        bool ShaderDebugDrawEnabled = false;

        // Width, in pixels, of the debug-draw line quads. Every primitive is
        // expanded to screen-space quads rather than GL_LINES (core profile only
        // guarantees line width 1), so this is a real knob.
        f32 ShaderDebugDrawLineWidth = 2.0f;

        // The shipped consumer of the above (issue #725): VirtualClusterCull.comp
        // emits each cluster's world-space cull sphere, colour-coded by which
        // test decided it. Bit field —
        //   bit0 drawn (green) | bit1 frustum-culled (red)
        //   bit2 cone-culled (blue) | bit3 Hi-Z-occluded (yellow)
        // Requires ShaderDebugDrawEnabled AND the Deferred path with virtual
        // geometry present; ignored otherwise.
        u32 ShaderDebugDrawClusterBounds = 0;

        // Emit only every Nth cluster. A Nanite-class scene selects far more
        // clusters per frame than a channel holds, so the honest default is a
        // sub-sample rather than an overflowing prefix of an arbitrary order.
        u32 ShaderDebugDrawClusterStride = 32;

        // ---- Observer camera (issue #726) ---------------------------------
        // Freeze the camera used for culling, LOD selection and Hi-Z; the
        // viewport keeps rendering from the live camera, so flying away shows
        // the frozen cut from outside and anything the frozen camera culled is
        // visibly missing. That missing-ness IS the diagnostic.
        //
        // Lives in RendererSettings so the editor panel, the F3 overlay and MCP
        // all drive one value, but it is deliberately NOT the storage: the
        // authority is Renderer3D::SetCullingCameraFrozen, which snapshots the
        // camera on the transition. ApplyRendererSettings forwards this to it.
        bool ObserverCameraEnabled = false;

        // Draw the frozen frustum as a wireframe box through the shader-debug-
        // draw channel. Requires ShaderDebugDrawEnabled -- the pass that
        // consumes the channel is not even declared otherwise, so this reads as
        // "the frustum never drew" rather than as an error. On by default so the
        // frozen volume is visible the moment the observer is switched on.
        bool ObserverCameraDrawFrustum = true;

        // The structured GPU readback-stats channel (issue #721).
        //
        // ON by default, unlike the debug draws above, and that is a considered
        // difference rather than an oversight. The cost while on is one 144-byte
        // buffer upload, one 144-byte GPU->GPU copy and one fence per frame, plus
        // a handful of atomics in passes that already run thousands — measured at
        // the frame-time noise floor. What it buys is that "the cull dropped
        // instances" and "the shadow page pool ran dry" are visible the moment
        // they happen instead of only when somebody thinks to turn an instrument
        // on. A diagnostic that is off by default is a diagnostic nobody has when
        // the problem appears.
        //
        // Off: the GLSL helpers early-out on one scalar load, no clear, no copy,
        // no fence. The block stays allocated and bound — that is what makes the
        // guard read defined rather than undefined behaviour on an unbound SSBO.
        bool GPUReadbackStatsEnabled = true;
    };
} // namespace OloEngine
