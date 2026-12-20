# Mesh submission and motion (#2121)

The 2026-12-20 run used an RTX 4090. Reordering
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

The native lift grip moved 39.64 pixels against a prediction of 39.59 and had
zero held drift on every path. The single red member was visible on both backends.
The tow moved at 1× and at 4× Deferred MSAA. The paused tow retained both strands
at native resolution and on the Ultra Performance spatial and temporal requests.
OpenGL selected temporal upscaling. Vulkan reported `backendNotOpenGL` and selected
spatial upscaling. These runs used the default lift sweep.

## Reproduction and limits

Run the windowless test host with the following filter on OpenGL and again with
`--olo-rhi=vulkan`. Before the six new Hi-Z and model motion cases were added,
28 tests passed on OpenGL and 26 on Vulkan.
The two Vulkan skips exercise raw GL binding state and driver block names.

```text
AllPaths/InstancedRebaseVisualEvidence.*:InstancedRebaseRendererContract.*:LiftVisualEvidence.*:RendererOwnership.*
```

With the added cases, expect 34 passes on OpenGL and 32 passes plus the two
skips on Vulkan. The Hi-Z case checks phase-one motion and both handoffs to
the second cull. The walls stay visible, so this gives no evidence about
motion after disocclusion.

Run this additional filter on OpenGL. Expect five passes after the packet
assertion is corrected.

```text
OccludedInstanceFieldScene.*:DeferredOccludedInstanceFieldScene.*:RendererStateMachineEvidence.MovingModelKeepsItsMotionHistoryOnBothSubmissionBranches:ParallelRecordingSceneEvidenceTest.*
```

Inspect the PNGs in `OloEditor/assets/tests/visual/`. In
`ComputeInstanceHistory_GL_Forward_Moved.png` and
`ComputeInstanceHistory_Vulkan_Deferred_Moved.png`, the red and green wall shifted
right while the blue and yellow wall stayed put. Compare the `_Reordered` and
`_Held` frames. The matching `InstancedRebase` pairs kept all four colour bands.
The lift controls in `LiftOff` show only the background.

The OpenGL model, raster and animated suites passed seven checks. Both occlusion
fixtures and the parallel recording fixture passed four more. One additional test,
`RendererStateMachineEvidence.MovingModelKeepsItsMotionHistoryOnBothSubmissionBranches`,
failed on both branches. It found the expected step in zero of 40 packets because
it read the packet fallback. Dispatch takes the poses from the resolved draw link.
Recheck the corrected link assertion and run the new model velocity and Hi-Z cases
on the next grant. The table covers the original instance tests only.
