# KESTREL busiest-view frame budget

Measure a full mountain in snowfall and a close station separately at native 1920 × 1080.
Each must hold **16.6 ms p95** with at least **20,000 concurrently active simulated skiers**.
The target has a GTX 1660 or RX 5600 class GPU, 6 GB VRAM, 16 GB RAM and six CPU cores.
[The milestone](../process/north-star.md) keeps the June 30, 2027 date.
[#1757](https://github.com/drsnuggles8/OloEngineBase/issues/1757) establishes the early baseline.
[#1869](https://github.com/drsnuggles8/OloEngineBase/issues/1869) owns final CP6 acceptance.

## Working allocations

These are proposed ceilings for attribution experiments. Revisit them when a matched integrated
Radeon campaign is available. The GPU column reserves 14.0 ms across the passes and 2.6 ms for
other passes and variability. The CPU runs concurrently with the GPU. Measure end-to-end frame
time independently. Adding the two columns, subtracting unrelated controls or summing p95s
cannot predict it.

| Work | CPU ms/frame | GPU ms/frame | Evidence available before the first combined capture |
|---|---:|---:|---|
| Terrain and horizon | 1.0 | 3.0 | Absolute Terrain arm including shared overhead, at the same camera and light |
| Forest including shadows | 1.0 | 2.5 | Split cull, prepass, draws and shadows against NoForest. Report every dropped plant from the first cut |
| Crowd | 3.0 | 3.0 | 98.4 ms GL submission alone at 21,313 moving guests on the 4090, 95.4 ms over this proposal |
| Lift stations, towers, carriers | 0.8 | 1.5 | The isolated three-line and building set reached 7.751 ms p95 on Radeon at 8 km, including its control |
| Buildings | 0.7 | 1.0 | Measure separately with NoBuildings. The three-line set cannot separate their contribution |
| Snow, accumulation and clouds | 0.5 | 2.0 | Compare NoWeather at close and mountain |
| HUD and three panels | 0.5 | 1.0 | Compare NoUI at both poses |
| Simulation (#1747) | 4.0 | — | Check logical intervals, busiest ticks and complete frames at each speed |
| Other work and margin | 5.1 | 2.6 | Include present, waits and unaccounted work in the end-to-end check |

The crowd observation comes from [#2042 and the guest ladder](../../OloEditor/KestrelProject/docs/gameplay/guests.md).
The [isolated art run](https://github.com/drsnuggles8/OloEngineBase/actions/runs/49264047577/job/151565073081)
used 120 samples per arm and pose. Neither result measures the combined scene. The
[2026-12-15 Radeon nightly](https://github.com/drsnuggles8/OloEngineBase/actions/runs/49434413374)
passed after #1926. There is no combined baseline on master at the start of this work.

### Simulation proposal

Retire the 3 ms hypothesis for 5,000 guests. Reserve **4.0 ms of frame CPU** at 20,000 for
[#1747](https://github.com/drsnuggles8/OloEngineBase/issues/1747), including guest decisions,
clock, queues, economy and event delivery. This is a provisional optimization target. In the
[Release CP1 profile](https://github.com/drsnuggles8/OloEngineBase/pull/2025), speed 1 achieved
60 of 60 simulated seconds per second. Speed 4 achieved 3,599.9 of 3,600. Speed 5 achieved
7,079.9 of 21,600 under the 8 ms step budget on a contended Windows host. At noon a 60-second
tick took about 6–7 ms, already 2–3 ms over the proposed share on frames that ran one.
Half the old step budget leaves 12.6 ms for the other CPU work. This does not change the
clock budget in code. The [later needs model](https://github.com/drsnuggles8/OloEngineBase/pull/2033)
changed the workload again. Remeasure using the matched server, then publish the achieved rate
and saturation for each speed, including misses. Never skip events or reduce population to fit.
A slow speed 5 must stay visible to the owner.

## Regression record

Use the [campaign instructions](../../OloEditor/KestrelProject/Benchmarks/README.md) and
[controlled protocol](../guides/controlled-performance.md). Retain the SHA, build and test logs,
asset hashes, profile, host trace, raw frames, PNGs, report and workflow URL per run. Record
wall p50/p95/p99, deadline misses, 16.6 minus p95, frame CPU, waits, GPU interval and parent pass
sum, peak and steady RSS and VRAM. A long GL timer with a short pass sum can include CPU stalls.
Inspect parent passes individually before attributing the difference. Compare Full minus each
single omission in alternating fresh-process pairs with A/A noise measured separately. Compare
the absolute Terrain arm across revisions for the terrain budget. Full minus Terrain measures
the combined effect of the removed content. An absent confidence
interval means insufficient independent pairs. No p99 gate below 1,000 valid frames per pose
per run. Never pool poses, tours, cuts, stress rungs or hosts to reach that count.

At default quality a peak above **5.0 GB** (decimal bytes) triggers #434 for the milestone.
Above **6.0 GB** also flag #1343 admission and recovery. Keep tracker estimates distinct from
device counters and record missing readings as unavailable. Check Ultra separately. A failure
or missing category stays open. Repeat before and after each layer replacement, preset change,
driver change or renderer change through CP6. Keep the prior run and explain any baseline
change. Report overruns to the owner before changing scope.

## Radeon diagnostic, 2026-12-16

See [busy-view attribution](kestrel-busy-view-profile.md) for the pass breakdown and paired experiments.

Repeat [run 49773118673](https://github.com/drsnuggles8/OloEngineBase/actions/runs/49773118673)
with both slots reserved before using it as a baseline. The `kestrel-stress-amd` archive
at `faf10f3bb4` shows one render client per view but cannot exclude CPU-only jobs.
Release on Linux, RX 5600 XT, Mesa 25.2.7 OpenGL, native 1920×1080 Forward, default Full
at speed 1 had at least 21,309 active guests in each view.

| View | Wall p50 / p95 / p99 ms | GPU p95 ms | Misses above 16.6 ms | Peak tracked VRAM / process RSS GB |
|---|---|---:|---:|---|
| Close | 1032.474 / 1086.054 / 1108.687 | 1082.347 | 1000/1000 | 4.153 / 2.599 |
| Mountain | 488.668 / 536.113 / 558.334 | 528.024 | 1000/1000 | 4.153 / 2.492 |

Device heap readings were unavailable. Both views saturated at 0.927 and 1.960 simulated
seconds per wall second respectively against 60 requested. Their digests matched at
second 42,360. None of the five server endpoints fell on that second.

## Windows correctness checkpoint, 2026-12-16

Keep the 16.6 ms gate open. Release `bd6e881a53` ran on a Windows 11 RTX 4090, driver
621.47. The [visual campaigns](../../OloEditor/KestrelProject/Benchmarks/README.md)
covered nine camera sequences per setting. Forward, Forward+ and Deferred each ran
native, 67% scale, spatial and temporal requests. Deferred also ran 4× MSAA.
All Vulkan temporal requests fell back to spatial (`backendNotOpenGL`). Each cell
captured 30 synthetic frames after 96 warm-up frames. Some runs overlapped other
work. These results cannot establish a frame budget or an integrated memory peak.

| API | Full views of 117 | Terrain controls of 117 | Valid Full GPU intervals | Full foliage readbacks | Highest tracked GPU bytes in Full |
|---|---:|---:|---:|---:|---:|
| OpenGL | 117 | 117 | 3,510 | 3,347 | 3,134,318,033 |
| Vulkan | 117 including two isolated replays | 117 | 3,510 | 3,093 | 4,514,566,800 |

Each Full interval submitted 20,000 synthetic skiers. Each control submitted zero.
All 234 Full/Terrain pairs differed above the HUD by more than 12/255 in at least
559,972 pixels. Every Full image had at least 129 bright pixels in each of the
three dark HUD panels. No retained interval reported an arena overflow. No
observed foliage sample reported drops. Only 23 of 26
Full cut sequences returned the first frame's foliage counter. It was missing for
OpenGL Deferred and Vulkan Forward+ at 67% scale and Vulkan Forward with spatial
upscaling. Missing samples remain unknown.

**Flag #434 for the Vulkan Deferred close-up with 4× MSAA.** On the default preset,
`0113-close-Full-20000-s0` reported a device-local heap snapshot of 5,126,647,808
bytes alongside the 4,514,566,800-byte tracker peak. The native 1× close-up
(`0077-close-Full-20000-s0`) reported 4,760,170,496 heap bytes. Check the heap
snapshot and tracker peak independently. They overlap, so never add them. OpenGL has only the tracker
estimate. Recheck both configurations under a quiet integrated workload.

Editor Play covered all six API and path combinations. The sun-only scene has no
local lights to cull. Adding one point light in a private copy activated Forward+
on both APIs. The 300-frame tours went from 21,313 to 21,289 submitted skiers.
The Vulkan Deferred tour and close replay at `591545adfc` yielded 34 fresh
screenshots after excluding nine stale ones. Close views show stippled conifers
and skiers intersecting the hut. The packaged launcher ran its C# startup script
and displayed all three credits on both APIs. The timed package tour is still owed.

**[Two Vulkan device losses](https://github.com/drsnuggles8/OloEngineBase/issues/2057) remain open.** The first Deferred 67% zoom and native
valley launches failed during overlapping captures. Both reported an invalid write
at address zero and graphics checkpoints at GTAO. Both requests passed in isolation.
An instrumented build at `591545adfc` with Nsight Aftermath armed completed eight isolated
replays of each request without another loss. Keep the failed launches alongside
the replays. The writer and cause remain unknown.

## Published Windows evidence checked 2026-12-16

| Device | Vulkan 1.4 | VK_EXT_descriptor_heap |
|---|---|---|
| GTX 1660 and 1660 SUPER | [NVIDIA's Vulkan list](https://developer.nvidia.com/vulkan-driver) names both Turing devices and lists Windows 621.61 on Dec 11, 2026 | [NVIDIA, June 25, 2026](https://developer.nvidia.com/blog/streamlining-resource-binding-with-end-to-end-support-for-vulkan-descriptor-heaps/) reports driver support from 610. Confirm extension and feature on the actual SUPER |
| RX 5600 and 5600 XT | [Khronos, Jan 30, 2025, submission 893](https://www.khronos.org/conformance/adopters/conformant-products) lists both on Windows 10 x64 | [AMD's Windows list](https://www.amd.com/en/resources/support-articles/release-notes/rn-rad-win-vulkan.html) lists the extension for 26.6.1 on June 2, 2026. The [Jan 23 preview compatibility list](https://www.amd.com/en/resources/support-articles/release-notes/RN-RAD-WIN-25-30-17-02-EXPANDED-VLK-SUPPORT.html) omits RX 5000. Device-level support remains unknown |

Keep the Linux RX 5600 XT on Mesa OpenGL. The RADV heap limitation says nothing about
Windows AMD. Record Windows RTX 4090 GL and Vulkan as trends. The optional Win10 Ryzen 5 3600,
1660 SUPER and 8 GB RAM observation gets one packaged run, with consent. Compare only the
matching tour, revision, preset, path and resolution, and label RAM pressure as a floor.
There is no Windows target observation yet, so Linux predictiveness is unknown. The owner
chooses the shipping backend. Leave #1840 and #1798 in place pending that decision.
