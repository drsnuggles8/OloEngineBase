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
GPU and 313 + 133 ms of CPU. The 519 ms ShadowPass of the Radeon archive below is very likely the
same CPU work inside GL timestamps. Confirm it on the Radeon before relying on it.

### Ranked fixes

Expected savings are at Close on the 4090 (Vulkan / OpenGL). Measured means an A/B above; zone
sum means the self times of the zones the fix removes, which may overstate.

| # | Fix | Expected | Risk | Size |
|---|---|---|---|---|
| 1 | [#2085](https://github.com/drsnuggles8/OloEngineBase/issues/2085): draw guest shadows from the crowd's GPU cull per cascade, not the CPU caster list | up to −537 / −323, measured upper bound | medium: shadow parity on CSM and VSM, both backends | effort 5 |
| 2 | [#2086](https://github.com/drsnuggles8/OloEngineBase/issues/2086), interim: guests cast shadows only into cascades 0–1 | −466 / −250 p95, measured (AllGuestShadowCascades probe, 2 AB/BA pairs, A/A −4.5 / +7.3; #2086 comment) | visual: far guest shadows vanish; at Close and `station` the frames differ about as much as two A/A frames, in foliage and weather pixels, not guest shadows | effort 2, done as the interim in #2086 |
| 3 | [#2087](https://github.com/drsnuggles8/OloEngineBase/issues/2087): keep crowd members out of the per-frame GPU Scene instance table | about −310 / −170 at Close and Mountain, zone sum with guest shadows off, including the Vulkan TLAS walk | medium-high: ray tracing, motion vectors, picking | effort 5 |
| 4 | [#2088](https://github.com/drsnuggles8/OloEngineBase/issues/2088): find the 23 / 12 ms Scene::RenderRuntime self time left without guests | up to −23 / −12, zone sum | low | effort 2 |
| 5 | Lifts and forest | −24 / −35 and −15 / −10, measured | low | not filed; below the A/A spread's order |

Not worth doing: a lower shadow resolution (measured no effect), and simulation work at speed 1.
#1928 (GPU-built crowd transforms) overlaps fix 3. None of these is a quick, safe change: each
changes what the screen shows or the crowd's engine architecture, so none landed here.

### Limits of this capture

- The harness opened Stress::Step and Stress::Render with a macro that is empty in the test
  binary, so the frames lack their two roots and the committed report rejects them. The tables
  above wrap each frame in one root spanning its work wall, so only the unscoped row depends on
  that wrapper. The capture now records both roots and fails if either is missing.
- OpenGL at speed 5 left the busy window after about 33 of 60 frames. Speed 5 now runs 24 frames on
  every backend. The OpenGL speed-5 cells ran at 24 frames, the Vulkan ones at 60.
- Two pairs per arm give no confidence interval. The crowd and shadow effects are 13 to 25 times
  the identical-arms spread and HoldClock 3 to 4 times; the lift and forest rows are within it.
- The RX 5600 XT cells are still owed. They need a published SHA and the server outside its
  nightly window.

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
| AllGuestShadowCascades | Let guests cast into all four cascades again, undoing #2086's 0–1 limit |
| NoForest | Remove all foliage, including its shadow work |
| NoLifts | Omit the lift models and carrier presentation |
| NoShadows | Disable shadow maps |
| HalfResolution | Halve each cascade dimension with the same split scheme and count |
| HoldClock | Repeat the initial presentation without advancing the world or carrier motion |

Read `report.json` for raw per-run percentiles, GPU subpasses, simulation and paired deltas.
The census uses one extra frame at the final pose outside timing. Mesh instances count
submesh submissions. Subtract the matched NoGuestShadows and NoLifts counts separately
to isolate each family. Terrain counts patch draws. Tree lists give card and mesh cull
outputs per layer. They can overlap during transitions and a missing readback stays null.
Inspect the actual frames before accepting any optimization.

The probes campaign only frames Close. For other poses, run `--campaign visual` or
`--campaign tour` twice with the same options and a new `--output`, once with `--probe <name>`
and once with `--probe Full`. Both sides then take the same profiled path. Narrow a visual run
with `--pose station --path Forward --mode native`; each path and mode otherwise adds a cell and a
priming run. Each cell saves one image, the tour its last frame. These runs are not AB/BA pairs:
compare the saved images, not timings.
