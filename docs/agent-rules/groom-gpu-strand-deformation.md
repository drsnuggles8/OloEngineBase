# Deforming a bound coat on the GPU (#1427)

Read before touching `Groom/GroomGpuDeformation.{h,cpp}`, `BuildGroomStrandRestMesh`,
`GroomRenderPass::{AcquireGpuDeformedGeometry, UploadDeformation, AcquireDrawnPose}`,
`include/GroomStrandDeform.glsl`, or the `u_GroomDeformModes` branch of `GroomStrand.glsl`. The
deformation itself (root frames, previous poses, invalidation) is
[groom-surface-binding.md](groom-surface-binding.md)'s; this file is about where it runs.

## The rules

1. **Build a bound coat's stream once, in each root's bind frame, and move it in the vertex
   shader.** `BuildGroomStrandRestMesh` writes every point as
   `conjugate(RestRotation) * (rest - RestOrigin)`, which is the half of `ApplyGroomRootTransform`
   that never changes. Per frame the pass uploads one `GroomDeformRootRecord` per drawn strand
   (origin and rotation, this frame and last) plus the simulated guides' displacement samples
   (expanded to every slot on the GPU: [groom-guide-stand-ins.md](groom-guide-stand-ins.md)); the
   shader evaluates `Origin + Rotation * local` and adds the guide displacement. The stream is then
   cached and immutable like an unbound groom's.

2. **One walk for both builds.** The rest stream and the CPU-deformed stream come out of
   `WalkStrandSegments` in `GroomStrandMesh.cpp`: the same selection, coat shape, per-role strides
   and segment budget. A second copy of that walk would drift, and the first symptom would be one
   stiff hair in a moving coat.

3. **Keep the CPU path as the reference, behind a lever, and hold the two to EXACT agreement.**
   `RendererSettings::GroomGpuDeformation` (MCP `groomdeformation`, the renderer panel checkbox)
   selects the pre-#1427 rebuild. `GroomGpuDeformationTest` reconstructs every corner the way the
   shader does, through `EvaluateGroomDeformedPoint` over the same packed bytes, and compares it
   with `BuildGroomStrandMesh` **bit for bit**. That is possible because the arithmetic is the same
   arithmetic in the same order. The one exception is a root held at rest: the GPU path carries it
   through its bind frame and back, so that case gets a 1e-6 tolerance and says why. The GL render
   A/B is `GroomBindingVisualEvidenceTest.TheGpuDeformedCoatIsTheCpuDeformedCoat`.

4. **The same sixteen floats, two meanings, and the mode lane decides.** The rest stream reuses
   `GroomStrandVertex` so the GL attribute block and the Vulkan pull stride do not change:
   `Position` and `Other` are the two endpoints (bind-local) and `PrevPosition` carries the root
   slot, the other endpoint's parameter and which end this corner is. `u_GroomDeformModes.x` is 0
   for every unbound groom and for the CPU path, so a static coat's stream and shader arithmetic
   are unchanged by construction. The cache key carries the path and the binding, so flipping the
   lever never serves one path the other's stream.

5. **Hold an integer in a float lane as a VALUE, never as bits.** The root slot is
   `static_cast<f32>(slot)`. A bit-cast small integer is a denormal, and a vertex fetch may flush it
   to zero, which would move every strand onto root 0. Integers in the storage buffer are read as
   `uvec4` and floats are reinterpreted with `uintBitsToFloat`, which is exact in that direction.

6. **The storage buffer rides binding 79 under the rebound-per-use rule.** The SSBO namespace is
   full (`ShaderBindingLayout.h`), so `SSBO_GROOM_DEFORMATION` is an alias of `SSBO_TERRAIN_VT`.
   The pass binds a buffer, the coat's own or a one-record placeholder, before EVERY strand draw.
   Terrain rebinds before each of its own uses, and `GroomStrand.glsl` declares nothing else at 79.
   A consumer that reads 79 without binding it first breaks the sharing.

7. **On Vulkan, write the frame buffer as a recorded transfer, not a frame-arena snapshot.**
   `StorageBufferUsage::StreamCommandOrdered` routes `SetData` through `UploadBufferSubData`: a
   staged `vkCmdCopyBuffer` in the frame's command stream. A snapshot of a multi-megabyte
   per-frame payload for every coat would overflow the 16 MiB arena slot, and that overflow is
   how the coats went bald on Vulkan before #1446.

8. **The coat bake still needs the pose on the CPU, and gets it from the same bytes.**
   `AcquireDrawnPose` evaluates the drawn centrelines with the CPU twin (`EvaluateGroomDeformedPose`)
   from the frame buffer the GPU reads. Only a coat that asked for a self-shadow pays for it, and
   the rest stream's centrelines (`GroomRestPoseSegment`, 40 bytes a segment) are kept only for such
   a coat. The bake's own cost is #1445's.

