# Vulkan frame uploads and GPU Scene retirement: details

> The rules from this guide, without the stories: [vulkan-frame-arena-large-uploads.md](vulkan-frame-arena-large-uploads.md).

## 1. Frame-owned backing for large uploads (#2040)

In #2040, a moving crowd of 5,000 or more members overflowed `VulkanFrameArena`'s 16 MiB fixed slot
every frame (about 4.1 KB per member across ten mesh parts: 16.5–16.9 MB at 5k, 41.5 MB at 10k and
87.2 MB at 20k). Once the fixed cursor filled, the arena dropped subsequent root-data allocations and
draws sampled unbound buffers. Growing the fixed slot permanently was rejected: 20k skiers across
frames in flight would hold ~260 MB even in empty scenes, and higher stress rungs would still
overflow.

Instead, `VulkanFrameArena` keeps the 16 MiB lock-free slot for ordinary frames and routes any claim
that exceeds either `kSlotCapacityBytes` or the space remaining after alignment into `ExtraBuffer`
pages owned by that frame slot (`AllocateExtra`, minimum 1 MiB page so small post-exhaustion claims
and worker refills share pages instead of creating one `VkBuffer` per draw). Only the slow path takes
`m_ExtraMutex`; workers publish no RHI handles or descriptors. If the device cannot back the request
(or `sizeBytes` exceeds `maxBufferSize`), `AllocationFailed` increments `m_OverflowCount`, logs an
error and aborts recording rather than submitting draws with missing root data.

## 2. Address, flush and lifetime rules

An allocation from `VulkanFrameArena` can now reside either in the slot's fixed buffer or in one of
its `ExtraBuffer` allocations, and buffer base device addresses are not guaranteed to be 256-byte
aligned (Mesa lavapipe returned valid base addresses ending in `0x940`, so alignment applies to
buffer-relative offsets). Callers therefore treat `VulkanFrameArenaAllocation` as a unit:

- Shaders dereference `Gpu`; transfer commands pair `Buffer` with `Offset`.
- `FlushWrite` flushes `FlushAllocation` at `Offset`, including when `VulkanStorageBuffer::PushSnapshot`
  rewrites an unconsumed snapshot in place. Reconstructing a flush target from the slot's fixed
  buffer would flush the wrong `VmaAllocation` whenever the snapshot came from `ExtraBuffer`.
- Once a draw consumes a storage snapshot (`GetRootDataAddress`), a later write stages a new range to
  preserve command order. Compute and ray-query consumers continue to read the persistent GPU Scene
  buffer address.
- `BeginFrame(slot)` destroys and clears `slot.Extra` only after the frame fence proves the GPU has
  finished reading that slot, so a single peak frame does not permanently enlarge every slot.
  `ReleaseBuffers()` enqueues both fixed and extra buffers to `VulkanDeferredReclaim`.

## 3. Bounding published instances and retiring the table on restore (#2041)

Quick Load replaces the entity registry inside the same `Scene` object. In #2041, restoring an
empty-slope save over a 20,000-member crowd retired the missing crowd owners in GPU Scene's CPU
instance table (`200,000` retired slots, `1` live marker), yet every subsequent unrelated edit caused
Vulkan to republish the table's entire high-water range (`32,000,160` bytes in the engine repro,
`87,230,560` bytes in the 20k guest world, 52.4 ms frame time versus 1.33 ms on a fresh launch).
OpenGL wrote only the dirty 160-byte range.

Two mechanisms were needed because an intra-world shrink and a checkpoint world replacement have
different key lifetimes:

- **Within a world (`PublishedCount` / `m_LiveEnd`):** Vulkan bounds instance uploads and
  `GPUScene::GetInstanceSlotCount()` by one past the highest live slot index. Interior tombstones
  below live indices stay in the published prefix so slot indices remain stable, while trailing dead
  slots stay CPU-only (`m_UnpublishedTailSlots`) to preserve generation and frame-safe retirement
  history. Replacement Vulkan instance buffers size to `std::max(1u, required)` rather than keeping
  the prior high-water capacity.
- **Across a committed checkpoint restore (`BeginNewInstanceTable`):** an independently created save
  can assign a brand-new UUID to the one surviving or newly spawned entity. Without retiring the
  table, `Acquire` appends that new key *above* all 200,000 retired crowd slots (`32,000,320` bytes
  in `red-key.log`), pinning the dead prefix in `PublishedCount`. When `SaveGameSerializer::RestoreSceneState`
  commits on Vulkan, `Scene` adopts `staging->m_GPUSceneOwnerToken` (leaving it untouched if restore
  validation fails). On the next `BeginExtraction`, the owner-token change calls
  `BeginNewInstanceTable()`, advancing `m_InitialGeneration` strictly above every prior slot
  generation so stale handles cannot alias new indices, resetting capacity to force buffer
  replacement even for an empty save, and letting the previous `StorageBuffer` retire through
  deferred reclaim.

## 4. Regression checks

- `CrowdRestore.OnlyACommittedVulkanRestoreReplacesTheExtractionOwner` verifies that a rejected
  restore preserves the extraction owner token and a committed Vulkan restore replaces it.
- `CrowdUploadEvidence.QuickLoadRetiresTheMovingCrowd` moves 20,000 ten-part crowd members (0 arena
  overflows), restores a checkpoint with a new moving marker UUID, and checks that subsequent frames
  publish 1 live record, 1 slot and 160 upload bytes on both RTX 4090 and Mesa lavapipe.
- `McpGpuSceneStats.CapacityCoversInteriorHolesButNotTheUnpublishedTail` verifies `publishedSlots`
  accounting when CPU `slots` retain an unpublished tombstone tail.
- `VulkanPassSuite.InterleavedInstanceBufferUploadsKeepCommandOrderAcrossDraws`,
  `VulkanPassSuite.FirstVertexStreamRewriteKeepsBothRecordedDraws`,
  `VulkanRenderGraphExecution.FrameArenaAllocatesMappedDeviceAddressableRanges` and
  `VulkanParallelRecordingDevice.WorkerClaimsStayDisjointAfterTheFixedSlotFills` pin command
  ordering, cumulative pressure, disjoint parallel worker claims, and address resolution into extra
  buffers across direct `BeginFrame` calls. No test yet holds a pending GPU read against the slot's
  fence, so the fence-gated lifetime of extra buffers is not pinned by these tests.
