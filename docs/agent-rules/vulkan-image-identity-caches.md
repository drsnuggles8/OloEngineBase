# Every destroy of a Vulkan image retires what is cached under its handle value

Whatever destroys a `VkImage` also unbinds it (`VulkanBindingState::Global().ClearImage`),
unregisters it from `VulkanImageInfoRegistry`, drops its rows with
`VulkanImageLayoutTracker::ForgetImageEverywhere` and frees its descriptor slots with
`VulkanDescriptorSlotCache::ReleaseSlotsForImage`, in that order: the unbind finds its units through
the slot cache. All four are keyed by the `VkImage` **value**, and the driver hands a destroyed
image's value to a later image.

`VulkanDeferredReclaim` does this for every image that goes through the reclaim queue: the unbind
in `Enqueue`, the rest in `DestroyEntry`. An owner that destroys an image itself has to do it too.
`VulkanContext` is one: it waits the device idle and destroys the swapchain's images, the
windowless target and the HDR composition image directly. It retires them through
`RetireImageIdentity` in `VulkanContext.cpp`. Freeing the slots at once is safe there for the reason
it is safe in the queue: nothing in flight can still index them, and no recording is open (the
function asserts it).

## What it looked like (#1878)

The HDR display encode (#1353) samples the composition image, so the slot cache held a slot keyed
by that image's value, a 2D `RGBA16F` view and the sampled layout. A display-mode switch destroyed
the image and left the slot. The post-tone-map targets are `RGBA16F` in an HDR mode, so the first
pooled post target that was given the dead image's value hit that slot through an identical view
key, and the pass reading it sampled the dead image's descriptor instead of its input.

- `DisplayOutputEvidence` failed in a Release build in the `--olo-rhi=vulkan` process, on master
  too. Which case failed was fixed for one binary and one filter and moved with any unrelated code
  change, because it followed which allocation received the reused value. A Debug build passed.
- The pass that read the wrong image differed between runs: FinalPass (a uniform composition
  image), UIComposite (a uniform colour), the tone map (scene values before the tone map).
- Only cells after a mode switch failed, and no SDR-only run did: SDR has no composition image.
- Inside the full Vulkan scene sweep the same stale descriptor ended in `VK_ERROR_DEVICE_LOST`.
- Switching the display encode off made the fault disappear, which read as "the encode writes the
  wrong image". It only stopped the slot from being created.

## How it is pinned

`DisplayOutputEvidence.AModeSwitchLeavesNoDescriptorOfADestroyedImage` switches SDR, HDR10, scRGB
and back, and asks `VulkanDescriptorSlotCache::ImagesOfSlotsNotRegistered()` before and after: no
image may be in the second list that was not in the first. The answer does not depend on which
value the driver reuses. With the cache calls removed from `RetireImageIdentity` two slots are left
behind (the HDR10 and the scRGB composition image), and `DisplayOutputEvidence.ScRgbDeferred` fails
with all 262144 pixels wrong.

## When you add a cache keyed by a `VkImage`

Add its release to `VulkanDeferredReclaim::DestroyEntry` and to `RetireImageIdentity`, and give it
a query like the one above so a test can ask whether it holds a dead image.
