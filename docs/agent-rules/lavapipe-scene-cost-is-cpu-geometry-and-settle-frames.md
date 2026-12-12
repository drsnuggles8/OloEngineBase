# A slow lavapipe scene case: profile it, then test the frames for convergence

**Before cutting a scene case that is slow on lavapipe, profile one frame per pass and check
whether its frames are still changing.** In #1905 the cost was not where the frame's pixel count
said it would be, and most of it bought nothing any assertion read:

1. **Profile per pass, synchronously.** Wait for the device to go idle after each frame and print
   `GPUPassTimerPool::GetLastFrameTimings()`, sub-passes included. A frame's timings are published
   at the next frame's `BeginFrame()`, not by the idle wait: the read after frame N normally returns
   frame N-1 (none after the first frame), and an older sample when a refused stamp retired N-1
   unpublished. Attribute each sample by its `FrameNumber` and its status, not by the frame just
   rendered. Lavapipe executes a frame on
   its queue thread after `SwapBuffers` returns, so a wall clock around the tick measures nothing;
   a readback blocks behind every queued frame, and `VulkanOneShot` then warns that the submission
   "outlasted the 10 s fence wait" with no fault behind it (an error before #1905).
2. **Expect geometry, not pixels.** Lavapipe shades vertices and tessellation on the CPU. Halving
   the shadow-map resolution or the foliage density left a meadow frame's cost unchanged; the
   cost was a flat terrain drawn six times a frame (prepass, colour, four cascades), the woodland's
   casters in four cascades, and water tessellated at factor 8.
3. **Read back after every frame and compare with the last.** A still scene under a pinned clock
   (no TAA, no auto exposure) is often final after one frame. Every one of 45 terrain captures,
   276 water captures and three poses of foliage cull lists in #1905 returned the same bytes after
   frame 1 as after frame 6, on OpenGL, Vulkan and lavapipe. Cutting those frames changes no
   asserted value.
4. **Remove geometry nothing reads.** A terrain with no heightmap and no procedural recipe is built
   flat at 256 x 256 samples (`Scene`'s `CreateFlat(256, 0)`), whatever its world size: ~65k
   vertices a draw. A 33 x 33 heightmap of zeros is the same plane; foliage placement steps a
   world-space grid and reads heights only for slope and ground height.

Cut measured work (frames, cells, arms, rounds) only after these, and argue each cut against its
assertion's tolerance. Splitting a case into more `TEST_F`s keeps the step as long as before.

## What #1905 measured

The scene step took 76.6 and 128.0 minutes on two green nightlies, and on a slower runner
the 150-minute step limit stopped it before gtest wrote its report. On the 2026-12-10 run, 60 of
its 128 minutes were readbacks waiting behind queued frames. Per case, at 4 lavapipe threads on
the dev box:

| case | before | frame cost lever |
|---|---|---|
| `MultiViewFoliage.MeadowReproducesAcrossRasterSettings` | 1.6 s/frame, 95 % terrain | flat 256 x 256 terrain -> 33 x 33 heightmap |
| `FoliageStableOrder.MainAndShadow…` | 27 s/frame, 73 % foliage casters | settle ticks 6 -> 2 |
| `HullFoamEvidenceTest…/*_Tessellated` | 4.3 s/frame, 99 % water | tessellation factor 8 -> 2 |
| `TerrainLayerTextureEvidence.*` | 6 frames a capture | 6 -> 2 |
