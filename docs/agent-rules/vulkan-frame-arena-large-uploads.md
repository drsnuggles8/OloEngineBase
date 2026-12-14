# Vulkan frame uploads and GPU Scene retirement

Give an upload that cannot fit in the frame slot its own mapped backing for that slot's lifetime.
Keep the fixed slot at 16 MiB. Check the **remaining** space after alignment as well as the size of
the request. Even small writes must succeed after a large upload.

## Address and lifetime

- Use the returned `Gpu` address for shaders and the returned `Buffer` and `Offset` together for
  transfers. Keep the allocation for `FlushWrite`, including when rewriting an unconsumed storage
  snapshot. The current slot's fixed buffer may be unrelated to those bytes.
- Preserve command order. A draw that consumed a snapshot owns that version. A later write needs
  another range. Compute still reads the persistent version of a GPU Scene table.
- Only recycle a slot's additional buffers after the fence in `BeginFrame(slot)`. On teardown use
  deferred reclaim. Use the same tracked VMA allocation, queue sharing and flush rules as the fixed
  buffer. Worker claims on the slow path serialize inside the arena. They publish no RHI handles.
- Count and fail a real allocation failure before submitting a draw with missing data. A successful
  additional allocation is ordinary frame demand and contributes to the consumer's byte count.

## A smaller world

Within a world, bound the Vulkan instance upload and every GPU reader by one past the highest
live slot. Keep interior tombstones and the CPU generation and retirement history. Counting live
records alone would truncate a live entry above a hole.

At checkpoint commit, switch Vulkan extraction to the incoming registry's owner token. A new
owner publishes a fresh instance table with generations above the old table's and retires the old
backing through deferred reclaim. This matters when even a single new object would otherwise
receive an index after the entire retired crowd. Leave the token alone on failed validation.

Quick Load replaces the registry inside the same scene. In #2041 the GPU Scene CPU table retired
the missing crowd owners but retained their slots. Every unrelated edit republished all those dead
records on Vulkan, while OpenGL updated only the dirty ranges. Compare the live count, slot count
and upload bytes with a moving non-crowd object after restore. A static frame can mask the bug.

## Regression checks

- `CrowdRestore.OnlyACommittedVulkanRestoreReplacesTheExtractionOwner` checks the commit boundary.
- `CrowdUploadEvidence.QuickLoadRetiresTheMovingCrowd` runs the runtime renderer with 20,000
  moving members and restores the empty checkpoint. Run in both test processes.
- `VulkanPassSuite.InterleavedInstanceBufferUploadsKeepCommandOrderAcrossDraws` checks both
  recorded versions on screen, including uploads larger than a slot.
- `VulkanRenderGraphExecution.FrameArenaAllocatesMappedDeviceAddressableRanges` checks cumulative
  pressure and slot lifetime. `VulkanPassSuite.FirstVertexStreamRewriteKeepsBothRecordedDraws`
  checks the pixels when the vertex snapshot and root data no longer fit.
