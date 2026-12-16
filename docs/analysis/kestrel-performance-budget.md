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
| Terrain and horizon | 1.0 | 3.0 | Use Terrain, keep the same camera and light |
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
arm in alternating fresh-process pairs with A/A noise measured separately. An absent confidence
interval means insufficient independent pairs. No p99 gate below 1,000 valid frames per pose
per run. Never pool poses, tours, cuts, stress rungs or hosts to reach that count.

At default quality a peak above **5.0 GB** (decimal bytes) triggers #434 for the milestone.
Above **6.0 GB** also flag #1343 admission and recovery. Keep tracker estimates distinct from
device counters and record missing readings as unavailable. Check Ultra separately. A failure
or missing category stays open. Repeat before and after each layer replacement, preset change,
driver change or renderer change through CP6. Keep the prior run and explain any baseline
change. Report overruns to the owner before changing scope.

## Windows correctness checkpoint, 2026-12-16

Keep the 16.6 ms gate open. Release `bd6e881a53` ran on a Windows 11 RTX 4090, driver
621.47. The [visual campaigns](../../OloEditor/KestrelProject/Benchmarks/README.md)
overlapped other work. Each captured 30 synthetic frames after 96 warm-up frames.
These runs cannot establish a frame budget or an integrated memory peak.

| API | Full views of 117 | Terrain controls of 117 | Valid Full GPU intervals | Full foliage readbacks | Highest tracked GPU bytes in Full |
|---|---:|---:|---:|---:|---:|
| OpenGL | 52 | 117 | 1,560 | 1,469 | 3,134,100,705 |
| Vulkan | 54 including an isolated replay | 117 | 1,620 | 1,342 | 4,514,566,800 |

Each Full interval submitted 20,000 synthetic skiers. Each control submitted zero.
No captured interval reported an arena overflow. No observed foliage sample reported
drops. Of ten Full cut sequences, eight returned the first frame's counter. It was
missing for OpenGL Deferred and Vulkan Forward+ at 67% scale. Never fill gaps with
samples from warm-up or drain. OpenGL memory is a tracker estimate. Vulkan also
records device counters separately.

At 67% scale all three paths on both APIs kept the three HUD panels inside the
rendered rectangle after the viewport fix. The sun-only scene selects the Forward+
graph but has no local lights to cull. In editor Play, adding one point light at the
valley station in a private copy activated Forward+ on both APIs. The 300-frame tours
started with 21,313 submitted skiers and ended with 21,289. The packaged launcher
ran its C# startup script and displayed all three credits on both APIs. The timed
package tour is still owed.

**Open Vulkan fault.** The first Deferred zoom at 67% failed during overlapping
captures. The device reported an invalid write at address zero with the last
graphics checkpoints at GTAO. This identifies neither the writer nor the cause.
Eight fresh isolated processes completed the same cell and produced identical PNGs.
Retain the failure alongside the replay. Recheck with crash instrumentation before
using this path as a stability baseline.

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
