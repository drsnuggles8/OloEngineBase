# Subsystem notes — renderer, GL layer, shaders, offline capture

> The rules from this guide, without the stories: [notes-renderer.md](notes-renderer.md).

Accumulated gotchas from render-graph passes, the GL wrappers, SSAO/SSR/FSR1, IBL bakes and
offline capture. Reference notes, not failure postmortems — see [README.md](README.md).

Salvaged from worktree-scoped memory (see `docs/process/task-loop.md` Phase 7 for why that is now
the wrong destination).

---

## 1. Offline capture via `Scene::RenderScene3D` — five silently-black traps

Every one of these produces a black result that all CPU/contract tests still pass. Found and fixed
while adding the reflection-probe visual test.

1. **`RenderScene3D` renders into the render graph's own targets, never an externally-bound FBO.**
   Binding your own framebuffer and reading it back gives the cleared (black) buffer. Read via
   `Renderer3D::ResolveFrameGraphFramebuffer(ResourceNames::SceneColor)` — RT0 is the HDR, linear,
   pre-tone-map, pre-TAA radiance, exactly what IBL convolution wants. `ToneMapColor`/`UIComposite`
   are the LDR terminal targets the editor viewport reads.
2. **The first `RenderScene3D` after `OnWindowResize(...)` returns BLACK.** The graph needs one
   throwaway frame to settle into the reallocated targets. To capture cube faces at a probe
   resolution: resize square, render **one warmup frame**, then capture, then restore the size.
   (`RunEditorFrames(cam, 2)` renders two frames for exactly this reason.)
3. **`IBLCache` is keyed by cubemap NAME + dimensions, not content.** A captured cubemap carries a
   constant debug name ("Generated Cubemap"), so its key collides across every bake at the same
   resolution and a hit serves a *previous* bake — even an all-black one. Runtime-varying cubemap
   sources must pass `IBLConfiguration{ .UseDiskCache = false }`. **This one masked the fixes for
   (1) and (2)**: the result stayed byte-identical black because a stale entry from the first broken
   run kept loading.
4. **Force render scale to 1.0 during capture — and restore it with RAII.** `RenderScene3D`
   honours `Renderer3D::SetRenderScale`, so with scale < 1.0 the scene renders into a
   `floor(width*scale)` sub-viewport while a full-texture readback reads the *whole* physical
   texture — you bake a tiny corner image surrounded by un-rendered pixels, with no crash and the
   right buffer size. The old self-bound-FBO path set its own viewport and was immune; the graph
   path is not.

   Save the previous scale, set 1.0, and **restore from a scope guard, not a trailing statement**.
   A capture body is long and has early returns (a failed face, an unresolvable target); a plain
   save-at-the-top / restore-at-the-bottom pair leaks the forced 1.0 into every later frame the
   moment one of them fires. `ReflectionProbeBaker::BakeProbe` currently does the plain form, with
   ~80 lines between set and restore — worth converting when you next touch it. The same guard
   should carry the window-size restoration, which has the identical problem.
   Run Vulkan reflection-probe bakes inside the editor's frame recording callback.
   Submit the warm-up and each face as a graph segment before the CPU reads
   the face. The segment publishes the image layout, consumes the swapchain
   acquire wait once and signals the renderer frame fence before the next
   face needs to reuse an allocator slot. The readback can then borrow the
   just-submitted layout even when the present pass already drew to the window.
5. **Exclude the probe being baked from its own IBL override.** `ApplyReflectionProbeOverride`
   installs the dominant active probe's `m_BakedEnvironment` as the global IBL, so a **re-bake**
   feeds the probe's own previous bake back into the fresh capture — an infinity-mirror artifact
   that compounds every time. Clear `m_Active` for the capture (RAII guard restores it on every
   exit). The first bake is safe on its own; this only bites re-bakes and the editor "Bake" button.

## 2. Drain `glGetError()` before checking it after a readback

A helper doing `glSomeReadback(); if (glGetError() != GL_NO_ERROR) return false;` **must first drain
any pre-existing error** (`for (int g = 0; g < 64 && glGetError() != GL_NO_ERROR; ++g) {}`), or an
error leaked by an unrelated earlier operation in the same context is misattributed and the helper
wrongly reports failure.

Real bug: `OpenGLTextureCubemap::GetFaceData` and `OpenGLTexture2D::GetData` didn't drain. A shadow
pass left a pending `GL_INVALID_OPERATION (0x502)`; the next `IBLPrecompute::ProjectCubemapToSH`
read saw the stale error, returned false, and surfaced as a **spurious all-black cubemap** in
`ProceduralSkyBakeTest` — only in the full suite, and it "self-healed" after one read because
`GetFaceData`'s own `glGetError()` consumed the leak.

> **When a GPU test fails only under suite ordering with an exactly-zero/black readback, suspect a
> leaked GL error misattributed by a readback — not a render bug.**
>
> The technique that cracked it: instrument the suspect path to dump the *inherited* GL state at
> entry and run the full suite. A `glReadPixels` diagnostic *masked* the bug (its `glGetError()`
> cleared the leak) while `glFinish` did **not** — that contrast pinpointed "stale error" rather
> than "timing". Measure inherited state instead of guessing.

## 3. Reassigning `m_RendererID` requires a full teardown of the old handle

Any path that recreates a GL object and reassigns `m_RendererID` (reload / `Invalidate` /
`Finalize`) must first release the previous handle, or every reload leaks the GPU object and
orphans every map keyed by the old id. For a live (non-zero) old id, before `glCreate*` overwrites
it:

- `glDelete*` the old handle **deferred** via `FrameResourceManager::Get().SubmitForDeletion(...)` —
  it may still be referenced by the in-flight frame's command buckets. Mirror the destructor.
- Balance the GPU memory tracker (keyed by the object `this` pointer) — re-`OLO_TRACK_GPU_ALLOC`
  without a matching `OLO_TRACK_DEALLOC` accretes into `m_TypeUsage` on every reload.
- Unregister the old id from every RendererID-keyed side map: `ShaderDebugger`
  (`OLO_SHADER_UNREGISTER`), `GPUResourceInspector::UnregisterResource`,
  `CommandDispatch::InvalidateTextureBinding`.
- Pair `OLO_SHADER_RELOAD_START`/`_END` on the **same (old)** id — START(old)/END(new) leaves the old
  entry stuck at `m_IsReloading = true`.

**Order matters as much as the steps.** Keep the existing handle *and every old-ID registration*
in place while you create and validate the replacement — do not unregister up-front. Only once the
new object is known good: switch `m_RendererID`, re-point the side maps to the new id, then defer
the old handle's teardown (with its matching tracker decrement and reload notification). On a
creation or recompilation failure, change nothing: the old object and all its mappings stay live and
working. Guard the whole teardown on `m_RendererID != 0` so first-time init is a no-op.

> Issue #544 found this independently in **two** wrappers (`OpenGLShader::FinalizeProgram`/`Reload`
> and `OpenGLTexture2D::InvalidateImpl`). Still latent and worth a follow-up:
> `ShaderResourceRegistry` is keyed by RendererID and is **not** re-pointed on reload —
> `ShaderLibrary::ReloadShaders` never re-runs `InitializeResourceRegistry`, so `Find(newId)` misses
> after a reload.

## 4. A raw GL id published into global renderer state must be reset every frame

Issue #505 looked diffuse — victims shifted between runs — but a stack capture showed **all 248
errors came from one bind site**. Raw ids published into `Renderer3D` global state
(`WaterSurfaceDepthTextureID`, `PlanarReflectionTextureID`) were cleared only inside the publishing
pass's `Execute()`, but the graph **culls** that pass on no-water frames, so the stale id survived
while churn deleted the owning framebuffer. Reset publications every frame in
`RenderPipeline::PrepareFrame`.

> **The reusable technique:** the GL debug context is synchronous in Debug, so a
> `std::stacktrace::current()` inside `OpenGLMessageCallback` gives file:line of the exact offending
> call — a multi-day diffuse hunt becomes one grep of the test log. That instrumentation is now
> permanent (ERROR-type messages only).
>
> Gotcha found on the way: **MSVC reports `__cplusplus` as 199711L** (the repo doesn't set
> `/Zc:__cplusplus`), so a `__cplusplus >= 202302L` gate silently disabled the stacktrace path —
> check `_MSVC_LANG` too. Also, `GLStateGuard::ApplyCore`'s restore path could itself bind deleted
> VAO/FBO/program names snapshotted at tick entry; it now validates with `glIs*` first.

## 5. Adding a shader binding is three edits, not one

Defining the `ShaderBindingLayout::UBO_*` / `TEX_*` constant is not enough.
`ShaderReflectionBinding.AllProductionShaderBindingsMatchCppLayout` reflects every production
shader and checks each binding against `IsKnownUBOBinding(binding, name)` /
`IsKnownTextureBinding(binding, name)` — `switch` statements matching the index **and** a name
substring pattern. A binding with no `case` fails with "binding N (name='…') is not recognised".

So: the constant, an `IsKnownUBOBinding` case, and an `IsKnownTextureBinding` case (as applicable)
whose pattern matches the GLSL block or sampler name. Inserting a `TEX_*` slot before
`TEX_SHADER_GRAPH_0` bumps that base — fine, all consumers use the constant.

`ShaderUBOSizeConsistencyTest` is gentler: it only checks blocks in its `kKnownBlocks` map, so a
pass-local UBO is simply skipped there.

## 6. There is no geometry shader stage

The pipeline (`#type` markers, shaderc→SPIR-V) supports only `vertex`, `fragment`, `tess_control`,
`tess_evaluation`. There are **zero geometry shaders** anywhere in the project.

Any feature wanting single-pass layered rendering via a geometry shader writing `gl_Layer`
(single-pass cubemap IBL convolution, single-pass point-light shadow cubemaps, layered VR) would
first need the compiler extended. `gl_Layer`-from-vertex-shader is the only alternative and needs
the non-core `ARB_shader_viewport_layer_array`. **Don't assume layered rendering is available.**

## 7. The IBL bake is serial, fragment-bound and cached — by design

