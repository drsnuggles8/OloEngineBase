# Mesh submission and motion (#2121)

The 2026-12-20 Release run at `e3f738582` used an RTX 4090. Reordering
the instance data left both walls in place. Moving the left wall by 0.25 units produced
motion on all six paths. Holding it still returned the peak velocity to the reorder level.

| Backend | Path | Rebase RGB RMSE | Peak after rebase | CPU moved / held | Compute moved / held |
|---|---|---:|---:|---:|---:|
| OpenGL | Forward | 0.006 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |
| OpenGL | Forward+ | 0.006 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |
| OpenGL | Deferred | 0.230 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |
| Vulkan | Forward | 0.006 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |
| Vulkan | Forward+ | 0.006 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |
| Vulkan | Deferred | 0.276 | 0.000000 | 0.028168 / 0.000322 | 0.027557 / 0.000315 |

The CPU column uses 64 inline cubes. The compute column uses 1,156 inline cubes
and requires at least two linked cull batches, counting the second wall. Both
cases require zero unlinked draws and zero dispatch fallbacks. The compute case
also requires zero fallback cull batches.

## Hi-Z and model history

The compute peaks matched with Hi-Z off and on. Each captured frame handed
two batches to the second cull with Hi-Z on and zero with it off. Both walls
stayed visible, so the velocity measures phase-one motion. This test does
not cover motion after disocclusion.

On all six paths, serial and parallel submission each produced 40 unbatched
model packets. Each packet resolved to the model's UUID and a distinct slot
with a 0.25-unit step. Peak TAA velocity reached 0.037537 on both branches.
On the next frame it fell to 0.000429 in serial and 0.000431 in parallel.
The model test uses native resolution and one sample.

## Lift matrix

Each backend ran 60 lift configurations at 1920×1080 output. Forward and
Forward+ ran 11 each at 1×. Deferred ran 38 across 1×, 2×, 4× and 8×.
All requested sample counts ran. Station and overview used native 1×.
The side view covered native and four upscale presets from Quality through
Ultra Performance. At 1×, temporal requests ran temporally on OpenGL and
fell back to spatial on Vulkan (`backendNotOpenGL`). With MSAA, both
backends selected spatial for temporal requests (`msaaResolved`).

In the native 1× side view the grip moved 39.64 pixels against a prediction of 39.59 and had
zero held drift on every path. The single red member was visible on both backends.
The tow moved at 1× and at 4× Deferred MSAA. The paused tow retained both strands
at native resolution and on the Ultra Performance spatial and temporal requests.

## Reproduction and limits

From `OloEditor/`, run the windowless test host with `OLO_LIFT_MATRIX=1`
and the following gtest filter on OpenGL and again with `--olo-rhi=vulkan`.
OpenGL passed 34 tests. Vulkan passed 32 and skipped two OpenGL checks for
raw binding state and driver block names.

```text
AllPaths/InstancedRebaseVisualEvidence.*:InstancedRebaseRendererContract.*:LiftVisualEvidence.*:RendererOwnership.*
```

Run these two additional filters separately on OpenGL. They passed five
and seven tests respectively.

```text
OccludedInstanceFieldScene.*:DeferredOccludedInstanceFieldScene.*:RendererStateMachineEvidence.MovingModelKeepsItsMotionHistoryOnBothSubmissionBranches:ParallelRecordingSceneEvidenceTest.*
ModelComponentGPUSceneScene.*:GPUSceneRasterMigrationScene.*:AnimatedGPUSceneScene.*
```

Inspect the PNGs in `OloEditor/assets/tests/visual/`. In
`ComputeInstanceHistory_GL_Forward_Moved.png` and
`ComputeInstanceHistory_Vulkan_Deferred_Moved.png`, the red and green wall shifted
right while the blue and yellow wall stayed put. Compare the `_Reordered` and
`_Held` frames. The matching `InstancedRebase` pairs kept all four colour bands.
The lift controls in `LiftOff` show only the background.

Compare `ComputeInstanceHistory_GL_Forward_HiZ_Reordered.png` with its
`_Moved` and `_Held` frames. The left wall moved and stopped. Faint seams
appear in held frames. The five rows of eight blocks remained visible
in `ModelHistory_Vulkan_Deferred_Serial.png` and its `_Parallel` counterpart.

To measure the held-frame difference, pair each
`ComputeInstanceHistory_<backend>_<path>_HiZ_Held.png` with
`ComputeInstanceHistory_<backend>_<path>_Held.png`. I used
`System.Drawing.Bitmap.GetPixel` and pooled the squared RGB differences
on the 0–255 scale across all pixels. Divide the sum by 256 × 256 × 3
and take the square root. Forward and Forward+ each gave 0.007 on OpenGL
and 0.376 on Vulkan. Deferred gave zero on both.

At `9dfb3a527`, the OpenGL state-machine check found the expected step in
zero of 40 packets on each branch because it read the packet fallback.
Dispatch takes the poses from the resolved draw link. The corrected
`MovingModelKeepsItsMotionHistoryOnBothSubmissionBranches` checked those
links and passed both alone and in the five-test run.
