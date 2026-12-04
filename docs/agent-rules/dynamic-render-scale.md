# The dynamic render scale: sample in texture uv, reconstruct in frame uv

Applies to every screen-space pass and to anything that maps a projected point
to screen texels. Issue [#1537](https://github.com/drsnuggles8/OloEngineBase/issues/1537).

`Renderer3D::SetRenderScale(s)` keeps every display-sized target at display
size and draws the frame into its `[0, render)` corner, on all three paths and
both backends. The bounds are `render / physical` per axis (`DRSUBOData`,
`RenderGraph::GetRenderScaleBounds`), `(1, 1)` at scale 1.0.

## Rules

1. **Sample inputs 1:1 at texture uv; convert to frame uv only for UV-to-NDC.**
   `include/RenderScaleBounds.glsl`: `oloFrameUV(texUV)` before
   `uv * 2 - 1`, `oloTextureUV(frameUV)` after projecting back, and
   `oloInRenderedFrame` instead of a `[0, 1]` on-screen test. A velocity is a
   frame-uv delta: scale it by `oloRenderScaleBounds()` before it moves a
   texture uv. A world radius converted to pixels through the target height
   is multiplied by `bounds.y` (SSAO, skin diffusion). A temporal resolve sets
   `OLO_TEMPORAL_HISTORY_BOUNDS` to `oloRenderScaleBounds()` before including
   `TemporalResolve.glsl`; the header itself stays scale-free.
2. **A shader whose binding 33 is a sampler defines `OLO_RENDER_SCALE_BOUNDS`
   before the include.** The deferred lighting shaders read it from
   `u_LightingFlags.yz` (filled from the G-Buffer's active viewport); the
   include otherwise declares the DRS UBO at 33. An unfilled block (all zero)
   reads as scale 1.0.
3. **Constants the CPU builds from the screen size use the rendered extent.**
   GTAO and sphere-proxy AO divide `NDCToViewMul` by the bounds; the occlusion
   cull's `HZBUVFactor` is the corner the pyramid was built from
   (`HZBGenerator::GetGeneratedUVFactor`), never this frame's bounds, so a
   retained pyramid survives a scale change by any path, an upscale preset's
   hold included; the Forward+ grid and the reflection-probe clusters tile
   the rendered extent (`SceneRenderPass` sizes both from the shaded target's
   active viewport every frame). A fragment's `gl_FragCoord` is in the
   corner, so a tile scale built from the storage size sends it to the wrong
   cluster.
4. **The G-Buffer takes the render viewport from `SceneRenderPass` every frame**
   (`BeginSceneFrame`); the base `ApplyRenderViewport` only reaches `m_Target`.
   A pass that sets its own viewport after `Bind()` reads
   `GetActiveViewportWidth/Height`, never the specification.
5. **Keep the bounds out of a header a device rig shares.** The include adds a
   UBO at binding 33, and a rig that never publishes one fails every draw
   (`ReSTIRPTDevice`, through `GBufferRaySurface.glsl`). Put the include in the
   entry shader, or make the header take a macro: `GBufferRaySurface.glsl`
   takes `OLO_GBUFFER_RAY_SURFACE_BOUNDS` and `TemporalResolve.glsl` takes
   `OLO_TEMPORAL_HISTORY_BOUNDS`, both `(1, 1)` by default. The ReSTIR DI and GI
   shaders set both through `include/ReSTIRRenderScale.glsl`, included before
   the scene-access headers. ReSTIR PT reads the bounds from its own
   `u_Screen.zw` (`ReSTIR::PT::Parameters::Screen`), which its rig fills.
   Spatial neighbours stay inside the rendered extent, not the storage size.
6. **One internal scale at a time.** An upscale preset renders the scene band
   at its own reduced size, and a dynamic scale on top would hand scene-band
   passes display-relative bounds. While a preset is active the pipeline holds
   the dynamic scale at 1.0 (`RenderGraph::SetRenderScaleHeld`: full-size
   viewports, bounds `(1, 1)`, a warning) and restores the requested scale
   when the preset is Off. Code that reports or crops by the scale in force
   reads `GetEffectiveRenderScale()`, not `GetRenderScale()`. The benchmark
   manifest refuses the combination.
7. **The rendered corner is half-open, `[0, bounds)`.** A history test or a
   clamp that accepts `uv == bounds` reads the first unrendered texel through
   a texel fetch; history tests use `<`, and sampling clamps stop half a
   texel inside.
8. **Virtual geometry sizes every pixel count from the G-Buffer's active
   viewport** ([#1822](https://github.com/drsnuggles8/OloEngineBase/issues/1822)): the hardware-raster viewport, the
   cluster cull's `ViewportHeight` (projected-error LOD and the HW/SW split,
   both phases) and the software raster's visibility buffer, which is
   allocated at the rendered extent so its row stride, NDC-to-pixel mapping
   and the resolve's `gl_FragCoord` lookup agree. The debug targets stay
   storage-sized (the overlay reads them by `gl_FragCoord`). The occlusion
   pyramid stays storage-sized too, and every build of it
   (`Renderer3D::BuildCurrentOcclusionHZB`, `GenerateOcclusionHZB`) clamps its
   mip-0 copy to the rendered corner with `HZBGenerator::SetSourceExtent`.

## How to check

- `DynamicRenderScaleEvidenceTest`: two cubes, a virtual-geometry sphere
  (Deferred only) and a point light's pool at scales 1.0, 0.75 and 0.5 on
  Forward, Forward+, Deferred and Deferred MSAA 4, in both test processes.
  Each subject must sit at native times the scale.
  `DynamicRenderScaleClusterCutTest.VirtualGeometryCutsItsClustersForTheRenderedPixels`
  pins the cluster cut: at scale 0.5 a 1 px threshold selects exactly the
  native 2 px cut. It is its own suite, instantiated in the plain Deferred cell
  only, because the lavapipe scene gate fails a case that skips (#1939).
  The `DeferredReSTIRDIGI` and `DeferredReSTIRDIPT` cells run the hybrid tiers
  (Vulkan with hardware ray queries only, and outside the CI Vulkan filter).
  ReSTIR DI owns the pool's lamp there, and each tier must report itself active.
- `UpscaleFramingEvidenceTest.BenchmarkCaptureReadsTheRenderedFrameAtEveryInternalScale`:
  the benchmark capture core's crop on Forward and Deferred.
- `ShaderUnitRenderScaleBoundsTest`: the GLSL mapping, including the zero-bounds
  guard.
- Before adding the include to a shared header, list the shaders that reach
  that header and `grep -n "binding = 33"` them: one that declares a sampler
  or buffer at 33 must define `OLO_RENDER_SCALE_BOUNDS` first, or its SPIR-V
  compile fails, on Vulkan only.
