# PSO precaching: requests, readiness and first-use hitches

The rules for the request/readiness contract behind Vulkan pipeline creation (#1345):
[VulkanPipelineBuilder](../../OloEngine/src/Platform/Vulkan/VulkanPipelineBuilder.h) owns the
pipelines and the request ledger,
[VulkanPipelinePrecache](../../OloEngine/src/Platform/Vulkan/VulkanPipelinePrecache.h) decides what to
request and when, and `olo_perf_pipeline_readiness` reports both. What a pass has to declare so its
pipelines are requested without history, and when a mesh waits for one, is in
[pso-pass-declarations.md](pso-pass-declarations.md).

## Rules

1. **A pipeline a draw has to create is a counted, classified miss, never a silent one.** The ledger
   ([PipelineRequestLedger.h](../../OloEngine/src/OloEngine/Renderer/PipelineRequestLedger.h)) sorts
   every draw-time miss into never requested, requested too late (still queued, or in flight on a
   worker) or retried after a failure, and times the draw thread's wait. The first 64 misses of a
   session are logged with the shader and key; the rest are only counted. A draw that finds a
   pipeline a request created is a *prepared first use*: the only outcome with no synchronous
   creation on a recording thread.
2. **Derive every key through `VulkanPipelineBuilder::DeriveGraphicsKey`.** The draw, the request and
   the tests must not disagree about what a key is. Its inputs are the shader identity (a skinned,
   mesh-stage or material variant is its own shader), the root-data layout, the attachment formats
   and count, the sample count, the tessellation patch size, and the blend state only where EDS3
   blend is missing. The render **resolution is not an input**: viewport and scissor are
   `*_WITH_COUNT` dynamic state. Adding a baked axis means adding it to the key, or two
   incompatible configurations share a pipeline (`VulkanPipelineKey.*` pins the separation).
3. **Requests come from pass declarations first, and from the PSO manifest for what no pass
   declares.** Every draw inside a render-graph pass is declared by its pass and requested when the
   frame graph is compiled ([pso-pass-declarations.md](pso-pass-declarations.md)); a compute
   pipeline, whose key has no targets, is requested the moment its shader exists. The manifest
   ([PipelineManifest.h](../../OloEngine/src/OloEngine/Renderer/PipelineManifest.h)) covers the rest:
   it records each key a draw had to create, against the shader's name, stage mask and the
   configuration tag published at the time, and a prepared pipeline's draw refreshes its entry once
   per recording epoch. A shader is requested against all its entries the moment its modules exist
   (construction, hot reload): the selected configuration's entries first, the others after them.
4. **A setting that changes a pass's attachment formats or sample count belongs in the
   configuration tag.** `MakePipelineConfigurationTag` (path, G-Buffer samples, upscaled or native,
   temporal upscale, OIT) is published from `RenderPipeline::CompileFrameGraph`. A setting left out
   of the tag still works, but its keys are prepared speculatively instead of first, and a switch to
   it can land before they are ready. The selected configuration is every tag published within the
   last 8 frames that published any (a viewport and a preview with different settings make two).
   The first tag of a session is selected at once; a new tag joins at the next frame and an old one
   leaves once it has not been drawn for the window. A session that publishes no tag (2D only) draws
   under the empty tag, which is recorded and selected like any other. Readiness claims are withdrawn the moment an
   unselected tag is published.
5. **Never hold the builder lock across `vkCreate*Pipelines`.** The hit path of every recording
   thread shares that lock. A creation claims its key under the lock, snapshots the shader's modules
   and layout on the asking thread, releases the lock for the driver call, then publishes under the
   lock. A second thread that needs the same key waits on the first instead of compiling it again.
6. **Destroy a shader's modules only after `InvalidateShader` or `QuiesceShader` returned.** A queued
   request carries the old module handles, and a worker may be compiling against them right now.
   `InvalidateShader` waits for this shader's creations still in flight (graphics reload, destructor),
   and `QuiesceShader` drops its queued requests and waits too (the compute rebuild, which replaces
   its module before the reload invalidates). A worker's result for a shader invalidated meanwhile is
   discarded (`discardedStale`), never published.
7. **Render-ready means every selected-configuration request is created.** The precache declares a
   shader ready to the ledger only then. A later draw that still needs a pipeline nobody requested
   for that shader is counted as a `readyClaimViolation` and logged, so a readiness claim cannot hide
   synchronous work. A shader the manifest has no entry for under the selected configuration is
   *unknown*, never ready. Its first draw is a counted never-requested miss, recorded, and requested
   ahead from the next session on. The fallback for a draw that arrives first is synchronous
   creation, timed and named `Vulkan::PipelineBlockingCreate` in the CPU scope ring. Only a mesh
   component under the skip policy waits instead
   ([pso-pass-declarations.md](pso-pass-declarations.md) rule 7).
8. **Preparation is budgeted per frame and runs outside every recording region.**
   `VulkanPipelinePrecache::Tick` runs on the render thread after the frame fence and hands the
   workers `OLO_VK_PSO_PRECACHE_JOBS_PER_FRAME` starts (default 4; `OLO_VK_PSO_PRECACHE_WORKERS`
   threads, default 2). The budget does not accumulate, and work over it carries over to the next
   frame. While no frame comes (a packaged runtime compiles and loads for tens of seconds before its
   first frame) the workers refill the same budget every 33 ms themselves, so loading prepares the
   requests on background threads. Nothing ever waits for the queue: a long manifest spreads over
   frames, or over the load, instead of becoming a stall.
9. **On OpenGL "ready" means the program link completed, and nothing more is claimed.** GL has no
   pipeline object. The counters there are compiles, SPIR-V cache hits, links issued, program-binary
   hits and rejects, and uses (a bind, a raw program or handle fetch) that forced an unfinished link
   (`ForceLinkAtUse`, the GL form of a late request; the deliberate synchronous finishes in the
   constructors, `Reload` and `FlushPendingShaders` are not counted). The driver's recompile on a program's first draw under new state has no GL signal; the
   tool lists it as `unmeasurable`, never as zero.
10. **Measure cold against warm in fresh processes with fixed quality.** Point `OLO_SHADER_CACHE_DIR`
    at a copy of a primed cache and delete `vulkan/pipeline_cache.vkpc` (pipeline-cold) and
    `vulkan/pso_manifest.yaml` (request-cold) as the cell needs. Read the counters with
    `olo_perf_pipeline_readiness` (`reset: true` opens a window), and read the frame-time tail from
    the CPU scope ring. `OLO_VK_PSO_PRECACHE=0` is the A/B: no requests, so every first use is a
    synchronous creation.
11. **A packaged game ships the manifest as a seed.** Build Game saves the live manifest, then
    stages the engine seed (rule 12) merged with the machine's `pso_manifest.yaml` as
    `assets/PipelineManifest.yaml` (`StagePipelineManifest`), so a package built on a machine that
    never drew on Vulkan still carries the engine's keys. Only an application
    session reads and writes the machine manifest; a test that builds a `VulkanContext` does not. The runtime merges it under its own
    manifest and requests keys for the shaders its cooked content creates. A seed entry whose shader
    is not in the build is never requested, and neither is one whose targets this device cannot
    create (an attachment format without the attachment feature, a sample count, colour count or
    patch size over the device limits): it is logged once per device and counted as
    `unsupportedSignatures`.
12. **When `EnginePipelineSeedTest` fails, run `python scripts/regenerate-pipeline-seed.py` and commit
    the diff.** `OloEditor/assets/PipelineManifest.yaml` is the checked-in engine seed (#1650): the
    keys the Sandbox start scene and the #1259 acceptance scene draw cold on Forward, Forward+ and
    Deferred under CSM and VSM. Each scene is opened through `SceneTransition::ApplySceneRenderSettings`
    (its own settings plus the project's quality tier), as the editor and runtime open it: a seed
    recorded under a bare fixture's struct defaults (no GTAO, bloom, FXAA or wind) missed 15 keys live.
    The editor (cwd `OloEditor/`) reads it as its shipped manifest, so a first session on a machine
    requests those keys before its first frame. The guard renders the same scene cold from the seed in
    the `--olo-rhi=vulkan` ctest entry `OloEngine-Tests_VulkanPipelineSeed`, on hardware only (lavapipe
    compiles each pipeline at its first draw: one path took 26 min), and fails, naming each key, when a draw needs one the seed lacks: a
    new pass, shader or attachment format changes the keys. Never hand-edit the file; the test also
    rejects one that is not in its normalized form. A shipped manifest that does not parse is logged
    as an error, not a warning. Configurations the seed does not cover (MSAA, upscaling) and content
    outside the engine's scenes are still learned per machine (rule 3); declaring them per pass is #1669.

## Where it lives

- Ledger and counters: `OloEngine/Renderer/PipelineRequestLedger.h`. Manifest and tag:
  `PipelineManifest.*`. Backend-neutral snapshot and shader-preparation counters:
  `PipelineReadiness.h`.
- Vulkan: `VulkanPipelineBuilder.*` (keys, miss path, creation feedback),
  `VulkanPipelinePrecache.*` (collection, workers, readiness). Lifecycle in `VulkanContext`: `Start`
  after device bring-up, `Tick` after the frame fence, `Stop` before `ReleaseAll`.
- Tests: `PipelinePrecacheContractTest.cpp` (device-free), `VulkanShaderPipeline.*` precache cases
  (device), `McpPipelineReadinessTest.cpp`, `EnginePipelineSeedTest.cpp` (the engine seed, its own
  Vulkan ctest entry), `GameBuildPipelineTest.PipelineManifest*` (staging).
