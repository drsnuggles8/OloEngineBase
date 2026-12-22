# Vulkan: a vertex stream too large for the frame arena is written in command order (#1446)

Read before changing `VulkanVertexBuffer::SetData` / `GetPullAddress`, or `VulkanFrameArena`'s slot size.

## The rule

**Use ordered transfers for vertex rewrites once either condition holds.**

- The written range exceeds half an arena slot (8 MiB of 16). Capacity alone does not trigger it.
- On a ray-query device, `GetDeviceAddress()` has exposed the persistent address. Even a small
  morph update can overwrite vertices that the previous frame's BLAS refit is still reading.
  A raster snapshot protects only readers using `GetPullAddress()`.

The next qualifying `SetData` switches the stream permanently and frees its CPU shadow.
`VulkanRendererAPI::TryUploadBufferSubData` records a transfer between two global barriers.
For aligned ray inputs up to half a slot, it uses inline updates of at most 64 KiB each so
a staging allocation failure cannot lose a held pose. Larger writes use a staged copy.
Binding a vertex buffer as storage alone leaves its upload policy unchanged. A draw between two writes sees the first write, and a write follows
the previous frame's reads. Small streams used only for vertex pulling keep arena snapshots.

## The failure

#1433 (b3d66600a) made a stream switch to snapshots on its **first** rewrite; before, it took a
second rewrite in one frame. That was right for ordering and fatal for size. A bound groom refills
its 125-219 MB stream once per frame, so every coat became a snapshot that a 16 MiB slot can never
hold. `GetPullAddress` returned 0, root assembly dropped the draw, and `GroomAnimals.olo` rendered
bald on Vulkan with three errors a frame. OpenGL, and every scene without a deformed groom, were
fine, so the suite stayed green.

## What still refuses

Record ordered writes on the render thread. A parallel-recording worker cannot record the copy,
even for a small exposed stream. A refused write logs an error. Ray and pull getters return
zero until a write succeeds. Storage bindings keep the full allocation with its previous contents
because the null block cannot serve indexed reads. Initialise fresh deformation outputs before
publishing their address.

## Evidence

`VulkanPassSuite.VertexStreamLargerThanTheArenaKeepsCommandOrderWithoutDroppingDraws` writes a
slot-plus-a-page stream twice with a draw after each, and checks: both draws land with their own
bytes, 0 dropped, 0 arena overflows, 0 vertex-snapshot bytes. With the switch disabled it fails
exactly as #1446 did: 2 overflows, 0 prepared draws, 2 dropped. It also checks that a small stream
keeps snapshotting.

`VulkanPassSuite.SmallRayInputRewritesUseTheQueueAfterAddressExposure` checks the same small
stream before and after address exposure and verifies the switch follows ray-query support.