`IBLPrecompute` bakes one pass per face. That is deliberate, not a TODO: the engine renders on a
**single GL 4.6 context** so faces can't be submitted from multiple threads; the bake is
**fragment-bound** (up to 2048 samples/texel) so even layered rendering would only cut CPU
draw/FBO overhead (and layered rendering isn't available — §6); and it is a **cold path**, gated
behind `IBLCache` and run once per unique (env, config).

A former `IBLConfiguration::EnableMultithreading` flag promised a parallel bake and was a permanent
no-op read by nothing. **Don't re-add a "fast/parallel IBL bake" knob** — there is no safe
single-context win. If bake latency ever matters, the lever is the SH irradiance path.

> Note `EnableMultithreading` and `UseDiskCache` are **not** hashed into the cache key.

## 8. Adding a pass that writes the scene target or the G-Buffer after `SceneRenderPass`

- **Never copy an attachment into an export; declare the framebuffer write.** `Scene.SceneDepth`,
  `Scene.SceneNormals` and `GBuffer.Velocity` are attachment views: of `SceneColor` on Forward and
  Forward+ (issue #1332), of the G-Buffer on Deferred. A pass that draws geometry declares
  `WriteNewVersion(SceneColor, RenderTarget, …)` (or writes the G-Buffer views), and every reader
  registered after it sees its depth, normals and velocity. Before #1332 the forward exports were
  copies that each late writer had to refresh; groom, water and the GPU-driven batches' velocity did
  not, and their readers got a version from before them. `RenderGraphAttachmentViewExports.*` pins
  the contract and `RenderTargetExportEvidence.EveryExportConsumerReadsTheLastWriteOfItsAttachment`
  checks every consumer of a real frame.
- **A pass that samples an attachment while drawing into the same framebuffer reads a snapshot.**
  That is a feedback loop, so a view cannot serve it: decals, water and soft particles read
  `Scene.SceneDepthSnapshot` / `SceneViewNormalsSnapshot`, made once by
  `SceneAttachmentSnapshotPass`, and the forward AO upsample reads `ForwardAODepth`. A new pass of
  that kind reads one of these, or adds a snapshot node, and documents why. The full list of the
  copies that remain and the reason for each is in
  [render-target-exports-1332.md](../analysis/render-target-exports-1332.md).
- **Declare a snapshot read only on frames that use it.** The read is what keeps the snapshot pass
  alive, and each snapshot is a full-screen copy. ParticleRenderPass first declared it whenever it
  had a render callback, which the Scene installs on every frame, so every Forward frame paid
  8.3 MB for no reader. It now latches "a soft system asked" into its declaration key
  (`AcquireSceneDepth`). Pin the frame without the use too: `OnlyASoftParticleSystemHasTheDepthSnapshotMade`.
- **Ordering is by registration order.** A reader is ordered after every writer of the framebuffer
  registered before it, and before a later versioned rewrite of it: a read of a view counts against
  its base name. Register a geometry writer before the readers that must see it. The
  "registration order changed derived dependency result" log lines are order-sensitivity
  *diagnostics*, not errors.
- **Count the copies with `OLO_RG_COPY_LEDGER=1`.** It logs every image copy and blit a frame issues,
  by pass, with bytes, and marks a copy into a graph resource the pass never declared.
- **Declare exports unconditionally (handle-gated), never gated on per-frame work count.** Runtime
  toggles flip without forcing a graph rebuild, so Setup may not re-run on the flip frame and the
  pass would be left undeclared. Let Execute no-op instead — a no-op frame passes ScenePass's export
  through unchanged.
- **MSAA draw-target rule:** per-sample lighting with samples > 1 → draw into
  `GBuffer::GetFramebuffer()` (multisample; depth still holds occluders there) then
  `GBuffer::Resolve()`. Otherwise draw into `GetSamplingFramebuffer()`. Build any depth-derived
  resource from `GetDepthAttachmentID()` (resolved single-sample), and issue `glTextureBarrier()`
  before sampling depth you just wrote through the fixed-function pipeline.

## 9. `RendererSettings` only reach the live graph through `ApplyRendererSettings()`

Nothing derives live state from the config automatically. With default settings (Forward +
`ForwardPlusAutoSwitch`), `ComputeSettingsDerivedDepthPrepass()` returns **true** while the live
`DepthPrepassEnabled` stays **false** until `Renderer3D::ApplyRendererSettings()` runs.

Call sites: the two settings panels, the `olo_renderer_settings_set` MCP tool, and
`EditorLayer::ApplyRendererSettingsToGraph()` at `OnAttach`, `NewScene`, and both scene-load
finalizers.

> **Two gotchas.** There are **two duplicate scene-load finalizers** — `LoadEditorSceneFile`
> (OpenScene / MCP / auto-save pre-answered) and `LoadSceneInternal` (auto-save recovery modal) —
> each independently copying scene settings into the live renderer. Any live-state push must be
> added to **both**. And **ordering matters**: the scene-load apply must run *after* the scene's
> `PostProcessSettings` are copied live, because `ApplyRendererSettings` rebuilds the graph on an
> `ActiveAOTechnique` change and the scene's technique must already be live or the rebuild is
> skipped.

`ApplyRendererSettings` is safe headless (graph rebuild is null-guarded, ForwardPlus setters no-op
until `Initialize()`).

## 10. Shadow pass: stale CSM matrices don't self-skip

`ShadowRenderPass` used to run at full GPU + ×4-cascade CPU cost with **no light casting shadows**
(70–90% of GPU time in zero-shadow scenes).

`Scene::RenderScene3D` only calls `ComputeCSMCascades` when `dirLight.m_CastShadows`, so with
shadows off the CSM matrices are **stale/identity** — but casters were still submitted (the gate was
the *global* toggle, not per-light) and `Execute()` only checked `IsEnabled()` plus non-empty caster
lists. **The per-cascade frustum-skip doesn't fire, because stale/identity matrices still produce a
frustum that intersects the casters.**

Fix: `ShadowMap::AnyShadowsRequested()`, reading the per-frame UBO flags (reset in `BeginFrame()`,
populated during shadow setup, all **before** the caster-submission loops). Both Scene-side gates
and `Execute` AND it in — Scene skips the CPU list build, and the Execute belt is the root-cause
guard so a caster leaking through any path can never paint a stale map.

> The visual test's shadow metric is the **per-pixel on-vs-off luma difference**, not an absolute
> luma band — a band mis-counts grey geometry and the far checkerboard floor as "shadow".

## 11. SSAO: horizon estimators self-occlude flat surfaces

The old horizon-based SSAO measured horizons in camera-elevation space **without subtracting the
surface tangent**, so flat lit ground self-occluded ~50% at any tilted or grazing view — the whole
floor dimmed at radius 0.5 and went pure black at 1.5. `AOApplyPass` multiplies AO into the whole
composited colour in HDR *before* ToneMap, so it survived tonemap as a large visible dim.

The replacement is a **normal-oriented hemisphere obscurance** estimator: a noise-rotated spiral of
taps in the screen-space radius disk, each tap's view-space position reconstructed from depth,
occlusion = how far the tap sits above the pixel's tangent plane past a cosine bias floor, with a
world-space range falloff and a proximity weight. Flat ground ≈ 1 (unoccluded), creases dark. GTAO
is a separate compute path, untouched.

**Assert AO correctness on the AO buffer via `SSAODebugView`, not the lit frame** — the lit
composite shows only a subtle delta once ToneMap compresses the HDR multiply.

> Shaders load at runtime from `OloEditor/assets/shaders/` **and** are SPIR-V cached under
> `ShaderCachePaths::Root()` (outside the source tree since issue #906, default
> `%LOCALAPPDATA%\OloEngine\ShaderCache`, override via `OLO_SHADER_CACHE_DIR`). The cache key is
> the preprocessed source content, not a filename, so editing a `.glsl` invalidates its own entry
> automatically — no manual delete needed. No C++ rebuild is needed for a shader-only change (UBO
> params living in the test do need one).

## 12. SSR owns its own min-depth HZB

GTAO's HZB graph texture is declared only when GTAO is the active AO technique, but SSR must run
regardless of AO settings — so `SSRRenderPass` holds its own `HZBGenerator` in `ReduceMode::Min`,
generated from scene depth in Execute as an internal texture. `HZB.comp` gained a `u_ReduceOp`
uniform (0 = max/GTAO, 1 = min/SSR); the max path is byte-identical so GTAO is unchanged. A shared
dual-channel pyramid would force HZB generation whenever *either* is on.

**The traversal must reproduce v1's reflection, only faster — not "improve" it.** The marcher is a
screen-space DDA stepping the **view** parameter `t` (so depth is sampled at v1's granularity,
matching v1's grazing reflections) while sizing each empty-cell skip in **local screen pixels** so a
skip never overshoots a cell. Two pitfalls: a view-space depth-plane clamp can't progress the ray in
screen space → periodic banding; an exact-1px screen step (McGuire-Mara) under-samples depth at
grazing → loses the reflection band v1 shows.

Parity was confirmed by restoring the original shader via `git show HEAD:…` and diffing rendered
frames — identical, including v1's inherent grazing stipple.

## 13. FSR1: three port bugs and the reduced-size-target wiring

Porting EASU/RCAS to GLSL:

1. **RCAS luma must be normalised to [0,1]** (`0.5*g + 0.25*(r+b)`), not FSR's "luma×2". The
   peak-range limiter constant `(1, -4)` assumes a ceiling of 1.0; with luma up to 2.0 the limiter
   refuses to sharpen anything brighter than mid-grey. Symptom: sharpening silently disappears on
   bright regions.
2. **The `4*mn-4` contrast-headroom denominator is SIGNED** — negative below mid-grey, positive
   above — so it needs a *sign-preserving* guard. A naive `min(x, -1e-6)` inverts the sharpen on
   everything brighter than mid-grey.
3. **EASU on HDR pre-tonemap misbehaves.** Its edge analysis and negative Lanczos lobe assume
   perceptual [0,1] input, so bright highlights dominate the direction estimate and ring hard. Wrap
   the kernel in a reversible per-channel proxy `t = c/(1+c)` ↔ `c = t/(1-t)`. Dering clamps to the
   local 2×2 envelope (HDR-safe), **not** a `[0,1]` saturate.

The upscale is implemented via **reduced-size targets**, not the DRS "viewport-into-corner" route.
When FSR1 landed, DRS did not work on the deferred path; #1537 made it work since
([dynamic-render-scale.md](dynamic-render-scale.md)), but the band stays the upscaler's mechanism.

> **Two wiring gotchas.** The declaration key must carry `data.PostProcess.Upscale` (it is a
> `FrameGraphDeclarationConfig` field since #1333), or
> toggling upscale never re-declares `EASUColor` / re-sizes the scene band. And EASU's input
> candidate list must **not** include `PostProcessColor` — that alias points at `EASUColor` once
> EASU runs, so EASU would read its own output.
>
> Depth and velocity used to stay reduced, so full-res post passes reading them (DOF, Fog, TAA) got
> bilinear-upscaled reduced depth. `DepthVelocityUpscalePass` (#480) fixed that with a NEAREST
> upscale into `UpscaledDepthVelocity` — see the attachment-drop trap below before trusting it.

**The MRT that came back one attachment short (#772).** `UpscaledDepthVelocity` is declared
`{R32Float depth, RG16Float velocity}` and the pass writes both, but `FramebufferTextureFormat` had
no single-channel float colour member, so `RenderGraph::ToFramebufferFormat` answered `None` for
`R32Float`. The materializer's MRT loop *skips* an unrepresentable attachment rather than failing —
which **re-indexes** every survivor. The pooled framebuffer came back with ONE attachment (the
RG16F velocity, now at index 0), the depth write landed on no attachment at all, and
`CreateFramebufferAttachmentView(…, 0)` — published as `Post.UpscaledSceneDepthTexture` — handed
DOF / Fog / MotionBlur / TAA / ToneMap the **velocity** texture as their depth. Silent on both
backends; only the Vulkan port noticed, and only because its validation layer names unused fragment
outputs. Generalise: **an attachment list is not a set — a dropped entry moves every later index**,
so partial representability is never a safe degradation. The planner now refuses the whole
descriptor (`IsAllocatable` uses `all_of`, not `any_of`) so the pass fails to resolve loudly.

**Fixed, was open:** switching `PostProcessSettings::Upscale` to a non-`Off` mode at runtime used to
produce a fully black frame plus a flood of `GL_INVALID_VALUE … y values exceeds the boundaries`
(id 1281) — GTAO's scratch targets were declared at display res while `AOBuffer` shrank with the
scene band. Fixed in **#504** (every GTAO scratch resource now tracks `sceneBandWidth/Height`). The
*second*, quieter half of the same transition is **#771** — see
[render-pipeline-caches.md](render-pipeline-caches.md).

## 13b. FSR2 temporal upscaling (#684) — what is different from FSR1, and where it hides

FSR2 occupies **exactly the EASU slot**: it turns the reduced-resolution pre-Bloom HDR colour into a
display-resolution one, early, before Bloom/DOF/ToneMap. Everything in §13 about reduced-size
targets, the declaration-key inputs and the "must not list `PostProcessColor` as an input" rule applies
unchanged. `FSR2Color` is the Temporal spelling of `EASUColor` — **exactly one of the two is ever
declared in a frame**, and `Bloom`'s candidate list carries both so name resolution finds whichever
ran.

**The build is Windows-only and that is structural, not laziness.** `cmake/fsr2.cmake` fetches
JuanDiegoMontoya/FidelityFX-FSR2-OpenGL and forces `OLO_WITH_FSR2` OFF everywhere else, because (a)
`ffx_fsr2_gl.cpp` uses `wcstombs_s` / `GetModuleHandleA` / `<Windows.h>`, and (b) the shader
permutations are compiled by `tools/sc/FidelityFX_SC.exe`, a **prebuilt Win32 binary** with no Linux
build. `Platform/OpenGL/OpenGLTemporalUpscaler.cpp` self-guards to a stub, so the pass, its settings
and its policy still compile (and are still tested) on every platform. Two traps in that CMake:
`GIT_SUBMODULES ""` is load-bearing — upstream registers a **multi-gigabyte** `cauldron-media` art
repo — and `SOURCE_SUBDIR` points at a nonexistent directory on purpose, so `MakeAvailable`
populates without configuring upstream's DX12/Vulkan sample apps.

**The failure modes are all "plausible image", which is why the rules live in
`Renderer/Upscaling/TemporalUpscalePolicy.h` as pure functions with a test (`FSR2PolicyTest`) rather
than inline at the call sites.** In rough order of how long each would survive review:

1. **Jitter divided by the display extent instead of the render extent.** The scene renders into a
   viewport of `renderW × renderH`, so one rendered pixel is `2 / renderW` in NDC. Use the display
   width and the jitter shrinks in proportion to the render scale — sub-pixel coverage collapses,
   every accumulated frame sampled the same geometric point, and FSR2 degrades into a blurry
   bilinear upscale **that still looks like a working temporal upscaler**.
2. **Motion-vector scale sign.** The G-Buffer writes `o_Velocity = (ndcCurr - ndcPrev) * 0.5` —
   UV-space, current-minus-previous. FSR2 wants render-resolution **pixels pointing back** to the
   previous position, so the scale is `(-renderW, -renderH)`. A positive scale reprojects the wrong
   way and every moving object trails; the still frame is fine.
3. **`frameTimeDelta` is MILLISECONDS.** It drives lock decay. Passing seconds makes locks expire
   ~1000× too slowly, which reads as heavy ghosting.
4. **`deviceDepthNegativeOneToOne` must be `false` here — and that is not a bug.** The engine's
   projections *are* GL's `[-1, 1]` NDC ones, so the flag looks like it should be true. But FSR2
   samples the depth **texture**, and a GL depth attachment stores WINDOW depth, which
   `glDepthRange`'s default maps as `z_window = 0.5 * z_ndc + 0.5` — precisely the affine remap that
   separates the GL and D3D projection matrices in z. The texture therefore already holds the
   `[0, 1]` device depth FSR2 assumes. The flag would describe a pipeline whose depth *buffer* holds
   `[-1, 1]`, which nothing here does; and this fork rejects it outright
   (`FFX_ASSERT_MESSAGE(params->deviceDepthNegativeOneToOne == false, "OpenGL depth convention not
   yet supported")`), so passing true is a debug assert and a silently wrong transform in release.
5. **The jitter sequence is the UPSCALER's, not the engine's.** FSR2 derives its phase count from
   the render/display ratio (a 67% scale needs ~2.2× the phases of native). Feeding it the engine's
   fixed Halton-16 TAA sequence under-samples exactly the reconstruction it exists to perform.

**Two things must be forced off while it runs, and both are enable-site decisions in
`RenderPipeline`, not settings mutations:** engine **TAA** (running both means TAA resolves an
already-resolved, already-upscaled image whose velocity buffer describes the pre-upscale frame) and
the late **`UpscalerRenderPass`** RCAS (FSR2 runs its own RCAS on HDR before tone mapping — sharpening
again post-tonemap is a second pass over the same edges and rings on high-contrast silhouettes). The
user's `TAAEnabled` / `CASEnabled` settings are left untouched so they return when the technique
changes.

### A third-party GPU dispatch owns the binding namespace it writes to — FSR2's 36% darkening

**Closed.** The symptom was a frame that lost ~36% of its luminance the moment `UpscalerTechnique::Temporal`
was selected, and the cause was **not in FSR2 at all**. Recorded in full because the false trail cost
two rounds of work and every wrong turn is reproducible.

**The mechanism.** FSR2's GL backend binds its own UBOs, textures, samplers and images to *fixed* slot
indices taken straight from the DirectX register numbers in the shader permutations, and never restores
them. Those indices share a namespace with the engine's. `FSR2_BIND_CB_*` resolves to **3, 4, 5, 11, 12,
14 and 18**; `PBR_MultiLight.glsl` has `MultiLightBuffer` at **5** and `ShadowData` at **6**. The
compute-luminance-pyramid pass's `glBindBufferRange(GL_UNIFORM_BUFFER, 5, ...)` lands exactly on the light
UBO. Because **the engine binds those UBOs once rather than per frame**, a single dispatch unlights every
later frame: the forward shader reads FSR2's constants as its light array and every lit surface collapses
to ambient. Fixed by `FSR2BindingScope` in `Platform/OpenGL/OpenGLTemporalUpscaler.cpp`, which captures and
restores the slots FSR2 can touch around the dispatch.

**Why it reads as a temporal-accumulation bug, and why that is the trap.** Frame 0 is *pixel-correct*
(nothing has dispatched yet) and every frame after is *uniformly* darker by a constant factor, flat
forever. That is precisely the signature of a bad history blend, so the whole first two rounds went into
FSR2's accumulate path. **Every one of these was measured inert, and none of them was ever the problem**:
auto-exposure on/off and with an explicit neutral 1.0 exposure texture, RCAS on/off,
`MOTION_VECTORS_JITTER_CANCELLATION`, the jitter Y sign, the projection-jitter sign, a pinned jitter phase,
`DEPTH_INVERTED`, `HIGH_DYNAMIC_RANGE`, `maxRenderSize` display-vs-render, forward vs deferred,
`RectifyHistory` skipped entirely, the reactive factor zeroed, `fKernelBias` forced to its frame-0 value,
`UPSAMPLE_USE_LANCZOS_TYPE` 2 → 0, and forcing **1:1** with no upsampling at all.

**The four measurements that actually found it.** Each one is cheap; the ordering is the lesson.

1. **Bypass the component under suspicion entirely.** A shader probe that dropped *all* of FSR2's temporal
   work and emitted its own *input* by nearest-neighbour still read **73.3** against a native **115.7**.
   That alone exonerates every line of FSR2 — but only because the probe read the input, not the output.
2. **Build the control you have been assuming.** A spatial-upscaler capture at the *same* 0.667 render
   scale read **116.7**. (The MSAA-fallback frame *looks* like a spatial control and is equally dark — it
   is not one, because MSAA-on-deferred is independently broken here. A control has to be clean.)
3. **Measure the engine's own buffer, with no upscaler in the measurement path.** Reading `SceneColor`
   (683×512) directly gave spatial **65.5** vs temporal **31.9**, and the PNG showed the shape: unlit grid
   lines and the clear colour untouched, every *lit* surface crushed. "Lighting is missing", not
   "an upscaler is dark".
4. **Swap the order.** With the temporal capture moved *before* the spatial one, the **spatial** frame came
   out dark too (116.7 → 74.2). The corruption follows the **dispatch**, not the technique. That is the
   measurement that names the bug class, and it is the one the regression test encodes.

**The general rule.** A third-party GPU dispatch that binds by hard-coded slot index is not a pass — it is
a second tenant in the binding namespace, and it will not clean up. Wrap any such dispatch in a
capture/restore of the slots it can touch, sized from the ranges its shaders actually declare and **clamped
to the driver's reported maxima** (`GL_MAX_IMAGE_UNITS` is 8 on plenty of drivers, well under FSR2's 18;
querying past it is `GL_INVALID_VALUE`, and an empty image slot reports format 0, which
`glBindImageTexture` also rejects). `GLStateGuard` is *not* this tool and says so: it documents that
per-slot texture and UBO bindings are deliberately **not** restored, because for an ordinary engine pass
that is ~185 GL calls of pure overhead. The trade-off inverts for a once-a-frame foreign dispatch.

**Guarded by** `FSR2VisualEvidenceTest.DispatchLeavesEngineBindingsIntactForLaterFrames`, which renders
**no FSR2 frame at the point it measures** — it compares a native frame captured before the dispatch with
an identical one captured after. Any future state FSR2 leaks lands there too. Verified to fail (115.7 vs
74.6) with the restore scope removed; a guard that has never been seen to fail is not a guard.

**FSR2's GL sampler/texture units are its macro binding PLUS 8, and that is the whole reason the first
restore missed them.** `cmake/fsr2.cmake` passes `--stb comp 8 --ssb comp 8` (shift texture and sampler
bindings) with `--sib comp 0 --suavb comp 0` (images at 0), because **NVIDIA exposes only 8 image units in
GL** and the images have to fit under that. So `FSR2_BIND_SRV_*` 5, 6 and 7 land on units **13, 14 and
15** — and the macro maximum of 12 lands on **20**. Reading the macros and believing them is what put the
first version of `FSR2BindingScope` at 0..12; unit 13 is `u_ShadowAtlas`. Do not re-derive the range from
FSR2's side at all: size it from the engine's own slot space, which cannot go stale when the shift
changes. Source: the port's author, <https://juandiegomontoya.github.io/porting_fsr2.html>.

**One genuine upstream defect, and one claim of ours that was WRONG.**

1. **REAL: `rw_prepared_input_color` is declared `layout (rgba16)` — UNORM — over a resource created as
   `R16G16B16A16_FLOAT`.** `glBindImageTexture` is called with `GL_RGBA16F`, so the shader's format
   qualifier does not match the bound image and the store is undefined; a UNORM view also cannot represent
   the signed Co/Cg chroma that buffer carries. Worth a PR upstream — the author explicitly accepts them.
2. **NOT A DEFECT, retracted: "`pointSampler` is created, deleted and never bound."** It is true that
   `executeGpuJobCompute` hard-codes `linearSampler` for every SRV, and the earlier version of this note
   concluded that integer SRVs were therefore incomplete and "every fetch returns zero". That does not
   follow. **`texelFetch` ignores sampler state entirely**, and the only integer SRV,
   `r_reconstructed_previous_nearest_depth`, is read exclusively through it
   (`ffx_fsr2_callbacks_glsl2.h`). The author confirms the design: one linear/edge-clamp sampler for the
   `texture*` paths, `texelFetch` for everything else. `pointSampler` is dead code, not a bug. The claim
   was never measured — it was read off the source and asserted, which is exactly the move the rest of
   this section exists to warn against.

**A build trap that voided a whole round of shader experiments, now fixed.** `add_dependencies` orders
targets but does not make the object embedding the SPIR-V depend on the generated headers, and the
permutation command depended only on the pass `.glsl2` and not on the shared `ffx_*.h`. So editing a shader
could regenerate nothing, or regenerate the SPIR-V and relink while the object kept the OLD blobs. Two
different shader edits produced bit-identical frames (74.576736802867472 to 15 digits) before this was
spotted. `cmake/fsr2.cmake` now sets `OBJECT_DEPENDS` and globs the shared headers. **The tell is a result
identical to the last digit** — that is what a no-op experiment looks like, and it is worth checking for
before believing any negative result. The same tell later exposed that `OLO_RG_DISABLE_ALIASING` and
`OLO_RG_POISON_TRANSIENTS` never reached the test process: both "experiments" returned the previous run's
numbers exactly, so both were discarded rather than read as evidence.

**A polarity correction worth not re-deriving:** `ComputeDepthClip` returns **0 when nothing is
disoccluded** (`fWeightSum == 0` falls through to `return 0.0f`). A depth-clip factor of ~0 across a static
frame is CORRECT, not evidence of a broken reconstructed-depth buffer.

### Keep private-array indices literal in GLSL headed for NVIDIA's GL SPIR-V path — that was FSR2's 3x

**The rule.** A fixed-size local array indexed by a loop variable is scalarised by every compiler you
would expect to scalarise it — except NVIDIA's OpenGL SPIR-V front end, which lowers it to *local
memory*, and local memory is device memory. A constant loop bound is not enough; the index has to be
literal by the time glslang sees it. Expand the loop, or pay the VRAM traffic.

**This was FSR2's unexplained "3x slower than expected on NVIDIA".** The port's author measured it on
an RTX 3070, localised it to abnormally high VRAM throughput in the **depth-clip** and **reproject &
accumulate** passes, and guessed the shader compiler generated different code per API. The guess was
right and this is the mechanism: three functions index fixed-size private arrays with a loop
variable — `ComputeDepthClip`, `PreProcessReactiveMasks` and `ComputeUpsampledColorAndWeight`.

Measured here on an RTX 4090, driver 616.64, `FSR2Perf.UpscaleCostPerMegapixelAcrossOutputResolutions`,
min of 5 interleaved runs per arm:

| output | stock | loops expanded | |
|---|---|---|---|
| 1280x720 | 0.214 ms (0.232 ms/MPix) | 0.114 ms (0.123 ms/MPix) | 1.88x |
| 1920x1080 | 0.415 ms (0.200 ms/MPix) | 0.231 ms (0.112 ms/MPix) | 1.80x |
| 2560x1440 | 0.666 ms (0.187 ms/MPix) | 0.366 ms (0.102 ms/MPix) | 1.83x |

AMD quotes FSR2 at ~1.1-1.2 ms for 4K on an RX 6800 XT, about 0.145 ms/MPix on hardware several
times slower. At 0.102 ms/MPix the GL path is now inside that envelope, so the vendor gap is closed
rather than merely reduced — which is what the AMD comparison in #925 existed to establish, and it
was answered without needing AMD hardware.

**The driver IR is the evidence that turns a timing into a diagnosis, and it is one grep.** NVIDIA's
OpenGL disk cache stores each compiled program as text. Point it somewhere private so the cache holds
only this run, then count the local arrays:

```bash
__GL_SHADER_DISK_CACHE=1 __GL_SHADER_DISK_CACHE_PATH=<scratch>/glcache <run the workload>
grep -rao "TEMP lmem0\[[0-9]*\]" <scratch>/glcache | sort | uniq -c
```

`TEMP lmem0[N]` is an N-slot local-memory array. Across the same 43 compute programs, stock gave
`lmem0[31]` x1 (depth clip) and `lmem0[20]` x2 (both accumulate permutations); expanded gives no
`lmem0[31]` at all and `lmem0[4]` in its place — the unrelated deringing array, which is not worth
chasing. **Do not try to attribute a blob to a named pass by grepping it for that pass's uniform
names**: the name tables do not live inside the program segments, so the markers bleed across and
you get five passes all confidently claiming the same array. Diff the two arms instead.

**A second use for that grep: it proves the shader you edited is the one that ran.** The stale-blob
trap documented above ("the tell is a result identical to the last digit") has a positive test now —
if the local-memory shape changed, the new SPIR-V reached the GPU.

**What we ship.** `cmake/fsr2-patches/0001-avoid-nvidia-private-array-spills.patch`, applied to the
fetched tree by `cmake/fsr2-apply-patches.cmake`. It is [upstream PR
#14](https://github.com/JuanDiegoMontoya/FidelityFX-FSR2-OpenGL/pull/14), **still open** — drop the
file when the pin moves past it, and the applier fails the configure loudly if it ever stops applying.

The applier enforces **tree == pin + patches** by restoring the tracked files to the pin *before*
applying, which buys three things an apply-only script gets wrong: it is idempotent (FetchContent
re-runs its patch step on every configure), deleting a patch actually un-patches the tree rather than
stranding edits that exist in no tracked file, and **every hand edit under
`OloEngine/vendor/clang/fsr2gl-src` is silently reverted on the next configure.** Investigate in the
patch file, not in the fetched tree.

**Bumping the pin while a patch is carried has one sharp edge.** The tree is permanently dirty
between configures, so ExternalProject's update step stashes, checks out and pops — and that pops
into a conflict exactly when the patched hunks are the ones that moved, which is the day the fix
lands upstream. The recovery is to delete `OloEngine/vendor/clang/fsr2gl-src` and re-configure, after
deleting the patch file if its change is now in the pin.

**The alternative we did not take.** [Upstream PR
#13](https://github.com/JuanDiegoMontoya/FidelityFX-FSR2-OpenGL/pull/13) attacks the same root cause
from the other end — bypass NVIDIA's SPIR-V front end entirely and compile the `.glsl2` sources
through the driver's GLSL front end at runtime (RTX 3080, whole effect 4.24 ms -> 1.49 ms). It is the
larger win, but it carries an embedded-source generator, an include expander and runtime binding
fix-up; upstream rejected it on maintenance grounds, so taking it means forking. Revisit only if a
residual gap ever justifies that.

**Two levers that were tested and do NOT help.** Recorded so nobody re-runs them:

* **FP16 for the accumulate pass.** The backend disables it on NVIDIA ("reduced occupancy and high
  VRAM throughput") and that looked like stale Turing-era tuning worth revisiting on Ada. Re-enabling
  it made FSR2 **3.4-8.9x SLOWER** at every resolution (1080p: 0.42 -> 1.55 ms). The workaround is
  correct and load-bearing.
* **The `rw_prepared_input_color` `rgba16`-over-`RGBA16F` mismatch.** Performance-neutral (within
  0.5%). Still worth having as correctness — it is undefined behaviour — and it is upstream as PR
  #12, which the pin now includes.

**`useLut` is a dead end, and the reason usually given for it is wrong.** It is gated on
`waveLaneCountMax == 64`. `GetDeviceCapabilitiesGL` initialises that field to 0 but then **overwrites
it with `GL_SUBGROUP_SIZE_KHR`**, so on NVIDIA it is 32, not 0 — the engine logs it as
`FSR2: device supports temporal upscaling (wave size 32-32, fp16 true)`. The reproject pass takes the
reference Lanczos because the device is wave32, exactly as DX12/Vulkan on the same GPU would. Do not
repeat "the GL backend hardcodes it to 0"; that describes an older revision, not the pin.

**#684's acceptance criterion is met, and was already met before this change — the earlier "FSR2
saved nothing" reading was the binding-scope bug below.** At 1920x1080 on the `FSR2Perf` scene, min
of the uncontended interleaved rounds:

| | stock | loops expanded |
|---|---|---|
| native (1.00) | 2.705 ms | 2.706 ms |
| spatial Quality (0.667) | 1.719 ms | 1.721 ms |
| temporal Quality (0.667) | 2.113 ms | **1.928 ms** |
| temporal Balanced (0.59) | 1.862 ms | **1.686 ms** |

Native and spatial are the control and do not move. Temporal Quality goes from saving 21.9% of GPU
frame time against native to saving 28.7%, and the whole-frame delta (0.185 ms) reconciles with the
isolated dispatch delta (0.184 ms) — which is the check that says the two measurements are describing
the same thing. FSR1 spatial is still cheaper in absolute terms and always will be; it does far less.

### A state restore that is free in an isolated test can be the most expensive thing in the frame

`FSR2BindingScope` originally swept the engine's whole binding space — 70 texture units x 3 targets plus
83 UBO slots, ~1000 GL calls per dispatch. It looked free when it was written, because the isolated test
that measured it leaves most units EMPTY and rebinding 0 over 0 is a no-op the driver discards.

Measured once the other renderer tests had run first and the units actually held textures, it cost
**0.55 ms at 1080p and 1.67 ms at 1440p** — more than FSR2's own dispatch, and at 1440p more than triple
it. The signature was a per-pass cost that was reproducible at two DIFFERENT values depending only on what
had run before it in the same process: 0.43 ms isolated, 0.97 ms after the visual tests, both stable
across repeats. That is not noise, and it is worth recognising: **if a measurement is reproducible at two
values, the variable is state, not jitter.** It had also been quietly wrecking the whole-frame benchmark,
which was being blamed on GPU contention.

The fix was to size the restore to the slots FSR2 can actually REACH rather than everything the engine
owns. The reachable set is knowable because the shift is ours: `cmake/fsr2.cmake` passes
`--stb comp 8 --ssb comp 8 --sib comp 0`, so textures and samplers land at macro+8 and images at 0-7.
Sizing from a constant in this repo is sound in a way that sizing from upstream's macros was not — that
was the original bug. Narrowed cost is within ~2.5% of not restoring at all, with the shadow-sampler UB
still at zero.

**A caveat the author documents and we inherit:** OpenGL's `[-1, 1]` NDC depth against FSR2's `[0, 1]`
assumption leaves its depth constants "subtly wrong". The author judged the result "imperceptibly wrong",
suggests `glClipControl` as the fix, and left it open. We pass `deviceDepthNegativeOneToOne = false`
because the backend asserts on anything else — see the note in `FSR2RenderPass`.

**`GL_KHR_shader_subgroup` is a hard requirement of the backend**, not a nice-to-have: its
`GetDeviceCapabilitiesGL` returns `FFX_ERROR_BACKEND_API_ERROR` without it (it also accepts any AMD
vendor string as implying support). A device that lacks it fails `Configure`, the upscaler reports
`DeviceUnsupported`, and the pipeline falls back to the spatial path with a log line — so this shows
up as "FSR2 did nothing on that machine", never as a crash.

**MSAA is a hard guard, not a note.** A resolve has already averaged the per-pixel depth and motion
vectors FSR2 reconstructs from, so the output is soft and crawling rather than wrong-looking.

> **The declaration key must carry the RESOLVED decision (`data.TemporalUpscaleActive`, a
> `FrameGraphDeclarationConfig` field since #1333), not the requested `Technique`.** The decision can flip without any setting moving — the backend coming up,
> MSAA being switched on — and it is what picks whether `FSR2Color` or `EASUColor` gets declared. Hash
> the setting instead and the graph keeps whichever resource was declared when the decision last
> changed, and the upscale silently stops running. Same rule as §13's `Upscale` input, one level down.

**Exposure is the engine's, and FSR2 is told to leave it alone.** `FFX_FSR2_ENABLE_AUTO_EXPOSURE` is
deliberately **not** set: FSR2's auto-exposure bakes its metered value *into* the output, and
`ToneMapRenderPass` (which owns auto-exposure here) runs **after** the upscaler and would then expose
that frame a second time — measured as a pixel-correct first frame followed by a constant ~36%
darkening. Clearing the flag is not enough on its own; with no exposure resource bound the runtime
falls back to its internal one, so the backend also supplies a neutral 1.0 exposure texture
(`OpenGLTemporalUpscaler::EnsureNeutralExposureTexture`) plus `preExposure = 1.0f`. That is the
sanctioned "my colour is already in the space I want it back in" path.

## 14. GPU timer queries

- **`GL_TIME_ELAPSED` scopes must not nest.** `CommandBucket::ExecuteWithGPUTiming` already owns
  per-draw TIME_ELAPSED scopes inside pass execution, so any frame- or pass-level timer must use
  `GL_TIMESTAMP` pairs (`glQueryCounter`) — which is why `GPUPassTimerPool` is timestamp-based.
- **`GPUTimerQueryPool` only calls BeginFrame/EndFrame inside `ExecuteWithGPUTiming`**, which only
  runs while a capture is active. A one-shot capture can therefore never read its own queries at
  same-frame commit — results need a deferred commit or a non-swap readback.
- **GPU query results resolve 1–3 frames late.** Design readback as "previous resolved frame", never
  same-frame. Both of the above were the root cause of "gpuMs always 0.0" in the MCP perf tools.
- `PacketMetadata::m_DebugName` is a **non-owning `const char*`** — point it at strings whose owner
  outlives the frame (e.g. `Submesh::m_NodeName` inside the `MeshSource`).

## 15. Camera-relative rendering cannot fix stored-position ULP

The feature makes `transform * local` and `VP * worldPos` compute near 0, preserving the object's
*internal* geometry. The ECS still holds **f32 world transforms**, so an object at 2^18 has its
translation quantized to ~0.03 regardless.

**When writing a far-from-origin precision test, place geometry at exactly-f32-representable
coordinates** (power-of-two centre, spacing a multiple of the far ULP, all < 2^19) so position
quantization is zero and the only variable is bake precision — the thing the feature changes. With
that, the 2D sprite test gets far_on == near_ref pixel-for-pixel (RMSE 0.000) with the feature on and
clear degradation off (RMSE 15.3). A first version placed sprites at `center + gx*step` computed in
f32 at 262144 and "failed" purely on the position-ULP floor.

> Renderer2D's line path calls `glLineWidth(2.0)`, which raises `GL_INVALID_VALUE` in a GL core
> profile (only 1.0 is guaranteed) and trips the suite's GL-error listener. Any test drawing
> Renderer2D lines/rects must `Renderer2D::SetLineWidth(1.0f)` first.

## 16. A probabilistic driver crash needs A/B experiments, not the stack

Re-opening a scene at runtime hit `EXCEPTION_ACCESS_VIOLATION` in `nvoglv64!DrvPresentBuffers`, with
a stack through `LoadAndRenderSkybox` → `EnvironmentMap::CreateFromEquirectangular` →
`IBLCache::LoadCubemapFromCache` → `OpenGLTextureCubemap::SetFaceDataMip` → `glTextureSubImage3D`.
Crashed within ~3 reloads; fine at editor startup.

The "recycled texture id" theory (low ids on reload vs high at startup) was a **red herring** —
disproved because leaking the old cubemaps so nothing is ever recycled *still* crashed. Also ruled
out by experiment: fence-sync on scene swap, `glFinish` before rebuild, `GL_PIXEL_UNPACK_BUFFER`
unbind, frame-tagged deferred deletion, and mutable `glTexImage2D` storage.

The actual cause was the **client-pointer `glTextureSubImage3D` upload itself** faulting in the
NVIDIA threaded driver during reload churn. Fix: upload faces through a persistent **PBO**. Verified
120 reloads across 4 relaunches with 0 crashes, versus 3–4 reloads to crash for the control.

> **Don't trust the stack's implied cause for a probabilistic GPU-driver crash.** The stack showed
> the upload; *why* it faulted needed env-gated A/B experiments run across **multiple relaunch
> rounds** — a single 20-reload run is too noisy to distinguish signal.

## 17. A post stage after `UICompositePass` has four consumers, and three of them are not the graph

Adding a stage *between* two existing post passes is a well-trodden path:
declare the resource, register the node, and add the name to the downstream
`ReadFirstValidVersionedInputForPass` candidate lists (glsl-shaders.md §9). A
stage added at the **end** of the chain — after `UICompositePass`, which is where
an accessibility remap has to go so the HUD is adapted too (issue #458) — has a
different footprint, and the graph edits are the easy part.

The trap: **the editor viewport is not the backbuffer.** `FinalPass` presents to
the swapchain, but `EditorLayer::UI_Viewport` draws an `ImGui::Image` of a graph
resource it resolves by name, and that name was `UIComposite`. So a stage placed
after UIComposite is correct on the swapchain the editor never shows and
**invisible in the only surface anyone looks at**. Nothing fails; the frame just
never changes, which reads as "my pass isn't running" and sends you into the
render graph.

Four places resolve "the presented image", and all four need the new name at the
top of their fallback chain:

| consumer | site | what breaks if missed |
|---|---|---|
| the graph | `FinalRenderPass::Setup` candidate list | the stage's output is dropped; the frame presents unadapted |
| the editor viewport | `EditorLayer.cpp` `UI_Viewport` | the effect is invisible in the editor |
| MCP screenshots | `EditorLayer.cpp` `mcpContext.CaptureViewportPng` | `olo_screenshot` answers with the pre-stage frame — so your *verification* silently lies |
| frame capture | `RenderGraphFrameCapture.cpp`, the `FinalPass` branch that fills `Source::Backbuffer` | "the image the player saw" is the image from one stage earlier |

The third row is the one that costs a debugging session: the MCP capture and the
visual-evidence fixtures are the instruments you reach for to answer "did it
work?", and until they learn the new name they answer *no* for a reason that has
nothing to do with the pass.

The same applies to the `*VisualEvidenceTest` fixtures, which resolve
`UIComposite` → `ToneMapColor` → `SceneColor` in that order. A new last-stage
test must put its own resource first, or it measures the frame from before its
own stage and every differential assertion passes vacuously against itself.

> **Rule of thumb:** grep `ResolveFrameGraphFramebuffer(ResourceNames::` before
> adding anything to the tail of the post chain. Every hit is a consumer that
> has hard-coded "the last stage" by name.

## 18. The RHI's persistent mapping is WRITE-only — a GPU-visible CPU structure needs host authority, not mapped reads

`RenderCommand::AllocatePersistentUploadStorage` maps with
`GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT` and **no read
bit** (`OpenGLRendererAPI.cpp`), so a CPU read through the returned pointer is
undefined behaviour — and would be a WC-memory perf trap even where it happens
to work. This matters the moment a CPU-maintained structure must also be
readable by shaders: a hash table or link table the CPU probes cannot live *in*
the mapping.

The `Renderer/GPUCache/` substrate (#704) is the worked example of the correct
shape: `GPUCacheStorage`'s `HostMirrored` backing keeps the heap copy as the
single authority for every CPU read/write and write-through-mirrors each
committed mutation into the mapping for shader-side lookup. Two dividends
beyond correctness: CPU probes hit cacheable heap memory instead of uncached
WC pages, and the identical logic runs with `HostOnly` backing — which is what
lets the allocate/evict/split-chain/collision tests run **headless** instead of
skipping without a GL context. Bulk payloads that the CPU only ever writes
(`DeviceMapped` backing) are the one case the raw mapping serves directly.

If you find yourself wanting a READ|WRITE persistent mapping instead, that is a
new RHI entry point across both backends — weigh it against the mirror pattern
first.

## 19. A/B a shader-side renderer change against the live editor without rebuilding

Shaders load from `OloEditor/assets/shaders` at runtime, and the cache key is a hash of the
preprocessed source (issue #906 — `IsCacheStale`'s old mtime check is gone), so a `.glsl` edit
invalidates its own cache entry automatically and costs an editor restart, not a build. That turns
"did this actually change the frame, and by how much?" from an hour of build-mutex queue into about
two minutes:

1. Launch with the MCP diagnostics server and capture a **fixed pose set**
   (`olo_screenshot` takes the pose itself and restores it, so one call per pose).
2. Neutralise the change at its narrowest point — one constant, one function's return — rather than
   reverting the file. For #751 that was `ddgiBounceMargin()` returning `vec3(0.0)`, which is exactly
   the pre-fix behaviour.
3. Restart, capture the *same* poses, restore the shader **from a copy you made first**.
   Never `git checkout --` it (see [shader-ab-restore-pitfall] in the session memory: it wipes your
   uncommitted work).
4. Compare region means in approximate linear luminance (`display^2.2`), not display units — a 4×
   linear change reads as only 1.9× after the gamma encode.

**Include a pose the change cannot possibly affect, and you get the noise floor for free.** For a
DDGI volume that is any surface outside its bounds: the lit-pass sampler still hard-rejects those,
so that pose must reproduce exactly. It came back at ×1.000/×1.001 across two independent editor
launches — which is what licensed reading the ×1.04–1.09 elsewhere as real rather than as jitter.
Without such a control you are guessing, and
[live-verification-noise-floor.md](live-verification-noise-floor.md) is the longer version of why
that guess is usually wrong.

The same trick has a headless twin: a shader-only fix can be re-measured by re-running the test
binary, with no relink at all. Only C++ changes need the mutex.

## 20. A scene's `PrecipitationSettings` block must be COMPLETE, because the struct defaults are snow

`WeatherSystem::ApplyBlended` writes only `Enabled` and `Intensity` into the scene's
`PrecipitationSettings` on an ordinary tick. Everything else — fall speed, particle size,
lifetime, rotation, screen streaks, colour — comes from the scene, and is stamped over with
`PrecipitationSettings::GetDefaultsForType(kind)` on **exactly one event**: the blended preset's
`PrecipitationKind` differing from `settings.Type`.

That makes the coherent-looking authoring choice the wrong one. Author `Type: 1` (Rain) to match a
scene whose every weather state rains, and the type switch **never fires** — so the block you
wrote is the block that runs, forever. And `PrecipitationSettings`'s own member initialisers are
**snow**: `GravityScale 0.8`, `NearFieldSpeedMin 0.8`, `NearFieldLifetime 10`, `RotationSpeed 30`,
`FeedAccumulation true`. A partial block ("Type, Enabled, GroundY, and the two screen-effect flags
I care about") therefore renders a squall as drifting, tumbling, slowly-settling flakes tinted
rain-blue. It is plausible enough in a still that it ships.

Two rules:

- If you author `Type` in a scene, author the **whole** parameter set for that type. Copy the
  values out of `GetDefaultsForType` and then override.
- If you author `Type` as something the scene's weather states never produce, the first blend that
  disagrees will stamp the defaults over your block and silently discard every field except the
  seven `ApplyBlended` preserves by hand (`GroundY`, `GroundCollisionEnabled`, `LODNearDistance`,
  `LODFarDistance`, `FrameBudgetMs`, `MaxParticlesNearField`, `MaxParticlesFarField`).

Found authoring Drift's storm leg (#882). The seven-field preserve list is the tell that this seam
was already known to be sharp; the "no switch, so no defaults at all" half is the one that is not
written down anywhere else.

## 21. Distance fog reaches the SKY, so a "clear day haze" veils the whole frame

Exponential fog (`FogMode::Exponential`, the mode most scenes use) is applied by **depth**, and the
skybox is drawn at the far plane. So the fog factor the sky gets is
`exp(-Density * cameraFar)` — at a 2500 m far plane and a density of 0.0009, that is `exp(-2.25)`,
i.e. the sky comes through **about 90% fog colour**. Not the horizon. The whole sky.

The consequence is that a fog density chosen to give distant geometry a pleasant haze also blends
the sky, the ground and every distant object toward one flat colour, and the frame reads as the
"uniform veil" [volumetric-cloud-debugging.md](volumetric-cloud-debugging.md) is about. Everything
still looks *plausible* — it looks like a hazy day — which is why it survives review.

**The tell is night.** Fog colour is authored per weather state and cannot follow the sun, so a
pale-blue daytime fog is still pale blue at midnight. Measured on Drift's first weather pass: the
night sky's mean luma came out at **166 against the noon sky's 68** — the night frame was brighter
than the noon frame, and read as an overcast morning with a few stars in it. The band contract that
caught it (`night sky < 0.4 x noon sky`) is worth having for exactly this reason; the eye accepts
the day frames.

Three things follow:

- **Budget fog against `cameraFar`, not against the distance you want hazy.** If the scene's far
  plane is kilometres out, a density that hazes a 300 m target is already opaque at the sky.
- **A state whose frames span dawn *and* night cannot use a constant-colour fog.** Give the veil to
  the states that are always daylit (overcast, storm, a fog bank) and leave the clear state without
  it, or drive the colour from the time-of-day system.
- **Do not diagnose this by toggling the fog pass over MCP without checking the argument name.**
  `olo_render_toggle_pass` rejects an unknown property and the reply is easy to skim past as
  success — an A/B that never actually disabled the pass sent this investigation through sky
  exposure, turbidity, reflectivity, Fresnel power and IBL intensity first, none of which moved the
  frame, because none of them was the cause.

Found on #882 (Drift's per-leg weather).

## A scene's serialized settings blocks do NOT reach the renderer through `SceneSerializer::Deserialize` alone

`PostProcessSettings` / `FogSettings` / `WindSettings` / `Snow*` / `PrecipitationSettings`
deserialize into members **on the `Scene`**; the copy into `Renderer3D`'s process-globals
is a separate step that only the editor's scene-open finalizer performs
(`EditorLayer`: seven `Renderer3D::GetXxxSettings() = newScene->GetXxxSettings()`
assignments, then quality tiering, then `ApplyRendererSettingsToGraph()`). Anything that
loads a scene and drives frames *outside* that path — a headless capture, a test that
deserializes into a fixture scene — must mirror those copies itself, or the scene's
SSAO / volumetric-fog / wind authoring silently never reaches the GPU. The failure is
shaped exactly like a missing feature: the frame renders fine, the AO / fog render-graph
resources are simply never declared, and a capture of `AOBuffer` or `FogColor` reports
"unknown render-graph resource". Snapshot-and-restore whatever you copy — these are
process globals, and the next GPU test in the same run inherits them otherwise.

Found on #974 (the benchmark capture entry point; AOBuffer, then FogColor, each failed
this way once).

## A pass that needs "every occluder, on screen or not" must take the DDGI caster funnel

The renderer has three per-instance bounds lists, and only one of them survives both filters a
world-space occlusion term needs:

| source | view-frustum culled? | needs a shadow-casting light? |
|---|---|---|
| the lit submit path (`Renderer3DMeshSubmission`) | **yes** | no |
| `ShadowRenderPass`'s caster lists | no | **yes** (`AnyShadowsRequested()`) |
| the DDGI caster funnel (`Renderer3D::AddDDGICaster`) | no | no |

So a feature whose whole point is geometry the camera cannot see — sphere-proxy AO, a
world-space occlusion volume, anything similar — takes the third. Arm it by making
`Renderer3D::IsDDGICollectingCasters()` answer yes for your consumer (that flag is what makes
`Scene.cpp` build the casters at all) and keep what you need inside `AddDDGICaster`. Both are in
`Renderer3DState.cpp`, so this costs no edit to `Scene.cpp` or to the submit path.

Two traps in the other two rows. The lit path culls before the bounds exist, so harvesting from it
gives you exactly the occluders that just left the frame — the failure is invisible, because the
term simply fades as the object exits. And `ShadowRenderPass` looks like the obvious source right
up until an artist turns shadow casting off, at which point the occlusion silently goes with it;
`SubmitDDGICasterIfCollecting`'s own comment already states the principle ("geometry must occlude
and bounce GI even in a shadows-off scene"), which is why the DDGI list is the one that holds.

Two properties come attached: the funnel is opaque-only and skips skinned meshes. For a coarse
volumetric proxy that is the right answer on both counts, but say so where the feature is
documented rather than letting it read as a bug.

**Gather in `ConfigurePassesForFrame`, never in the pass's `Setup()`.** `Setup` is
cached behind the declaration key and does not re-run every frame, so a per-frame list built there freezes at
whatever the first frame saw (the same hazard as
[virtual-shadow-map-page-cache.md](virtual-shadow-map-page-cache.md) §5). Arm the collection in
`RenderPipeline::PrepareFrame` (which runs from every `BeginScene` overload, before traversal) and
drain it in `ConfigurePassesForFrame` (which runs in `EndScene`, after traversal and before the
graph executes).

Found on #710 (analytic sphere-proxy ambient occlusion).

## A one-occluder test scene cannot see an accumulation bug

If a term sums or multiplies a per-object contribution, the scene that proves it correct for ONE
object proves nothing about ten. Build the contract scene for the integral and look at a dense real
scene — Sponza, a Drift island — in the live editor before believing the defaults.

Concretely, on #710: 23 green tests and five inspected evidence PNGs, all from a scene with a single
cube, said the analytic sphere-proxy AO term was right. It was — for one occluder. Open Sponza and
the same defaults saturated the entire atrium to near-black, because proxies combine as independent
occluders (the product of their visibilities) and dozens of them were reaching every pixel.

Two rules came out of it, and the second is the one that generalises:

- **A binning cutoff must match the range over which the contribution is non-zero.** #710 binned a
  proxy while it could still contribute `1/12² ≈ 0.7%`. Individually negligible, collectively fatal:
  the product compounds. Set the cutoff from what can still matter, not from what is cheap to test.
- **Where a cull is a HARD test, window the quantity to zero at the same threshold.** Tightening the
  cutoff alone just swaps artefacts — the tile test is binary, so a proxy one texel past it is in
  one tile's list and absent from its neighbour's, and 16×16 tile seams appear the moment the cutoff
  gets tight enough to matter. Fading the contribution to zero at exactly the cull radius makes the
  seam structurally impossible instead of merely small, because whatever the cull drops was already
  worth nothing. That is what lets the cutoff be tight.

And a ceiling on the accumulated result is not a substitute for either. Capping #710's total
occlusion at 0.6 removed the black but replaced it with a flat constant across every enclosed space
— the saturation moved, it did not go away. Fix the accumulation, then keep the ceiling as a bound
for scenes that still need one.

Found on #710 (analytic sphere-proxy ambient occlusion).

## A `UniformBuffer` claims its binding point at CONSTRUCTION, so two of them on one binding is last-created-wins

**Rule:** when two `UniformBuffer`s (or `StorageBuffer`s) can be alive on the same binding point at
once, call `Bind()` before every draw or dispatch that reads one. Writing it with `SetData` is not
enough. `UniformBuffer::Create(size, binding)` issues the `glBindBufferBase` itself, and nothing
rebinds afterwards — so the buffer constructed *last* owns the slot and every `SetData` on the other
one lands in memory no shader reads.

The failure is silent and total: the shader reads whatever the other buffer holds, which for a
freshly created one is zeroes. A camera UBO read as zeroes produces a frame that renders — with a
degenerate view matrix — rather than an error.

Found on #1040. `GaussianSplatVisualEvidenceTest` owned a camera UBO on binding 7 and
`GpuViewOrdering` created its own on the same binding for the cull dispatch. Constructing the
ordering rig silently took the slot, and the CPU-ordered comparison frame drew through a buffer the
test never wrote — 11.7/255 away from the frame it was supposed to match. Both sides now bind
explicitly and the two frames are byte-identical.

Two corollaries:

* **Symmetric binding points are a design smell but a legitimate one.** Sharing binding 7 between the
  cull dispatch and the draw is what guarantees they agree about the camera; the fix is explicit
  binding, not separate slots.
* **Unbind the UBOs too, not just the SSBOs.** `testing-architecture.md` §6.4's rule about leaving no
  buffer on a shared binding point is usually applied to SSBOs and forgotten for UBOs, and bindings
  7 and 8 are `UBO_USER_0` / `UBO_USER_1` — the post-process and motion-blur slots — so a destroyed
  buffer left there is handed to the next pass in the process.
* **A buffer `Renderer3D::Init` creates goes in `RebindPersistentBuffers` as well**, unless
  `CommandDispatch` binds it per draw (camera, material, bone matrices). That list is
  re-bound before every graph run, so a slot something else emptied (deleting a bound buffer reverts
  it to 0; so does a test's cleanup) is back before any shader reads it. Before #1511 each block was
  patched separately after a long run lost it: fog (#446), motion blur, then snow, which lost its
  slot to `GLStateGuardTest` and rendered bare ground in every later snow test.
  `FrameBindingKnockoutTest` empties every UBO and SSBO slot and requires an identical frame.

## Tightening a loop bound moves every guard that was calibrated against it

**Rule:** when you replace a bound with a tighter one, re-read every *other* test written against
the old bound — a work cap, a capacity estimate, a size assert — and either keep it on the quantity
it was calibrated for or move it deliberately and say so in the diff. The new bound is a different
number; a guard comparing against it silently changes verdict, and nothing fails.

`VirtualClusterRaster.comp` walks `floor(bbMin) .. ceil(bbMax)` of a triangle's window-space box and
caps that box at `kMaxTriangleBBox = 128` pixels per axis, as belt-and-braces against a huge
post-projection triangle. Issue #712 snapped the scan to the pixel CENTRES the box can cover —
`ceil(bbMin - 0.5) .. floor(bbMax - 0.5)` — which is about one pixel narrower per axis. Evaluating
the cap on the new box would have shifted its cutoff by roughly two pixels, so triangles spanning
about 129 pixels would newly have been drawn: a real change to the visibility buffer, from a line
nobody edited, in a change whose whole contract was that the buffer stays identical. The cap
therefore still reads the pre-snap box, with a comment saying why.

Two more things that make a sample-grid snap fail silently, both worth copying if you write another:

- **Both bounds are INCLUSIVE, because the edge test accepts a zero edge function.** A pixel centre
  lying exactly on the box boundary is a covered sample. `>` where `>=` belongs drops slivers that
  legitimately touch one sample point, which is invisible in a coverage ratio and shows up only as
  slightly wrong edges.
- **Clamp in float, before the int conversion.** A grazing projection can put a window coordinate
  outside the int range, and `ivec2(hugeFloat)` is undefined in GLSL. Clamping the float first also
  lets the empty case be spelled with legal sentinels (`viewport` on the min side, `-1` on the max)
  so a fully off-screen triangle takes the early out instead of scanning one clamped edge pixel.

**What stayed green:** every CPU test in the suite, and the SW-vs-HW parity test — its coverage
floor is 0.80 by design, because the box cap already nicks the silhouette differently on each
vendor. The detector that does see it is an interior-hole count on the visibility buffer
(`VirtualRasterSubSampleEvidence.SoftwareVisibilityBufferHasNoInteriorHoles`): a watertight mesh
cannot leave an uncovered pixel with covered neighbours all round, so any triangle-level drop —
this reject, the box cap, the near-plane guard — shows up there as a pinhole and nowhere else.

Found on #712 (triangle-level culling in the virtual-geometry raster).

## Adding a world-space 2D component means editing FOUR draw sites, and they do not agree today

`Scene` submits world-space 2D content (sprites, circles, text) from four places, not one. A new 2D
component wired into some of them renders in one mode and silently vanishes in another:

| Site | `Scene.cpp` context | What it drew before #646 |
|---|---|---|
| Runtime, 3D mode | `Renderer3D::SetUICompositeRenderCallback` inside `OnUpdateRuntime` | sprites, circles, text |
| Runtime, 2D mode | the `else` branch of the same `if (m_Is3DModeEnabled)` | sprites, circles, text, particles |
| Editor, 3D mode | `SetUICompositeRenderCallback` inside `OnUpdateEditor` | **text only** |
| Editor, 2D mode | `RenderScene(EditorCamera const&)` | sprites, circles, text, particles |

The third row is the trap. A sprite is invisible in the editor's 3D viewport and always has been, so
"my component doesn't draw in the editor" reads as normal — until someone toggles 2D mode and it
appears. Nothing fails, no log line, and a headless visual-evidence test built on
`RendererAttachedTest` goes through the **editor 3D** path (`EnableRendering` sets 3D mode, and
`RunEditorFrames` drives `OnUpdateEditor`), so it captures the one path most likely to be missing
the call.

So: grep for `Renderer2D::BeginScene` in `Scene.cpp` and account for **every** hit before believing a
2D feature is wired. #646 added `Scene::RenderTilemaps` and called it from all four, which is also
why tilemaps are visible in the editor's 3D viewport while sprites still are not — the inconsistency
in that row is pre-existing and was not widened.

The cheaper way to avoid the trap entirely: keep the per-component draw in a helper that takes the
view-projection, so adding a site is one line rather than a copied loop, and a missing site is
visible as a missing call rather than as an absent loop body.

Found on #646 (2D tilemap / tileset system).

## A texture built in memory is vertically mirrored relative to one loaded from a file

`TextureSerializer::TryLoadRawData` sets `stbi_set_flip_vertically_on_load_thread(1)`
(`Asset/AssetSerializer.cpp`), so a decoded image arrives **bottom picture row first**. GL puts the
first row in memory at `v = 0`, which means for a real asset:

    picture bottom -> v = 0        picture top -> v = 1

A texture assembled by hand and pushed through `Texture2D::SetData` gets **no** such flip — whatever
row you write first is `v = 0`. So a fixture that fills its pixel buffer in the natural
top-row-first order produces a texture that is upside-down compared to the same image on disk.

For a full-surface texture (a noise field, a flat colour, a gradient you only check statistically)
this is invisible. It becomes a real failure the moment the V coordinate carries meaning — a sprite
atlas, a tile atlas, a glyph sheet, a UI nine-slice — because every sub-rect then samples its
vertical mirror. Sampling tile 0 of a 4x4 atlas returns tile 12, and every tile in the frame is
wrong *consistently*, which reads like a deliberate palette rather than a bug.

Two consequences worth internalising:

- **A "did anything draw" assertion cannot see it.** A mirrored atlas fills exactly as many pixels
  as a correct one. #646's non-clear-pixel-fraction check passed at 0.8+ on a completely wrong
  frame; only the per-cell "this cell must carry *this* tile's colour" assertion caught it. If a
  test builds an atlas, it must assert tile *identity*, not tile *presence*.
- **When such a test fails, decide which side is wrong before editing either.** The natural reflex
  is to flip the UV maths until the test goes green, which breaks every real asset while making the
  fixture agree with itself. Check what the loader does first; on #646 the production `GetTileUV`
  was correct and the fixture's row order was the bug.

To stand in for a loaded image, emit rows bottom-picture-row first:

```cpp
const u32 imageRow = (height - 1u - memoryRow);   // memoryRow 0 == v 0 == picture bottom
```

Found on #646 (2D tilemap / tileset system).

## An ordered hierarchy of light sources must composite BOTTOM-UP, or every tier needs data it cannot reach

**Rule:** when several passes are competing estimates of *one* quantity — reflections, AO, indirect
diffuse — give each a confidence in `[0,1]`, run the **least** informed one **first**, and let each
later pass `mix()` over the colour it was handed. Pin the bottom tier's confidence at 1. The weights
then telescope to exactly 1 and a double-count is impossible by construction.

The tempting alternative reads the same ordering top-down: let the best tier claim its share and
hand the *residual* down. It is the same algebra and it is much worse to build, because every tier
then needs the per-pixel confidence of every tier above it — which means transporting that
confidence through whatever denoiser chain sits between them.

On #1057 that difference decided the whole shape of the work. The reflection hierarchy is
planar → SSR → ray query → probe/IBL. Read top-down, inserting a ray-query tier under SSR needs
`c_ssr` carried through SSR's five-stage denoiser chain (#708), whose only spare lane — the signal's
alpha — deliberately carries view depth on every path including the early-outs. Read bottom-up, the
new pass simply runs **before** `SSRRenderPass` and writes the colour SSR reads as its base. **Not
one line of the denoiser chain changed.**

Three facts that make this concrete here, and that are easy to miss:

* **SSR's composite is already an "over", not an add.** `PostProcess_SSR.glsl` writes the signed
  delta `(reflection - base) * blend` and the composite adds it, because
  `mix(base, refl, blend) == base + (refl - base) * blend`. So `blend` *is* SSR's confidence and SSR
  already composites correctly over whatever produced its input. Hand it a different input and it
  composites over that, for free. Check for this shape before building a blending mechanism — the
  one you need may already be there under another name.
* **`DeferredLightingShared.glsl` already does the same at the bottom**, with
  `mix(globalPrefilter, probeSpecular.rgb, probeSpecular.a)`. Two of the four boundaries were
  contract-shaped before anyone wrote the contract down.
* **Adding a tier below an existing one is a change to the FRAME ORDER, not to the existing pass.**
  The only edit `SSRRenderPass` needed was one extra name at the head of its input-candidate list.
  Every downstream consumer that names `SSRColor` needs the new name too, though — `Bloom`,
  `ContactShadow`, `EASU`, `FSR2` and the `PostProcessColor` alias chain in `RenderPipeline.cpp` —
  or the tier vanishes on any frame where the pass above it is disabled.

**The byte-identical property comes free and should be stated that way.** "Raster output is
unchanged when the tier is off" is not a test that happens to pass; it is `mix(x, y, 0) == x`. Write
the fallback so a stood-down tier produces confidence exactly 0 rather than a small number, and the
guarantee is structural.

**Where to put a confidence nobody in the production path reads.** The tier debug view *does* need
every tier's confidence at one point in the frame. The SSR chain has TWO alpha lanes and they are
not interchangeable:

| lane | carries | read by |
|---|---|---|
| `SSRSignal` colour `.a` (attachment 0) | view depth | the pre-blur, temporal resolve and post-blur, on every path including the early-outs |
| `SSRGuide` `.a` (attachment 1) | **`c_ssr`, SSR's arbitration confidence** | `PostProcess_SSRComposite.glsl`, tier debug view only |

The guide's `rg` = octahedral normal and `b` = roughness are what the two spatial stages weight by;
its alpha used to hold AO, written on every path and never once sampled, which is why #1057 could
take it for `c_ssr` at zero cost. **It is no longer spare** — that is what the table is for. The
signal's alpha never was.

**Before adding an attachment, check whether an existing one has a lane that is written but never
read** — and when you take one, say so where the next person will look, or the next reuse silently
clobbers a live value.

**A new tier's enable flag MUST reach the render-graph declaration key.** Whether the flag is set
decides whether `PopulateBlackboard` declares the tier's target, which is a TOPOLOGY change. Since
#1333 the pass's `IsEnabled()` is keyed for every pass whose `IsEnableADeclarationInput()` is true (the default; `PlanarReflectionRenderPass` opts out because it declares unconditionally); a gate that is NOT the pass's
`IsEnabled()` must be reported from `AppendDeclarationInputs` or be a `FrameGraphDeclarationConfig`
field ([render-graph-declaration-config.md](render-graph-declaration-config.md)). Miss it and the checkbox arms the pass while the cached
graph still holds the version where the node declared nothing: the node stays culled, `Execute`
never runs, every counter reads a truthful zero, and the feature looks simply absent until some
unrelated resize happens to invalidate the graph. #1056 left a comment warning about exactly this
and #1057 walked into it anyway — it cost a live-session bisect both times. If a pass declares a
resource conditionally, hash the condition.

Found on #1057 (hybrid reflection hierarchy). The contract itself is
[ADR 0020](../adr/0020-reflection-tier-selection-contract.md); `ReflectionTierContractTest` is the
ratchet that keeps the weights summing to one.

## A regenerate-wholesale system must key identity on the generator's INPUT slot, not its output row

Foliage had no per-plant identity because it did not need one: `GenerateInstances` rebuilt every
layer's instance VBO from scratch, so a plant simply WAS its row index. The moment anything
downstream has to say "this plant" across two frames — visibility, residency, LOD state — that
breaks, and it breaks silently, because a renumbered plant renders identically.

**Key identity on what the generator consumes, not what it emits.** Foliage placement is
deterministic in `(layer, grid cell)` plus the handful of parameters that map a cell to an XZ
position, so `FoliageInstanceRegistry` keys an id on exactly that and treats the buffer row as a
projection. Two consequences worth copying:

- **Separate the parameters that MOVE a placement from the ones that merely GATE it.** Density,
  world size and the generator seed change where cell `(ix, iz)` lands, so they go into the key's
  placement signature and changing one retires every id in that layer. The slope gate and the
  splatmap mask only decide *whether* a cell emits — a cell that stops qualifying just fails to
  reappear, so the reconcile retires it with no gate-specific rule. Enumerating the gates in the
  key instead is how you end up with a key that must be updated every time a gate is added.
- **Issue ids from a monotonic counter.** It makes reuse impossible by construction, and it makes
  "is this id retired?" a comparison against the counter rather than a retired-set that grows for
  the life of the process.

## `TerrainData`'s height queries each sync from the GPU — do not call them per cell

`GetHeightAt` and `GetNormalAt` both call `SyncFromGPU()` before sampling (issue #716 made the GPU
heightmap authoritative during authoring). A placement loop that calls both per grid cell therefore
pays two staleness checks per cell **and** cannot run without a GL context, which quietly makes the
whole loop untestable headless.

Read the mirror once with `GetHeightData()` and pass the raw `std::vector<f32>` plus the resolution
down to `TerrainData::SampleHeight` / `SampleNormal` — the same static samplers the members
delegate to, so the sampling convention stays shared. That is what let foliage placement move into
`FoliagePlacement.cpp` and be pinned by a headless L1 test running the real generator.

## Anything derived from the terrain height field needs its own rebuild flag, and they live together

A terrain rebuild set `m_AutoSplatNeedsRebuild` and re-synced Jolt collision, but never marked the
`FoliageComponent` on the same entity — so a procedural reseed or a sculpt left every plant at its
old height, on slopes the new terrain no longer had. The splatmap is a second-order version of the
same thing: it is a density mask for foliage placement, so regenerating it moves plants too.

`Scene.cpp`'s single-tile terrain rebuild now sets all three flags in one place. **If you add
another system that samples the height field or the splatmap, add its flag next to them** — a
derived system with no dirty flag looks correct until the source changes, which is exactly the case
nobody tests.

Found on #1230 (canonical foliage instance identity).

## A material field added to `PBRMaterialUBO` must be declared in all eight GLSL blocks

`PBRMaterialProperties` (std140, binding 2) is declared **eight times** —
`PBR_MultiLight{,_Skinned}`, `PBR_GBuffer{,_Skinned}`, `DepthPrepass_Mask{,Skinned}`,
`VirtualVisibilityResolve` and `include/VirtualGBufferFragment`. There is no shared include: a
nameless std140 block's members are global names, so factoring it out would collide with the other
blocks these same shaders declare.

The trailing member is `uvec4 u_MaterialHeapOffsets[3]`, and it must STAY trailing —
`include/BindlessHeap.glsl` and `CommandDispatch::WriteMaterialHeapOffsets` both index it as the
final block. So a new material field is **inserted before it**, in all eight files. Miss one and
that shader's heap offsets shift by the size of the field you added: every material texture in it
samples a neighbouring descriptor. The shader still compiles, still links, and still draws — with
the wrong albedo, the wrong normal map and the wrong AO, on that pass only.

Two things make this survivable:

- The block carries **two spare `float` pads** for exactly this. Issue #1231 spent them on
  `u_MaterialKind` and `u_SkinProfileSlot`, so the next field costs a fresh 16-byte group.
- `ShaderBindingLayout.h` static_asserts `sizeof(PBRMaterialUBO)`. That catches a C++-side change
  that forgot to update the expectation, but it cannot see GLSL — so the assert tells you the size
  moved, and the eight-file edit is still yours.

`grep -rl PBRMaterialProperties OloEditor/assets/shaders` is the checklist (`-r`: without it
grep is handed a directory, prints `Is a directory` and matches nothing, which reads as "the
block is declared nowhere"). Note the two
`DepthPrepass_Mask*` shaders read only `u_AlphaCutoff` from the block and still have to declare the
whole thing.

Found on #1231 (skin material kind + profile).

## The G-Buffer flags lane

RT2 alpha is an integer carried in RGBA16F. Bit 0 marks unlit, bits 1–2 select the kind,
and bits 3–6 hold the profile slot. Bits 7–10 say what a wet surface soaks up (#2266), for
every kind: 0, what a writer that knows nothing of it leaves, is a sealed surface that takes
the whole gloss. Encode and decode it through `include/WetShine.glsl`. Clamp kind and slot
before encoding. All current combinations fit exactly in half precision, up to 2047: the lane
is full. `GBufferFlagsLaneTest` and `WetSurfaceTest` check it through fp16 storage. An MSAA resolve chooses one sample's flags and averages emissive RGB.
There is no per-material closure index. The skin and foliage tables interpret the slot
according to the kind.

## A two-sided surface's shadow lookup must be biased along the LIT-side normal

Cascaded-shadow sampling offsets the receiver along its shading normal by `ShadowParams.y` metres to
escape self-shadowing acne. That is correct for every surface whose shading normal faces the light —
which is every surface where the reflected lobe is non-zero, and therefore every surface the bias was
designed against.

It is wrong for a **two-sided** surface lit from behind. A backlit leaf's shading normal faces the
viewer and therefore points *away* from the light, so the offset walks the sample point deeper behind
the leaf's own shadow-map depth. The shadow factor collapses to zero, and any term gated on it —
transmission, translucency, a wrap-lighting fill — goes black.

**Pass `faceforward`-style lit-side normal to the shadow lookup**, not the shading normal:

```glsl
vec3 shadowN = (dot(N, L) < 0.0) ? -N : N;   // oloFoliageShadowNormal in include/FoliageSurface.glsl
```

Two things make this safe rather than a special case:

- where `dot(N, L) > 0` it returns `N` unchanged, so ONE lookup serves both the reflected and the
  transmitted lobe and the two can never disagree about whether the pixel is in shadow;
- it is the physically honest query — the shadow test asks whether the face the light actually hits
  is occluded, and that face's normal points at the light.

The symptom when you get it wrong reads as *"the transmission lobe is broken"*, because the lobe is
the only thing visible in that configuration. It is a sign error one function away.

Found on #1234 (foliage leaf transmission).

## G-Buffer RT5 is a free per-pixel lane for a kind-gated scalar, because its alpha is a GATE

RT5 (baked lightmap irradiance) is the one G-Buffer attachment with a **coverage flag** in its alpha,
and both of its readers — `DeferredLighting.glsl` and `DeferredLighting_MSAA.glsl`, and there are only
those two — already gate the whole target on `bakedGI.a > 0.5`. Every writer that is not a lightmapped
receiver writes `vec4(0)`.

So a pass that needs one more per-pixel scalar can put it in RT5's `.rgb` and leave `.a` at 0, and
**no existing reader changes behaviour on any pixel**: a coverage-0 pixel's rgb was already ignored.
That is a materially better trade than the alternatives — RT0.a is metallic, RT1.zw are roughness and
AO, and RT2.rgb is emission that ~10 ReSTIR shaders read, so any of those needs every reader audited.

Two conditions on using it:

- **Gate the READ on something only your writer sets** — the material kind is not enough on its own if
  that kind is authorable on ordinary materials (a mesh material set to `MaterialKind::Foliage` still
  goes through `PBR_GBuffer`, which writes real irradiance there). #1234 gates on the profile SLOT,
  which only a foliage shader ever writes.
- **Know the resolved-MSAA cost.** `GBuffer::Resolve()` average-blits RT5, so a silhouette pixel that
  is part your surface and part a lightmapped receiver averages `yourValue / sampleCount` into the
  irradiance. Bounded and small, but it is not zero, and it is invisible in every non-MSAA capture.

Found on #1234 (per-pixel leaf thickness on the deferred path).

The lanes today, all with coverage 0: `.r` is leaf or skin thickness, `.g` the skin coat's kernel,
`.b` the gloss a far forest loses (`oloTerrainMatte`, #2166). The last one is read on every pixel
without coverage, so any other writer keeps `.b` at 0.

**A SECOND tenant needs a third condition: defer to the lightmap if your writer can be lightmapped.**
#1234 could write the channel unconditionally because a foliage shader never reaches the baked rung —
no foliage surface is lightmapped, so its RT5 was always `vec4(0)`. Skin is not like that: a skin
material goes through `PBR_GBuffer`, which writes *real* irradiance there, so #1242's writer has to
keep the irradiance and drop the thickness wherever `coverage > 0.5`.

Get that priority the wrong way round and you trade a **visible lighting regression** (a lightmapped
surface loses its indirect light and falls through to sky IBL) for a **subtle gain** (a transmission
term), which is the wrong trade in every scene. Write the per-pixel scalar only where the channel was
genuinely unused, and **count the draws you gave up on** — #1242 raises
`SkinTransmissionFallbackReason::DeferredThicknessLaneUnavailable`, so "why is this head's ear
uniformly thick?" has an answer in the log instead of being invisible.

The counter is per SUBMISSION, not per pixel, and that is forced rather than chosen: the shader that
takes the decision cannot log, so the report has to be raised on the CPU by the site that can see
both the material and the draw's lightmap region. Raise it from **every** submission path — #1242
first added it to the serial branch alone, and a batch that merely crossed the parallel threshold
stopped reporting a conflict that was still happening.

The corollary is that a tenancy's range is per tenant and not per channel: foliage's thickness is
unitless `[0,1]` and skin's is millimetres up to 2000. Both fit an RGBA16F half, both clamp on read,
and because the two are gated on different kinds they never have to agree.

Found on #1234, refined on #1242 (per-pixel skin thickness, whose writer *can* be lightmapped).

## Two profile tables can share one G-Buffer slot field, if each is read only under its own kind

The RT2 flags lane's three-bit slot field (bits 3..5) has had two tenants since #1234: the skin
profile slot (`MaterialKind::Skin`) and the leaf profile slot (`MaterialKind::Foliage`). This works
because a pixel has exactly **one** kind, so the two reads are mutually exclusive by construction
rather than by convention.

The rule that makes it safe is the one #1231 already wrote down: *a slot is only meaningful under its
kind*. Writers that go through neither (`Terrain`, `Water`) leave the lane at 0, whose slot bits read
as 0 — and treating that as "profile 0" is the failure both gates exist to prevent.

Keep the two slot-count constants **separate** (`kMaxSkinProfileSlots`, `kMaxFoliageLeafSlots`) even
though they are equal, with a static_assert that they match: aliasing one to the other would make a
future widening of one silently widen the other, and the field can only carry one width.

Found on #1234.

## `Texture2D::Create(path, …)` never returns null — `IsLoaded()` is the only thing that says so

Every overload of `Texture2D::Create` hands back a live `Ref<Texture2D>` on the OpenGL path,
including for a file that does not exist or will not decode. The failure is reported by
`IsLoaded()`, and by nothing else.

So this is not a load check:

```cpp
texture = Texture2D::Create(path, /*srgb=*/false);
if (!texture)                       // never true
    OLO_CORE_WARN("could not load {}", path);
```

and the shader then samples whatever the failed texture object contains. For a tangent-space normal
map that is a normal of roughly `(-1, -1, -1)`; for a thickness or roughness map it is a black
channel, which means "does not transmit" and "mirror" respectively — all three read as the feature
being broken rather than as an asset being missing.

**The rule:** check `IsLoaded()`, log, and then DROP the `Ref`, so the consuming code's
"no map authored" path runs. A fallback that samples a broken texture is worse than one that uses
the authored constant, because only the second is a look somebody chose.

```cpp
texture = path.empty() ? nullptr : Texture2D::Create(path, /*srgb=*/false);
if (texture && !texture->IsLoaded())
{
    OLO_CORE_WARN("leaf map '{}' could not be loaded; shading with the authored constant.", path);
    texture = nullptr;
}
```

Cache the attempt on the PATH, not on the `Ref` being null — otherwise a broken path is re-opened
and re-logged on every regeneration. `FoliageRenderer`'s authored-mesh import already had that shape;
the leaf maps now match it.

Found on #1234 (foliage leaf maps), reviewing code whose null check could never fire.

## Adding a `GPUSceneUnsupportedCategory` is four edits, and `using enum` hides the fourth

A new diagnostics category needs: the enumerator, `GetGPUSceneUnsupportedCategoryName`'s case
(`GPUSceneTypes.h`), a `Renderer3D::ReportUnsupportedGPUScene` call so something actually counts
it, and **`UnsupportedCategoryKey`'s case in `OloEditor/src/MCP/McpRayTracingStats.h`**. Miss the
last one and the MCP stats report the category as `"unknown"`; the arrays are `Count`-sized so
nothing else complains.

**The obvious way to find every switch does not work here.** Grepping
`GPUSceneUnsupportedCategory::<SomeExistingValue>` — the qualified name — finds the enum, the
reporter and a test, and misses the MCP switch entirely, because that function opens with
`using enum` and writes its cases bare (`case Cloth:`). Grep the unqualified enumerator too, or
grep the thing the switch RETURNS (`"cloth"`).

**And do not trust that switch's own comment.** It said a category added without a key "fails to
compile". It does not: `Groom` compiled fine and fell through to the trailing `return "unknown"`.
What catches it is `McpRayTracingStats.EveryDiagnosticsCategoryGetsItsOwnKey`, which is not in any
filter you would think to run while working on the renderer — it went red on the UBSan and TSan
shards instead. The comment now says so.

Corollary, and the reason this cost a CI round: **a targeted `--gtest_filter` structurally cannot
catch a shared-enum change.** Filters built from the subsystem you are editing (`Groom*`,
`GPUScene*`, `*Foliage*`) all passed. When a change touches a type other subsystems switch on,
the filter has to follow the TYPE, not the feature.

Found on #1246 (groom strand visibility), which added the `Groom` category.

## Measure which error term dominates before repairing either of the others

**Build the control that removes the error, and check the image improves, before tuning the
constant that causes it.** `SkinDiffusion`'s screen-space blur approximates subsurface transport
three times over, and the terms are not the sizes their descriptions suggest:

1. the **Burley fit**, which runs narrow above a diffuse albedo of ~0.7 — 35% at the q90 radius at
   the default `ScatterColor`'s red channel;
2. the **support radius**, sized to 99.5% of the *fit*, which therefore holds only 97% of the real
   transport at that same albedo;
3. the **separable projection** — two 1D passes rather than a 2D gather — which has no albedo
   dependence and is never quoted as a number anywhere.

#1361 was filed on (1) and (2), with a documented prior that widening the support was "probably the
whole fix". Both are real and both were measured against a Monte Carlo searchlight walk. Neither is
the dominant term. Judged on a bright small feature against dark skin — the image a *tail* error
shows up in, as opposed to a terminator, which is dominated by tap discretisation — a separable pass
carrying **the walk's own profile, 600 entries a side across its full support**, i.e. (1) and (2)
removed, sits **further** from transport (0.079 of the feature's energy) than the shipped kernel
does (0.056). One term measured ALONE exceeds the total of every term together, which is what
"dominant" means here. (3) over-spreads the core along the axes; (1) and (2) pull energy back in.

So the fix that looked cheap turned out to be a cost with no benefit, and the fix that looked
expensive would have made the image worse — and neither could be known without the control. The
general form: **if the image does not improve when the error is entirely gone, tuning that error
buys nothing.**

Two corollaries that generalise past skin:

- **A support radius carries no energy — the tap WEIGHTS do.** Moving the outer taps further out
  moves a near-zero weight further out and coarsens everything inside them. Widening this kernel's
  support to cover the transport needs 1.8x the radius at a fixed 17 taps, takes the centre tap's
  share of the profile from 0.143 to 0.217 — half again as much of the profile stops being blurred
  at all — and moves the halo by 0.004 of the feature's energy, against the 0.056 it was meant to
  fix.
- **Pick the image from the error's shape, not from the feature's name.** A cumulative response (an
  edge, a terminator) is dominated by where the bulk of the energy sits, so a *tail* error barely
  reaches it; #1255 measured exactly that and it is why the issue named a small bright feature
  instead.

**The sequel, and the reason this rule is not "leave approximations alone".** #1368 extended the
same control to a 2D gather and found the three terms are *coupled*: (3) over-spreads and (1)+(2)
pull back, so repairing either side **alone** is a regression — at the default's red channel,
version 1 measures 0.0558, the gather on the uncorrected profile 0.0607, and the correction through
the separable pass 0.1179. Repairing **both** measures 0.0186. The lesson the first half teaches is
"do not tune a term until the control says removing it helps"; the second half adds **"and measure
the terms TOGETHER, because a control that removes one at a time can report that none of them
matter."** That shipped as `SkinEvaluationModel::IsotropicGather` (version 6).

Measurements: `SkinDiffusionReference` in
[NonlocalTransportReferenceTest.cpp](../../OloEngine/tests/Rendering/PathTracing/NonlocalTransportReferenceTest.cpp);
the decision is recorded on `kSkinDiffusionSupportFraction` in `SkinDiffusion.h`.

## A tripwire test that names a fixed version cannot notice a new one

**Write the guard against what SHIPS, not against the version number you are defending.** #1361
left two errors unrepaired and pinned the decision with
`TheSeparableProjectionOutweighsBothErrorsAtASmallBrightFeature`, whose own comment promised that "a
future change which genuinely fixes the projection fails this test and gets to delete it". #1368
shipped exactly that change. The test stayed **green**, because it built its kernel from a
version-1 profile and went on measuring version 1 after version 6 existed. The tripwire was
retired by hand, two commits later, when someone re-read the acceptance criteria.

A guard is only a guard over the code path it actually evaluates. If the thing being defended can
be superseded by adding a new enumerator, the guard has to reach that enumerator — iterate the enum,
or assert against the value the production path selects, rather than naming a constant.

## Nine copies of a cumulative version list will go stale at the copy no test builds

**When a cumulative `SkinEvaluationModel` list appears in more than one place, make it one named
predicate.** The versions are tested with explicit lists rather than `>=`, deliberately, so a
non-diffusing version cannot inherit diffusion silently — but that safety was being bought nine
times over, and the list went stale three times: #1242 missed the kernel builder, #1243 missed it
again, and #1368 updated eight of nine and missed the **editor inspector's**, which then told an
author a version-6 head was "authored at transport version 0" while it diffused on screen.

The inspector's copy is the one that rots because `OloEditor` is not in the test build, so no
evidence test can reach it. `SkinEvaluatesScreenSpaceDiffusion` and
`SkinEvaluatesThicknessTransmission` are now the single lists, pinned by
`EveryTransportVersionIsClassifiedAndTheClassificationIsWhatRuns` in `SkinDiffusionTest` and
`SkinTransmissionTest` — which iterate to `kSkinEvaluationModelCount` and **count** the classified
versions, so appending an enumerator fails the test without anyone having edited it. The general
rule: an explicit list is a good safety property and a bad copy-paste; keep the list, delete the
copies.

## A full local `ctest` sweep is ~1841 tests and runs for hours

Worth knowing before you reach for one as a pre-push check. Its evidence PNGs land in the
git-ignored `OloEditor/assets/tests/visual/` (#1610), so the only tracked files it can dirty are
goldens a test case writes under the same name; `git checkout -- OloEditor/assets/tests/visual/`
restores those. Never `git add -A` after one.

It is also not the same population CI runs: CI excludes `*VisualEvidence*`, `*Evidence*`,
`VulkanPassSuite.*` and more (the filter is in the sanitizer workflow). So a sweep is the only way
to see those — and a failure in one may be cross-test state rather than a real defect. Re-run the
failing case ALONE before believing it:
`ReSTIRDIVisualEvidenceTest.ArmingTheTierOnANonRTDeviceStaysInsideTheRendererNoiseFloor` fails in a
full sweep and passes in isolation.

## A buffer a shader DECLARES must be published every frame, even when the shader gates its reads

Publish every storage buffer a shader declares, on every frame that shader draws, even if a
uniform tells the shader not to read it. Vulkan checks the declaration, not the read, and logs an
`[error]` for a declared binding with no occupant (#1052).

Forward+ broke this rule (#1394). `ForwardPlusCommon.glsl` declares bindings 9-12 and 18, and the
shaders gate reads on the Forward+ UBO's `Enabled`. `TiledForwardPlus::BindForShading` published
the buffers only while Forward+ was active, and its callers skipped the call otherwise. Early in a
session the slots held **other tenants'** buffers (GPUScene uses 9 and 10, the culler uses 18), so
nothing complained. After the first Deferred or Forward+ frame, `UnbindAfterShading` emptied them,
and every later frame with Forward+ inactive logged five errors per shader.

**Fix both halves.** The first fix changed only `BindForShading`, and its unit test passed while
the live editor still logged the errors. `SceneRenderPass` and `DeferredLightingPass` both wrapped
the call in `if (ShouldUseForwardPlus())`. When a fix lives in a callee, grep its call sites for a
guard that skips it, and verify the fix on the real call path.

## A post-process pass that writes INTO scene colour contaminates every material debug view

`SkinDiffusionPass` adds `blur(aux) - aux` into scene colour in place. Under a material debug view
scene colour holds the AOV, not the composite, so that high-pass landed on the Transmission,
Specular, profile-id and mask views. The Transmission view of a version-1 head, where the term is
exactly zero, showed every crease. `SkinDiffusionRunsThisFrame` (`RenderPipeline.cpp`) now turns
the pass off under every view except Diffuse, and one helper feeds the pass settings, the scratch
declaration and the graph fingerprint. Apply the same check to any other in-place pass.

## A depth-array layer re-pointed onto a smaller framebuffer renders at the layer's extent

The shadow pass owns one framebuffer sized to the cascades and re-points its depth attachment at
array layers: a cascade, then the local-light atlas layer, which is larger (4096 against 1024 at
the defaults). GL rasterises against the attached texture's extent and `glClear` ignores the
viewport, so GL never cared what size the framebuffer object said it was. Vulkan's rendering scope
took its `renderArea`, and the draw front-end its default viewport and scissor, from the
framebuffer's specification, so every atlas tile past the first cascade-sized square rasterised
outside the render area (nothing landed) and the folded whole-atlas clear reached only that square.
With six spots and two point lights, one spot cast a shadow and every other tile sampled uncleared
depth 0.0, which reads as "fully occluded" (#1556, found by the windowless Vulkan
`ShadowAtlasVisualEvidenceTest`; a per-tile depth dump showed tile 0 at 0.985 and every other tile
at exactly 0.0). The scope now records the extent it opened with -- the selected layer's when one
is active -- and `ScopeExtent()` answers it.

## A derivative tangent frame needs the UV Jacobian's sign, and a back face reverses the finished normal

`applyNormalMapTBN` solved `T = dP/dx * dv/dy - dP/dy * dv/dx` and set `B = -cross(N, T)`. That `T`
is `dP/du` times the screen-space UV Jacobian, so its sign follows the triangle's winding on
screen, and that `B` ignores the UVs. With the engine's upright UVs a map's green channel read
inverted on OpenGL. Vulkan's framebuffer y runs the other way, `dFdy` changes sign, and there the
red channel was inverted instead. No test saw it: the probes sampled a flat map or a degenerate
triangle, and the hardware/software virtual raster parity test compares two users of one function.
Multiply both derivative solutions by the Jacobian's sign and take `B` from `dP/dv`; the oracle is
the path tracer's `ReferenceScene::ApplyNormalMap`, which never sees a screen
(`PbrNormalMapTest.TheTangentFrameFollowsTheUvsLikeThePathTracers`).

With a frame that belongs to the surface, a two-sided back face is one step: negate the normal
AFTER mapping (#2155). Negating the vertex normal first keeps the map's xy tilt, so a bump seen
from behind stays a bump. Facing is winding, corrected for a mirrored instance; `dot(N, V)` would
also turn round front faces on a smooth silhouette. A fullscreen pass has no `gl_FrontFacing` of
the triangle: `VirtualVisibilityResolve.glsl` uses the signed area, whose sense flips on Vulkan.

A single-sided mesh with a mirroring transform (`MirrorsWinding`, negative determinant) is drawn by
culling the OTHER side, and the front-face winding stays as it is (#2234): the shaders already
correct `gl_FrontFacing` by the same determinant, so turning the winding too would shade it
backwards. One draw culls one side, so `DrawMeshInstanced` draws the plain and the mirrored members
of a batch apart. The shadow passes do not do this yet: a mirrored caster is still culled as a plain one.

## Material anisotropy is a sampler on the bind, and GL units must give it back

Mesh material maps are filtered anisotropically (#2168): `RendererSettings::MaterialAnisotropy`, set
by the quality tier (Low 2, Medium 4, High 8, Ultra 16) or `OLO_MATERIAL_ANISOTROPY`, read at every
bind. `Renderer/MaterialFiltering.h` lists what takes it and what never does.

It is not a texture parameter, for two reasons: the same texture can also be a sprite or a decal,
and a texture a bindless handle was minted for is immutable, so a changed setting would raise
`GL_INVALID_OPERATION`. All three binding arms take the state from
`HeapBinding::MaterialSurfaceSampler`:

| arm | how the degree reaches the fetch |
|---|---|
| slot path (GL, Vulkan) | `BindTexture(slot, texture, desc)`; GL puts a sampler object on the unit |
| GL bindless heap | the descriptor is minted with it, one per degree in use |
| Vulkan shader heap | the material block's sampler lane, `[2].w` |

**On GL a sampler object on a unit overrides every later texture there.** The engine had none
before. `OpenGLSamplers` owns them: each engine bind sets or clears the unit's sampler together with
the texture, the dispatcher's redundant-bind cache compares the anisotropy as well as the texture,
and `CommandDispatch::ReleaseMaterialSamplers` clears the units when a view ends. A raw
`glBindTextureUnit` in engine code would skip that and sample with a material's state.

A map with a single mip level stays isotropic on every arm. The masked depth prepass must use the
sampler the colour pass uses, or the two alpha-test different values and leave holes.

**Terrain and foliage do not take it.** Terrain layer arrays carry their own degree
(`TerrainMaterial::kLayerAnisotropy`). The terrain virtual texture cannot take more than its page
border allows, because a longer footprint reads the neighbouring page. For the same effect on
foliage, pass `HeapBinding::MaterialSurfaceSampler` at every leaf map bind in
`FoliageRenderer` and `CommandDispatch::DrawFoliageLayer`, in the depth and shadow programs that
alpha-test the same map too, and leave the impostor atlases alone.
