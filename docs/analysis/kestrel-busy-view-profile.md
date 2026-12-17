# Where the busiest KESTREL frame spends its time

Measure both cameras with the same simulation before choosing a fix for
[#2081](https://github.com/drsnuggles8/OloEngineBase/issues/2081). Keep [the 16.6 ms budget](kestrel-performance-budget.md),
the 20,000 active minimum and G-17. Every rendering control must preserve the simulation digest at
the same logical checkpoint.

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
stationary pose and 300 for the tour. Speed 5 runs 60 to stay in the busy period. Report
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
