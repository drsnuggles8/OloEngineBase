# Heap index 0 is the driver's descriptor, never a null

**Rule:** no index below `VulkanResourceHeap::GetShaderIndex(0)` may reach a shader that indexes the
descriptor heap. Index 0 starts the range the driver reserves for its own copy, clear and resolve shaders,
and entry #0 names the image its last copy read. Sampling it returns that image's texels while it lives
and loses the device once it is freed. On a device that reserves nothing, index 0 is the engine's slot 0
and `GetShaderIndex(0)` is 0, so compare with that function and never with a literal.

- **Ask the rendering backend for shader-heap offsets, not the engine descriptor heap.**
  `HeapBinding::ResolveShaderHeap*` go to `VulkanDescriptorHeapBackend` whenever the process renders
  with Vulkan. Whether `RHI::DescriptorHeap` is installed or enabled is a different question.
- **The fork between the two material arms is the backend and the program, nothing else.** A program that
  indexes the heap does so whatever a capability query answers, so the OpenGL arm's nulls (0 for a
  2D map, 2 for a cube) may never go into its block.
- **The Vulkan backend refuses a draw whose material lanes name no engine slot**
  (`MaterialHeapLanesAreReadable`, counted by `GetRefusedMaterialLaneCount`) and logs the shader once. The top bit of a
  map lane picks the sampler (`kShaderHeapIsotropicBit`) and is masked before the check. A
  missing mesh with an error is the cheap outcome; validation layers do not check these indices.
- **A test gives back the engine descriptor heap it found, and only if it replaced it.** gtest runs
  `TearDown` after a skip too. `RendererBackendCheck` fails a test that loses the heap.

## What it looked like (#2108)

The full `--olo-rhi=vulkan` sweep lost the device in
`SkierPreviewEvidence.CapturesLoosePreviewInEveryRenderingPath`, about 12,330 tests in, on master too.
Alone the suite passed, and so did every half of the order.

- `HeapGpuFixture`'s 23 OpenGL-only tests skipped in the Vulkan process before `BringUp` recorded the
  engine's heap. Their `TearDown` still called `DescriptorHeap::Shutdown()` and then had nothing to
  restore.
- From there on `ShaderHeapIndexingSupported()` asked a heap with no backend and answered false.
  `CommandDispatch` wrote the OpenGL arm's material block, all lanes 0, for shaders that index
  the Vulkan heap. Thousands of tests rendered with the driver's last copy source as their textures,
  and passed.
- The device was lost only when that image, a 768x432 depth target freed by a resize to 512x288, had
  its memory returned by the driver. That depended on how much memory earlier tests had churned, so the
  same order passed in one run and faulted in the next, and a bisect over suites did not converge.

## How it was named

1. The address-binding report ([vulkan-device-fault-address-ownership.md](vulkan-device-fault-address-ownership.md))
   said a freed 3 MiB `VkImage`. The heap dump the fault wrote said which descriptor still named it:
   reserved entry #0, in every dump of every faulting run.
2. The faulting offset, `0xbe000`, was the last 16-GOB block of the image's first block row: texels
   760-767. A copy into a 512-wide target never reads there. A REPEAT sample at UV (0, 0) does, and
   REPEAT is the material sampler's mode, so the reader was a material shader and not a driver copy.
3. A check at root-data assembly on every draw of a heap-reading shader printed the lanes and the first
   test that had bad ones, 6,000 tests before the victim.

**A bisect on the crash follows the luck of the memory. Bisect on the wrong value instead:** the lanes
were 0 in every run after the leaking test, whether or not the device was lost.

Pinned by `MaterialHeapLanesTest` (Vulkan: the same frame with the engine heap shut down),
`VulkanBufferBindingDiagnostics.MaterialLanesMustNameAnEngineTextureSlot` and
`RendererBackendCheckTest.AnEngineHeapThatWasShutDownOrReplacedIsALeak`.

Related: [vulkan-descriptor-heap-rebind-after-execute-commands.md](vulkan-descriptor-heap-rebind-after-execute-commands.md)
(the reserved range read by the driver's own copies), [vulkan-shader-heap-indexing.md](vulkan-shader-heap-indexing.md).
