# Where the busiest KESTREL frame spends its time

Measure both cameras with the same simulation before choosing a fix for
[#2081](https://github.com/drsnuggles8/OloEngineBase/issues/2081). Keep [the 16.6 ms budget](kestrel-performance-budget.md),
the 20,000 active minimum and G-17. Every rendering control must preserve the simulation digest at
the same logical checkpoint.

## RTX 4090 results, 2026-12-18

Measured on the owner's PC (RTX 4090, Windows, windowless test host) at efd22e889, native
1920 × 1080 Forward, default quality, one night timing grant. 21,240 to 21,313 guests were active
in every cell. All numbers are ms per frame.

### Guests cost almost the whole frame

| View | Vulkan p50 / p95 | GPU p95 | OpenGL p50 / p95 | Simulated s per s (asked 60) |
|---|---:|---:|---:|---:|
| Close, speed 1 | 908 / 982 | 133 | 557 / 612 | 1.1 Vulkan, 1.8 GL |
| Mountain, speed 1 | 514 / 584 | 74 | 291 / 334 | 1.9 Vulkan, 3.4 GL |
| Busy tour, speed 1 | 767 / 1051 | 127 | 400 / 591 | 1.3 Vulkan, 2.5 GL |
| Close, speed 5 | 1123 / 1232 | 147 | 661 / 712 | saturated |

The Vulkan GPU is busy for about 15 % of the frame, so the frame is CPU-bound on both backends.
The OpenGL timestamp interval equals the wall time, because GL brackets also count CPU work issued
between them. That is also why ShadowPass looks like GPU time on GL; see below. The simulation
itself costs about 0.1 ms per frame at speed 1. It falls short of the asked rate only because each
frame is so long: the clock lets each frame advance a limited number of steps.

Paired AB/BA probes at Close, speed 1, two pairs per arm, give the median change in p50 when the
work is removed. Identical arms (Full against Full) differed by 40 ms on Vulkan and 22 ms on OpenGL,
so only changes well beyond that count.

| Removed | Vulkan | OpenGL | Frame left, Vulkan / GL p50 |
|---|---:|---:|---:|
| All guests (NoCrowd) | −934 | −562 | 31 / 18 |
| Guest shadow casting only | −537 | −323 | 446 / 250 |
| All shadow maps | −536 | −307 | 441 / 252 |
| Simulation held (HoldClock) | −176 | −73 | 831 / 503 |
| Lifts | −24 | −35 | |
| Forest | −15 | −10 | |
| Half shadow resolution | +2 | +1 | (no effect) |

Guest shadow casters are the whole shadow cost: removing only them saves as much as removing all
shadow maps. Shadow-map resolution does not matter, so the cost is per caster, not fill. HoldClock
leaves the guests still, and most of its saving is the GPU Scene committing fewer changed
transforms (CommitInstances 108 → 57 ms on Vulkan).

### Where the CPU time goes

Mean self time per frame on the calling thread, Close, speed 1, the probe campaign's first Full cell. "(unscoped harness)" is
the frame wall not covered by any engine zone (see the note on the capture below).

| Zone | Vulkan | OpenGL | What it is |
|---|---:|---:|---|
| ShadowPass::Csm | 313 | 8 | Vulkan cascade recording over the caster lists |
| Shadow::BuildMeshBatches | 133 | 243 | CPU batching of mesh casters per cascade |
| Crowd::ExtractAndRegisterCasters | 149 | 88 | per guest and body part, a GPU Scene instance and a CPU shadow caster |
| GPUScene::CommitInstances | 108 | 69 | encoding every staged instance |
| GPUScene::RemoveUnstaged | 59 | 40 | pruning instances not staged this frame |
| Scene::RenderRuntime | 46 | 28 | self time, 23 / 12 ms of it even without guests |
| (unscoped harness) | 31 | 5 | stress step outside the guest and lift ticks |
| Crowd::CullDispatch | 26 | 14 | crowd culling dispatch |
| RayTracing::Walk | 21 | n/a | Vulkan TLAS instance walk |
| GPUScene::UploadInstances | 21 | 3 | instance buffer upload |

At Mountain no guest casts into a cascade, and the GPU Scene rows lead: ExtractAndRegisterCasters
145, CommitInstances 111 and RemoveUnstaged 58 ms on Vulkan. The other CPU zones and the speed-5
and tour tables are in each campaign's `report.json`.

### Why the shadow pass is so expensive

The final Close pose of the first NoGuestShadows pair's Full arm has these casters per cascade, all
with a 4096² map. The guest column is that pair's difference, at the same simulated second:

| Cascade | Mesh draws | Mesh instances | of which guests | Terrain draws |
|---|---:|---:|---:|---:|
| 0 | 2,016 | 34,147 | 33,985 | 9 |
| 1 | 3,763 | 58,787 | 58,385 | 12 |
| 2 | 4,228 | 127,386 | 126,010 | 28 |
| 3 | 4,249 | 217,260 | 213,130 | 140 |

Guests are 99 % of the 437,580 mesh caster instances (431,510), each guest about ten body-part
submissions per cascade it touches. Trees add 130 cards and 23 meshes per cascade, and lifts 87
draws and 5,263 instances. Every guest part goes through the CPU caster list, so each cascade culls
and batches about 100,000 instances on the CPU before the GPU draws them. On OpenGL that CPU work
sits between the ShadowPass timestamps: ShadowPass/Csm reads 289 ms p50, of which MeshCasters
176 ms, while Shadow::BuildMeshBatches takes 250 ms of CPU. On Vulkan the same pass takes 35 ms of
GPU and 313 + 133 ms of CPU. The RX 5600 XT run shows the same CPU work dominating the Radeon
archive's ShadowPass (see [RX 5600 XT results](#rx-5600-xt-results-2026-12-18)).

### Ranked fixes

Expected savings are at Close on the 4090 (Vulkan / OpenGL). Measured means an A/B above; zone
sum means the self times of the zones the fix removes, which may overstate.

| # | Fix | Expected | Risk | Size |
|---|---|---|---|---|
| 1 | [#2085](https://github.com/drsnuggles8/OloEngineBase/issues/2085): draw guest shadows from the crowd's GPU cull per cascade, not the CPU caster list | up to −537 / −323, measured upper bound | medium: shadow parity on CSM and VSM, both backends | effort 5 |
| 2 | [#2086](https://github.com/drsnuggles8/OloEngineBase/issues/2086), interim: guests cast shadows only into cascades 0–1 | −466 / −250 p95, measured (AllGuestShadowCascades probe, 2 AB/BA pairs, A/A −4.5 / +7.3; #2086 comment) | visual: far guest shadows vanish; at Close and `station` the frames differ about as much as two A/A frames, in foliage and weather pixels, not guest shadows | effort 2, done as the interim in #2086; ended by #2085, whose GPU path casts guests into every cascade (`ShadowCascadeMask` stays, default all four) |
| 3 | [#2087](https://github.com/drsnuggles8/OloEngineBase/issues/2087): keep crowd members out of the per-frame GPU Scene instance table | about −310 / −170 at Close and Mountain, zone sum with guest shadows off, including the Vulkan TLAS walk | medium-high: ray tracing, motion vectors, picking | effort 5 |
| 4 | [#2088](https://github.com/drsnuggles8/OloEngineBase/issues/2088): find the 23 / 12 ms Scene::RenderRuntime self time left without guests | up to −23 / −12, zone sum | low | effort 2 |
| 5 | Lifts and forest | −24 / −35 and −15 / −10, measured | low | not filed; below the A/A spread's order |

Not worth doing: a lower shadow resolution (measured no effect), and simulation work at speed 1.
#1928 (GPU-built crowd transforms) overlaps fix 3. None of these is a quick, safe change: each
changes what the screen shows or the crowd's engine architecture, so none landed here.

### What fix 4 found (#2088)

Every untimed section of Scene::RenderRuntime now opens a CPU-ring zone, and so does each top-level
block of the 3D submission (Submit3D::Lights, ::TerrainAndWater, ::Models and the rest). With
them, no zone under Scene::RenderRuntime keeps more than 1 ms of self time it cannot name. The
23 / 12 ms had two causes:

- **Submit3D::Models**, about 19 / 11 ms. `Model::DrawParallel` copied each mesh's resolved
  `Material` into `MeshSubmitDesc` by value, twice per mesh, for 945 lift and building models with
  3,717 meshes: about 10 / 6 ms of copies and their destruction. The descriptor now borrows the
  material. What is left is split into Submit3D::ModelGate, ::ModelDraws (a serial `DrawMesh` per
  mesh) and ::ModelRecords (GPU Scene records and casters per mesh).
  [#2106](https://github.com/drsnuggles8/OloEngineBase/issues/2106) then sent all models to the
  submission workers as one batch and kept the records of models that do not change
  ([mesh-submission-and-retained-records.md](../agent-rules/mesh-submission-and-retained-records.md));
  its timing is not measured yet.
- **The frame-fence wait** in `FrameResourceManager::BeginFrame`, which blocks when the GPU is
  behind. It had no zone, so it read as Renderer3D::BeginScene's and, before that, as
  Scene::RenderRuntime's own time. It is GPU time, not CPU work, and is now
  FrameResources::BeginFrame.

RTX 4090 timing A/B, 2026-12-20 00:55-01:47, uncontended (a GPU timing grant, no builds): Close,
Forward, native, 60 frames per cell, ABBA per backend (base, head, head, base), each run one
`capture-amd-kestrel.py --campaign probes --arm NoCrowd` campaign of four cells (Full and NoCrowd,
AB and BA). Before is 99ce6d2a1 (the zones without the material fix), after the branch head's
engine. Each value is the mean of the two runs per arm; each run's value is the mean of its two
cells' per-frame medians. "Spread" is the larger identical-arms difference (base 1 vs base 2,
head 1 vs head 2). Frame is `completedMs` p50; zones are median self time per frame, in ms.

| NoCrowd | Vulkan before | Vulkan after | OpenGL before | OpenGL after |
|---|---:|---:|---:|---:|
| **Frame p50** (spread) | **32.86** | **19.02** (1.78) | **18.07** | **18.43** (0.29) |
| FrameResources::BeginFrame (frame-fence wait) | 0.00 | 0.00 | 0.26 | 8.19 |
| Renderer3D::BeginScene | 0.40 | 0.43 | 0.23 | 0.26 |
| Submit3D::Models (one zone before the split) | 21.13 | 0.00 | 10.84 | 0.00 |
| Submit3D::ModelGate | | 0.05 | | 0.03 |
| Submit3D::ModelDraws | | 5.14 | | 2.70 |
| Submit3D::ModelRecords | | 2.37 | | 1.39 |
| Submit3D::TerrainDraws | 0.51 | 0.50 | 0.21 | 0.23 |
| Submit3D::TerrainAndWater | 0.58 | 0.44 | 0.12 | 0.13 |
| Submit3D::FoliageDraws | 0.09 | 0.09 | 0.09 | 0.09 |
| The largest of the other 17 (Submit3D::Lights) | 0.02 | 0.02 | 0.01 | 0.01 |
| Scene::RenderRuntime (self) | 0.01 | 0.01 | 0.00 | 0.00 |

| Full (20,000 requested, 21,313 active) | Vulkan before | Vulkan after | OpenGL before | OpenGL after |
|---|---:|---:|---:|---:|
| **Frame p50** (spread) | **987.6** | **929.0** (2.7) | **571.4** | **568.8** (2.3) |
| FrameResources::BeginFrame | 0.00 | 0.00 | 0.01 | 0.01 |
| Renderer3D::BeginScene | 22.09 | 22.55 | 15.29 | 15.48 |
| Submit3D::Models | 21.11 | 0.02 | 11.26 | 0.00 |
| Submit3D::ModelGate / ModelDraws / ModelRecords | | 0.06 / 5.13 / 2.72 | | 0.03 / 2.76 / 1.72 |
| Submit3D::TerrainDraws / TerrainAndWater / FoliageDraws | 0.65 / 0.40 / 0.10 | 0.65 / 0.40 / 0.10 | 0.29 / 0.20 / 0.12 | 0.28 / 0.20 / 0.11 |
| The largest of the other 17 (Submit3D::Lights) | 0.02 | 0.02 | 0.02 | 0.02 |
| Scene::RenderRuntime (self) | 0.01 | 0.01 | 0.01 | 0.01 |

The model submission drops from 21.1 to 7.6 ms on Vulkan and from 10.8 to 4.1 ms on OpenGL. On
Vulkan NoCrowd the frame follows it: 13.8 ms faster, eight times the identical-arms spread. On
OpenGL NoCrowd the frame does not move (+0.35 ms, about the spread), and the frame-fence wait
grows by 7.9 ms (0.26 to 8.19 ms) where the model submission saves 6.7: the CPU now waits on the
GPU instead, which points to a GPU-bound frame on the 4090. The cells' OpenGL GPU timestamps
include CPU submission gaps, so they cannot prove the GPU is saturated. The Full cells are
dominated by render-side work the guests add (Full minus NoCrowd is about 550 ms on OpenGL and
950 ms on Vulkan; the simulation step is 0.09 to 0.16 ms); Vulkan gains 58.5 ms there, more than
the model zones explain. Zones this branch does not touch moved too (Shadow::BuildMeshBatches
-18.0 ms and ShadowPass::Csm -8.7 ms on Vulkan, Shadow::BuildMeshBatches +4.8 ms on OpenGL), with
no common sign across the backends, so the rest of the Full difference is not attributed here.
The daytime cells before this run showed a 24 ms OpenGL fence wait; uncontended it is 0.26 ms
before the fix. The daytime runs shared the box with builds and another GPU client, which this
comparison does not separate from any other difference between the two sessions. Captures:
`build-cached/timing2088/<backend>-<run>-<arm>/`. The head binary's build id reads
`27ecd94123-dirty`: it was linked with 28465e083's test-only edit uncommitted, and the engine
sources are identical from 27ecd9412 to the branch head. `report-kestrel.py` refuses a dirty
build id, so the head captures do not pass its validation; the numbers above come from the raw
`frames.jsonl` of every cell (`completedMs` and the zone spans, the fields the report reads).

The other 17 are Scene::Submit3D, Scene::Skybox, Scene::RuntimeUI, GameModule::PresentFrame,
TimeOfDaySystem::Apply, VideoSystem::OnUpdate and Submit3D::Lights, ::FoliageInstancing,
::FoliageInteraction, ::Animated, ::Decals, ::FogVolumes, ::InstancedMeshes, ::Meshes, ::Tiles,
::UnderwaterFog, ::Water. Five more zones never opened in these Forward cells. Submit3D::Cloth
and ::Fluids open only for cloth or fluid content, which the scene has none of.
Scene::InterpolatePoses and ::RestorePoses open only on a frame that blends render poses between
ticks, and the capture's frames do not. Submit3D::VirtualGeometry opens only on Deferred: it ran
in every frame of the Deferred cells, at a median of 0.00 ms.

The simulation digest and the shadow caster counts are identical before and after on every path
and backend. The stress frame is not pixel-deterministic (snow grain, wind-swayed trees and
snowflakes differ between two runs of one binary), so its PNG A/B sits inside the identical-arms
spread; the deterministic model evidence (SubmeshMaterialParity's Model frames, the renderer
state-machine harness on all three paths, ParallelRecording) is byte-identical before and after.

### Limits of this capture

- The harness opened Stress::Step and Stress::Render with a macro that is empty in the test
  binary, so the frames lack their two roots and the committed report rejects them. The tables
  above wrap each frame in one root spanning its work wall, so only the unscoped row depends on
  that wrapper. The capture now records both roots and fails if either is missing.
- OpenGL at speed 5 left the busy window after about 33 of 60 frames. Speed 5 now runs 24 frames on
  every backend. The OpenGL speed-5 cells ran at 24 frames, the Vulkan ones at 60.
- Two pairs per arm give no confidence interval. The crowd and shadow effects are 13 to 25 times
  the identical-arms spread and HoldClock 3 to 4 times; the lift and forest rows are within it.
- The RX 5600 XT cells ran later, at 16d4064c6; see the next section.

## RX 5600 XT results, 2026-12-18

Measured on the olo-ci server (RX 5600 XT, Mesa radeonsi, Ryzen 7 3700X, Linux, headless EGL
OpenGL) at 16d4064c6, native 1920 × 1080 Forward, default quality:
[profile run 50325663730](https://github.com/drsnuggles8/OloEngineBase/actions/runs/50325663730)
and [probe run 50390283324](https://github.com/drsnuggles8/OloEngineBase/actions/runs/50390283324)
at 0cd46a610, which changed only the capture tooling (script, tests, README), not the engine
build. 21,300 to 21,313 guests were active in every cell. At speed 1 every view reached the same
simulated second and state digest as both 4090 backends. All numbers are ms per frame.

| View | RX 5600 XT p50 / p95 | RTX 4090 OpenGL p50 / p95 | Simulated s per s, RX (4090 GL) |
|---|---:|---:|---:|
| Close, speed 1 | 1014 / 1059 | 557 / 612 | 1.0 (1.8) |
| Mountain, speed 1 | 473 / 516 | 291 / 334 | 2.1 (3.4) |
| Busy tour, speed 1 | 703 / 1033 | 400 / 591 | 1.4 (2.5) |
| Close, speed 5 | 1142 / 1171 | 661 / 712 | 105 (273), saturated |
| Mountain, speed 5 | 606 / 636 | 368 / 416 | 198 (426), saturated |
| Busy tour, speed 5 | 833 / 1138 | 475 / 710 | 142 (350), saturated |

The Radeon frame is 1.6 to 1.8 times the 4090's and CPU-bound in the same way: apart from the
ShadowPass bracket, the largest GPU passes at Close are ScenePass (14.6 ms), its depth prepass
(8.3 ms) and GTAO (2.3 ms). The Close and Mountain medians match the original archive below
(1032 and 489 ms).

**ShadowPass is CPU caster batching here too.** At Close, speed 1, ShadowPass/Csm reads 510 ms p50,
of which MeshCasters 492 ms, while Shadow::BuildMeshBatches takes 478 ms of CPU and
Shadow::SubmitMeshBatches 40 ms. The batching alone accounts for the bracket, so the archive's
ShadowPass (510 ms p50, 519 ms p95) was dominated by CPU work between OpenGL timestamps; any GPU
shadow rendering inside it cannot be separated on OpenGL. At Mountain the pass
takes 0.4 ms. The caster census is the same on both machines (2,005 / 3,708 / 4,208 / 4,269 mesh
draws per cascade), because the simulation state is.

Mean self time per frame on the calling thread, Close, speed 1, profile campaign:

| Zone | RX 5600 XT | RTX 4090 OpenGL | Ratio |
|---|---:|---:|---:|
| Shadow::BuildMeshBatches | 478 | 250 | 1.9 |
| GPUScene::CommitInstances | 116 | 71 | 1.6 |
| Crowd::ExtractAndRegisterCasters | 114 | 89 | 1.3 |
| GPUScene::RemoveUnstaged | 59 | 42 | 1.4 |
| GPUScene::UploadInstances | 56 | 5 | 11 |
| Scene::RenderRuntime | 52 | 28 | 1.9 |
| Shadow::SubmitMeshBatches | 40 | 15 | 2.6 |
| GPUScene::EndExtraction | 30 | 5 | 6 |
| Crowd::CullDispatch | 24 | 12 | 2.0 |

Most zones cost 1.3 to 2 times the 4090 host's. The machines differ in CPU, GPU, OS and driver at
once, so these ratios do not isolate a cause. Instance upload and the end of extraction cost 6 to
11 times as much on the Radeon host, about 75 ms more per frame; both serve the
per-frame GPU Scene instance table that fix 3 removes. At Mountain no guest casts into a cascade
and the GPU Scene rows lead again: CommitInstances 115, ExtractAndRegisterCasters 100,
RemoveUnstaged 57 and UploadInstances 56 ms.

Paired AB/BA probes at Close, speed 1, two pairs per arm, median change in p50. The identical-arm
pairs differed by +1.2 and −2.4 ms. Three cells overlapped the host's half-hourly `pmlogger_check`
(the host journal starts it at each of the three times) and were repeated in fresh processes
(`contention.tsv` in the artifact); each repeat is within 6 ms of the same arm in the other pair.

| Removed | RX 5600 XT | RTX 4090 OpenGL | Frame left, RX p50 |
|---|---:|---:|---:|
| All guests (NoCrowd) | −985 | −562 | 25 |
| Guest shadow casting only | −582 | −323 | 429 |
| All shadow maps | −603 | −307 | 425 |
| Simulation held (HoldClock) | −218 | −73 | 795 |
| Lifts | −44 | −35 | 966 |
| Forest | −7 | −10 | 1002 |
| Half shadow resolution | −3 | +1 | 1009 |

Guest shadow casters are again nearly the whole shadow cost: without them Shadow::BuildMeshBatches
falls from 480 to 1 ms (means over both pairs). HoldClock saves three times as many milliseconds as
on the 4090 (21 % of the frame against 13 %). With the guests still, GPUScene::UploadInstances falls
from 56 to 0 ms, EndExtraction from 29 to 1, CommitInstances from 114 to 64, RemoveUnstaged from 57
to 33 and Crowd::CullDispatch from 26 to 2 ms, so on this host the per-frame instance table that
fix 3 removes weighs more. The lift row is beyond the identical-arms spread in both pairs (−46 and
−43 ms). The forest and half-resolution rows vary between their pairs (+0.3 / −14.7 and −6.8 /
−0.2 ms), so they show no clear effect.

The ranking holds on the Radeon. Fix 1's measured upper bound is −582 ms. Fix 3 targets the
instance-table work behind most of HoldClock's 218 ms, against 73 ms on the 4090.

## What the original Radeon capture can tell us

[Run 49773118673](https://github.com/drsnuggles8/OloEngineBase/actions/runs/49773118673),
artifact `kestrel-stress-amd`, revision `faf10f3bb4`, Linux Mesa 25.2.7 on RX 5600 XT.
Each view had 1,000 consecutive CPU and GPU IDs at speed 1, Forward, 1920 × 1080. The minimum
was 21,309 active guests. Both reached second 42,360 with the same state digest.
The archive predates CPU exclusion and the explicit clean-build field. Use it for diagnosis
only. The current report correctly rejects it as a controlled baseline.

The rows below give nearest-rank p50 / p95 in ms. For each measured GPU ID, sum the parent
passes and subtract that sum from the timestamp interval **on that frame** before ranking.
Driver waits and CPU submission gaps can sit between GL timestamps, even inside a bracket.

| Interval | Close | Mountain |
|---|---:|---:|
| Complete frame | 1032.474 / 1086.054 | 488.668 / 536.113 |
| GPU timestamp interval | 1029.984 / 1082.347 | 481.168 / 528.024 |
| Parent pass sum | 538.273 / 551.529 | 20.478 / 22.924 |
| GPU interval outside parent passes | 491.855 / 545.393 | 458.761 / 507.259 |
| ShadowPass | 510.209 / 519.148 | 0.420 / 0.436 |
| ScenePass | 14.342 / 14.598 | 10.020 / 10.067 |
| ScenePrepassPass | 8.279 / 9.318 | 7.359 / 8.043 |
| GTAOPass | 2.287 / 2.290 | 0.484 / 0.490 |
| CloudscapePass | 0.243 / 0.244 | 1.352 / 1.375 |
| GPU Scene extraction interval on CPU | 371.062 / 425.431 | 341.949 / 383.605 |
| Animated submission on CPU | 159.361 / 201.434 | 135.400 / 172.183 |
| Crowd mapping | 6.167 / 6.286 | 6.076 / 6.173 |
| Frame fence wait | 0.188 / 0.295 | 0.159 / 0.259 |
| Simulation | 0.147 / 0.181 | 0.135 / 0.174 |

Investigate two costs independently.

1. At Close, ShadowPass dominates the parent passes. Both process logs switch from the
   initial 1024² map to four 4096² cascades for the workload. Total draw counts at p50 were
   16,244 and 1,830 respectively. The archive omits nested brackets and per-cascade counts,
   so attributing the difference to guests or trees requires the controls below.
2. Mountain still takes almost half a second with a sub-millisecond ShadowPass. Both views
   upload 57,971,360 crowd input bytes at p95. Crowd submission is inside the extraction
   interval. Use the self times below to separate member uploads, extraction, instance commit
   and rendering. Only 16 frames per view advanced the logical clock, so simulation p95
   hides tick costs. Compare active ticks and achieved rate separately.

## Reproduce

Build clean Release `OloEngine-Tests` with `OLO_GAME_PROJECT=KestrelProject`. Follow the
[host and reservation rules](../../OloEditor/KestrelProject/Benchmarks/README.md#kestrelstress).
Use a new directory for each run. Inspect the schedule first with `--plan-only`.

```powershell
python scripts/perf/capture-amd-kestrel.py --campaign profile --backend vulkan --output build-cached/profile-vk
python scripts/perf/report-kestrel.py build-cached/profile-vk
python scripts/perf/capture-amd-kestrel.py --campaign probes --backend vulkan --output build-cached/probes-vk
python scripts/perf/report-kestrel.py build-cached/probes-vk
```

Repeat under OpenGL. On a free Radeon dispatch `gpu-conformance-amd.yml` with
`kestrel_benchmark=profile` and then `kestrel_benchmark=probes` on the same published SHA.
The two campaigns use the existing runner reservation and separate processes. The profile
covers Close, Mountain and the busy tour at speeds 1 and 5. Speed 1 runs 120 frames per
stationary pose and 300 for the tour. Speed 5 runs 24 to stay in the busy period on a fast host. Report
the actual rate even when the step budget saturates. These short traces give no p99 gate.

In `frames.jsonl`, each zone stores name, depth, start and duration in milliseconds on the
calling thread. The CPU ring covers simulation through frame submission. Worker work can
appear as a join in the caller. The windowless test omits desktop swap and presentation.
The report ranks mean self time per frame after excluding direct children. Inactive frames
contribute zero. Keep fence time separate from the cost of the enclosing scope.
Nested GPU rows sum repeated brackets **within** each measured ID. On parallel Vulkan,
worker brackets may be unavailable. Use GL for caster-class timings.

## Interpret the controls

The probes campaign uses 60 measured Close frames per fresh process at speed 1. Use
`--arm NoGuestShadows` or another probe name for a single AB/BA block. Start with `Full`
against itself. Treat a two-pair difference as exploratory. Check both signs, A/A spread,
host records and the saved images before estimating a fix. A removal measures all its
downstream effects. Never add its delta to the delta of another removal.

| Probe | What changes |
|---|---|
| Full | Identical arms for noise |
| NoCrowd | Skip guest mapping and drawing while the world advances |
| NoGuestShadows | Clear shadow casting on the crowd owners, keeping guest rendering |
| AllGuestShadowCascades | Let guests cast into all four cascades again, undoing #2086's 0–1 limit; since #2085 removed that limit, the same as Full on a build that has it |
| NoForest | Remove all foliage, including its shadow work |
| NoLifts | Omit the lift models and carrier presentation |
| NoShadows | Disable shadow maps |
| HalfResolution | Halve each cascade dimension with the same split scheme and count |
| HoldClock | Repeat the initial presentation without advancing the world or carrier motion |
| RayRecords | Write the crowd's ray records, and on Vulkan build the acceleration structures, although nothing traces them: the cost every frame paid before #2167. Paired at Close and Mountain |
| ClipBatches | Draw the crowd with a batch per body and clip, as before the shared pose store (#1928). Paired at Close and Mountain |
| ClipBatchesNearBones | The same without the near tier's posed vertices. Its other side is ClipBatches, not Full. Paired at Close and Mountain |

Each frame also counts what it prepared for rays: `crowdRayRecords`, `tlasInstances`, `tlasBuilds`
and `blasBuilds` (#2167). A RayRecords pair is refused when any frame of its Full side counts one of
them, when any frame of the other side leaves out a body part (`crowdBodyParts`) or, on Vulkan, an
instance, or when the two sides stood at different cameras. The total `tlasInstances` cannot show a
missing guest, because other instances make up for it. So on Vulkan no instance may be refused
(`tlasSkipped` is 0) and no structure may have failed (`tlasComplete` is true).

A pair of the two crowd path probes is refused when a frame drew with another path than its side's (`crowdPath`), or
uploaded the members other than once (the pose store) or once per body part (the batches).
[The clip store's document](crowd-clip-store-1748.md#step-0-the-measurement) has the run they are for. Both leave with the old path.

Read `report.json` for raw per-run percentiles, GPU subpasses, simulation and paired deltas.
The census uses one extra frame at the final pose outside timing. Mesh instances count
submesh submissions. Subtract the matched NoGuestShadows and NoLifts counts separately
to isolate each family. Terrain counts patch draws. Tree lists give card and mesh cull
outputs per layer. They can overlap during transitions and a missing readback stays null.
Inspect the actual frames before accepting any optimization.

The probes campaign frames Close, and Mountain for RayRecords and the crowd path probes only. For other poses, run `--campaign visual` or
`--campaign tour` twice with the same options and a new `--output`, once with `--probe <name>`
and once with `--probe Full`. Both sides then take the same profiled path. Narrow a visual run
with `--pose station --path Forward --mode native`; each path and mode otherwise adds a cell and a
priming run. Each cell saves one image, the tour its last frame. These runs are not AB/BA pairs:
compare the saved images, not timings.