9. **The ray-traced proxies do not read this stream.** `RayTracing::GroomSurfaceCache` builds its
   own CPU mesh from the request (#1253). Moving the raster deformation to the GPU neither breaks
   nor speeds it up.

## The roots on the GPU (#1533)

`compute/GroomRootFrames.comp` evaluates a bound coat's drawn roots when nothing on the CPU needs
them: a skinned body (morphing or not), no coat shadow baked from the pose, no binding preview.
`RendererSettings::GroomGpuRootFrames` is the lever, and `GroomRootFramesParityTest` holds the
kernel to `EvaluateGroomRootTransforms` (1e-5 m, rotation dot 1 - 1e-6). The producer then
evaluates only the simulation's guides.

10. **Dispatch before anything is bound.** `GroomRenderPass::Execute` acquires every GPU-rooted
    coat before it binds its framebuffer and shader. The kernel binds its own program, parameters
    and buffer, and on Vulkan a dispatch ends the rendering scope. Reached from the draw loop, it
    left the strand draw on the compute program and the coat was not drawn at all. The shadow pass
    normally acquires a coat first, which hid the bug: only a coat that cast no shadow vanished.
    To tell a wrong kernel from a wrong draw, read the root region back after the dispatch and
    compare it with `GroomCpuRootTransforms`. Here the kernel matched to 1e-7 while the coat was
    gone.

11. **Code that needs posed roots on the CPU asks for them.** On a GPU-rooted coat,
    `request.RootTransforms` holds valid entries for the guides only, and none at all on a coat
    that is not simulated. Positions come from `GroomCpuRootTransforms`. The cull box comes from
    `BuildGroomRootBoneBounds`: each bone's rest box of the corners the drawn roots sit on, posed
    by the palette. Linear-blend skinning keeps a vertex inside its bones' images of it, so the
    box is conservative. The old box came from the valid entries, so an unsimulated coat had none
    and cast no shadow.

12. **A surface rewritten in place is re-sent by its positions.** The kernel reads the rest surface
    sent at relayout, keyed by identity, generation and vertex count. The morph pass rewrites the
    vertices in place, and `MeshSource::Build()` on a built mesh returns early, so neither bumps the
    generation. For a body with a `MorphTargetComponent` the producer hashes the surface's positions
    (`GpuRootMorphKey`), and the pass rewrites and sends only the vertex region when the hash
    changes. The roots' triangles, bone bounds and caster surface stay the layout's: a morph moves a
    face by millimetres. Keeping a morphing body on CPU roots instead cost the Samoyed, whose
    sculpt keys every clip holds at 1.0, 100 ms of a 150 ms frame for two million roots.
    `AMorphedSurfaceCarriesTheCoatWithTheSkeletonStill` (vertices written by hand) and
    `AMorphWeightMovesACoatWhoseRootsTheGpuEvaluates` (a morph weight) pin it; with the vertex
    region not sent, both coats stand still.

13. **Count the roots where they are evaluated.** For a GPU-rooted coat the pass counts the roots
    the kernel reaches as deformed, and the rest as held. The producer's counts describe the
    guides. A triangle that collapses in one pose is not counted, because that would take a
    readback.

## Building a rest stream without a frame paying for it (#1839)

14. **A coat already on screen does not walk its next rest stream in a frame** (only a stopped
    or failed worker queue, or a stream larger than the whole staging budget, builds it inline). When its tier,
    strand budget or coat asks for a stream that is not built, `ResolveRestPreparation` sends the
    walk to a task worker (`PrepareGroomGeometry`, the residency queue's payload, which also builds
    the caster's order and pose) and rewrites the request to the tier the coat last drew, LOD reason
    `RestStreamPreparing`. Its vertices then go to the GPU in staged chunks, 32 MiB a frame (one
    whole-buffer creation cost a frame 928 ms), and the frame that draws the new tier builds the rest. A first build has no tier
    to keep, so it stays #1591's staged inline build. Pending streams live outside `m_RestStreams`,
    and one no coat asked for is dropped. `RendererAttachedTest` builds inline, so a walking coat's
    tier changes on a fixed frame in repeat captures. Why, and the measurements:
    [details](groom-gpu-strand-deformation-details.md#a-rest-stream-built-off-the-main-thread-1839).

## Geometry cache pressure

Evict unused variants immediately when the cache exceeds its budget; protect
entries used by the current recording. Retaining every recently used variant
for 60 ticks let alternating 40-frame reference/LOD arms keep several full
streams above budget indefinitely. Keep the last-use counter as wide as the
cache tick. Under budget, variants remain available for reuse.

Normalize an ineffective width-compensation cap before caching. When both
base-strand budgets cover every valid cooked curve and segment, all role strides are one
and a cap of 1 or 16 produces identical vertices. Keeping those distinct made
the Bernese reference duplicate its 1778 MiB full stream when LOD was toggled.
CPU mesh equality and real pipeline cache-reuse/pressure tests pin both rules.
Keep card caps intact: an unbound card's shadow bake can still sample the base
coat at a thinned budget even when its card geometry uses every cooked card.

## Measured

The #1427 herd A/B and the dog's CPU frame: [details](groom-gpu-strand-deformation-details.md#measured-1427).
