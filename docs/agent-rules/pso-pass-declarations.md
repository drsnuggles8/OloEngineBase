# Pass draw declarations and the skip-while-compiling gate

The rules for requesting Vulkan pipelines from what the render passes declare (#1669) and for
holding a mesh component back while its pipeline compiles (#1651). The request ledger, the manifest
and the readiness claim they build on are in [pso-precache-readiness.md](pso-precache-readiness.md).

## Rules

1. **A pass that draws declares the draw in its `Setup()`.** `builder.DeclareDraw(target, shader)`
   for a shader the pass owns, `builder.DeclareContentDraws(target, lane)` for a pass that replays a
   render stream with whatever program the content submitted
   ([RGBuilder.h](../../OloEngine/src/OloEngine/Renderer/RGBuilder.h),
   [PipelineDrawDeclaration.h](../../OloEngine/src/OloEngine/Renderer/PipelineDrawDeclaration.h)).
   The Vulkan precache requests every declared key when the frame graph is compiled, with no
   manifest and no history. A draw inside a render-graph pass whose key no declaration requested
   still renders, by a synchronous creation, and is counted as an `undeclaredDraw`, logged and named
   by pass, shader and targets.
2. **Declare the targets the draw is recorded into, exactly.** The declared signature has to derive
   the key the draw derives, or the request prepares a pipeline nothing uses. `DrawTargetsOf(handle)`
   gives a framebuffer's attachments; narrow it to the draw buffers the pass selects
   (`WithDrawBuffers`, and `PrepareFullscreenPass` selects `{0}` unless told otherwise), name a
   depth layer of a texture the framebuffer does not own with `WithDepthTexture`, and use
   `ForBackbuffer()` for the swapchain. A colour mask is dynamic state and is not part of the key.
   A pass that changes its draw buffers per draw declares each list it draws with, read from the
   same function its draws use: the deferred decal pass declares each mode's program against
   `DecalGBufferDrawAttachments(mode)`, and declaring the lane against the whole G-Buffer matched
   no decal draw.
3. **A shader chosen by content is noted where the draw is submitted, never mirrored per pass.**
   `Renderer3D::SubmitRenderStreamPacket` notes each packet's program against its stream's lane
   (`Renderer3D::GetPacketProgram`), and the precache crosses the noted shaders with the lane's
   declared targets. A new command type that carries a program gets a case in `GetPacketProgram`; a
   submission that bypasses `SubmitRenderStreamPacket` (`SubmitMeshesParallel` on workers) calls
   `Renderer3D::NoteStreamContent` itself. This is what requests a material new to the project, a
   shader graph or a scene's first terrain.
4. **The declaration check runs across every test in the Vulkan process.** The
   `PipelineDeclarationCheck` listener fails any test during which an undeclared draw was counted, at
   the test's own location, so every scene suite in `--olo-rhi=vulkan` enforces rule 1 for the passes
   and content it exercises. When it names a pass, add the declaration; do not widen a
   `ScopedExpectUndeclaredDraws`, which exists for the negative control alone.
5. **Publish a configuration's declarations before the frame drawn under it.**
   `Renderer3D::ApplyRendererSettings` and the frame graph's first sizing compile the graph
   (`RenderPipeline::PredeclareDraws`) and publish its declarations at once, so the workers start
   on a switched path, MSAA mode or shadow technique before the first frame that needs them. That
   compile runs `ConfigurePassesForFrame` first, because `Setup()` relies on it (a pass created for
   a path just switched to is not wired until it has run; compiling without it crashed), and
   uploads no execution state. A request and its draw in the same frame is counted
   `tooLateQueued`: declared, but created by the draw.
6. **Tag a pass-owned shader that a mesh component is drawn with elsewhere.** The shadow caster
   programs and the depth-prepass twins are declared with `DrawOptions::Content` (`StaticMesh`,
   `SkinnedMesh`), which is how the gate of rule 7 knows a mesh waits for them too.
7. **A mesh component whose pipeline is compiling is skipped whole, before anything is submitted.**
   A scene loop that submits a mesh component constructs a `Renderer3D::MeshPipelineGate`, calls
   `Require` for every material the component will draw with, and submits nothing when `ShouldSkip()`
   says so: not the draws, not the shadow or GI casters, not the ray-tracing records. Asking once
   for the component, ahead of every submission, is what keeps a mesh from appearing with a submesh
   missing or a shadow without a body. Only a key that is requested and not yet created holds a
   component back; a key nobody requested, or one whose creation failed, is created by its draw and
   counted, as before.
8. **The editor creates synchronously; a packaged runtime skips.** The engine default is
   `PipelineNotReadyPolicy::CreateSynchronously`; `OloRuntime` sets `SkipComponent`.
   `OLO_PSO_SKIP_WHILE_COMPILING=1|0` overrides either for an A/B. Every skipped frame is counted per
   entity and reported under `skips` by `olo_perf_pipeline_readiness`. The gate is inert on OpenGL,
   which has no pipeline objects.
9. **Only mesh components skip.** A fullscreen or post pass that skipped its draw would leave its
   output unwritten for the passes after it, and terrain, water, foliage, particles and grooms have
   no component-wide gate; their pipelines are requested (rules 1 and 3) and a draw that arrives
   first creates synchronously, counted as requested too late. The packaged runtime avoids that
   draw with rule 16.
10. **A test that observes compiling frames holds the workers and uses a shader nobody compiled.**
    `VulkanPipelinePrecache::HoldWorkersForTesting(true)` keeps a request queued until
    `PrepareQueued` creates it, so the number of waiting frames does not depend on the machine. A
    pipeline key is derived from shader content, so a second shader object with the same source is
    already created: give each case its own source (`PipelineDeclarationCoverageTest` compiles a
    shader graph with a per-case constant).
11. **Declare a stream pass's lane ahead of its work check.** A pass with nothing submitted to it
    is culled, and until this rule its lane's targets were unknown until the frame its first work
    arrived in. The declarations of a culled pass are published too, so the first decal, water
    surface or overlay reroute is requested from targets already known, and the gate of rule 7 can
    read them a frame early. On Deferred a rerouted mesh was otherwise drawn in its first frame
    instead of waiting.
12. **A system that draws outside the frame graph declares its draws in
    `Renderer3D::AppendBakeDeclarations`.** The environment and sky bakes, the impostor bake and
    the reflection probe's distance capture draw into framebuffers they build from a fixed
    attachment list; the declaration reads the same list (`IBLPrecompute::CubemapBakeAttachments`,
    `ImpostorBaker::BakeAttachments`, `ReflectionProbeBaker::DistanceCaptureAttachments`), never a
    copy, and names a shader the renderer's library loads at init. `Renderer3D::Init` publishes the
    set, because a scene can bake its sky before the first frame graph is compiled. A draw made
    with no renderer at all publishes for itself: the boot progress frame (`ShaderWarmup`) and the
    Vulkan display encode each publish their shader against the backbuffer. The listener of rule 4
    judges only draws inside a pass, so an undeclared bake shows up as a never-requested pipeline: in
    `EnginePipelineColdSessionTest`, in the cold-per-test sweep
    (`OloEngine-Tests_VulkanSceneColdPerTest`, which fails the scene test that made the draw and
    names the shader) and as a `never requested` line in the log. A test that draws with a shader
    of its own into a target of its own says so with
    `PipelineDeclarationCheck::ScopedTestOwnedDraws`.
13. **A pipeline key names targets, not a pass.** Two passes that draw one shader into targets of
    the same formats declare one key, so a draw is undeclared only when every pass that could have
    declared it did not. A negative control has to suppress all of them
    (`RGBuilder::SuppressDrawDeclarationsOfPassForTesting` takes several prefixes), and it must
    render a frame under the fault before the content arrives: a submission is requested against
    the declarations published by the frame before it.

14. **A declaration that names a texture by handle makes that handle a declaration input.**
    `WithDepthTexture` and `ForColorTexture` exist for targets no framebuffer format names (the
    shadow cascade array, the atlas, the VSM raster scope, the fluid splat targets). Such a texture
    is recreated when its settings or size change, and `Setup()` runs again only when the pass's
    `AppendDeclarationInputs` key changes: add the handle to the key, or the declaration keeps
    naming the dead texture and requests nothing. A shadow-settings change mid-session left the
    caster programs undeclared this way. The precache warns once per changed set when declared
    draws cannot name their targets yet, and retries.
15. **The graph publishes its own declarations.** `RenderGraph::Execute` hands the backend what its
    passes declared, so a graph a test or a tool builds without a renderer is covered; the renderer
    publishes earlier, after its compile. With `OLO_VK_PSO_PRECACHE=0` nothing is requested and so
    nothing is judged undeclared.

16. **The packaged runtime opens a scene only once its pipelines exist.** `OloRuntime` notes the
    routes of the scene it is opening (`NoteScenePipelineContent`: terrain, voxel terrain, foliage,
    water, each through the same `Renderer3D::Select*Route` its draw uses) and keeps the loading
    screen, or a running scene with identical render settings, up until `ScenePipelineGate` reads no
    scene program and no declared or compute key pending on two polls, or 20 s pass (an error names what was
    pending). Manifest-only requests do not hold it. A new
    kind of renderer-owned content gets a `Select*Route` and a line in `NoteScenePipelineContent`.
    The editor never waits; `OLO_SCENE_PIPELINE_GATE=1|0` and `OLO_SCENE_PIPELINE_GATE_TIMEOUT_S`
    override. Inert on OpenGL (#1886). The gate sees only what exists when the scene opens, so a
    system that creates a compute kernel on first use preloads it in `Renderer3D::Init` (#1901:
    the cloud, volumetric-shadow, terrain LOD, foliage cull and crowd cull kernels; the deform kernel where ray
    tracing is armed), and a pass whose work depends on the running scene declares ahead of that check
    (rule 11: water depth, TAA, the cloudscape, skin diffusion, particles), naming a target that
    exists only while the pass runs from the format constant both it and `RenderPipeline` read.

## Where it lives

- Declarations: `RGBuilder::DeclareDraw` / `DeclareContentDraws`, collected and published by
  `RenderGraph::PublishDeclaredDraws` through `RenderCommand::PublishDeclaredDraws`; the bakes by
  `RenderPipeline::CollectAndPublishDeclaredDraws`.
- Content notes: `PipelineContentNotes.*`, `Renderer3DPipelineDeclarations.cpp`.
- Vulkan: `VulkanPipelinePrecache::PublishDeclaredDraws`, `NoteContentShader`, `GetContentState`;
  `VulkanPipelineBuilder::NoteUseInPassLocked` counts the undeclared draws.
- Gate: `Renderer3D::MeshPipelineGate`, `PipelineSkipLedger.h`, the mesh loops in `Scene.cpp`.
- Scene gate (#1886): `ScenePipelineGate.*`, `Scene/ScenePipelineContent.*`, `OloRuntimeApp.cpp`
  (`OpenScene`, `PollPendingScene`); tests `ScenePipelineGateContractTest.cpp` and
  `PipelineSceneOpenedAhead` in `PipelineDeclarationCoverageTest.cpp`.
- Tests: `PipelineDeclarationContractTest.cpp` (device-free), `PipelineDeclarationCheck.*` (the
  listener), `PipelineDeclarationCoverageTest.cpp` (cold start, configuration changes, new content,
  the negative control and the skip gate; its cold-restart cases run in the hardware-only ctest
  entry `OloEngine-Tests_VulkanPipelineDeclarations`), `EnginePipelineColdSessionTest.cpp` (the
  Sandbox project's own scenes with no manifest).
