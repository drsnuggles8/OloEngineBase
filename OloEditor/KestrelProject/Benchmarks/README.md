# Slice Valley strategy views

Use [mountain.yaml](mountain.yaml) with [Mountain.olo](Mountain.olo) to compare the
10 km playable area and its horizon at native 1920 × 1080. The lift station is a
scale blockout. The fixture isolates terrain from weather, guests and forest.
[#1757](https://github.com/drsnuggles8/OloEngineBase/issues/1757) owns the combined slice.

| Camera | Distance to the station pivot | What to inspect |
| --- | ---: | --- |
| station | 50 m | ground contact at the lift station |
| slope | 250 m | close mesh and cascade detail |
| valley | 1 km | slopes crossing patch boundaries |
| ridge | 4 km | the southern skyline beyond the playable area |
| massif | 8 km | full 10 km square and overlay footprint |

## Target-class capture

On an idle Radeon runner dispatch the branch with
`gh workflow run gpu-conformance-amd.yml --ref <branch> -f mountain_benchmark=true`.
The manual entry runs the visual tests, then three fresh-process pairs in alternating
order. Use separate dispatches for the crowd and mountain benchmarks so each
runs its own visual matrix. The control keeps the station, sky, light and camera motion and removes the
terrain entity. The five cuts each warm for 96 frames before 180 measured frames.
Run `python scripts/perf/report-mountain.py <capture-folder>` on the folder containing
`control-0` and `terrain-0` through pair 2 from the `mountain-benchmark-amd` artifact.
The baseline commit is `c538ec7b6`. It needs the dispatch input
`-f gtest_filter=KestrelSliceTerrain.CommittedHeightmapIsTheImportOfTheCommittedCrop`
and uses the PNG directly with the original untessellated drawing path.

For the terrain pass cost subtract each control's colour and depth prepass medians
from the matching loaded scene's, then add only the measured terrain caster
bracket. The result is the median of these three sums. Use the median of the
three paired changes in GPU frame median for the full workload increment.
A frame difference includes work that changes with depth coverage. Nested shadow
rows are already within their parent. Treat an absent timing as unknown.
This experiment measures typical GPU cost. It has too few frames for a p99 gate.
The renderer reports live plus retiring GPU backing by owner, with format estimates
on OpenGL. The host trace records process RSS high water in KiB and render-node
clients. Reject any shared capture.

## Local verification

From the repository root, run the Release test executable with
`--gtest_filter=AllPaths/MountainTerrainEvidence.*`, then repeat with
`--olo-rhi=vulkan`. For 241 consecutive Forward frames from 50 m to 8 km, logarithmic
in distance, with the camera pitch rising from 60° to 84.693°, run
`python scripts/film/film.py run mountain-zoom` and inspect the numbered pictures and the
contact sheet it names ([play-and-film.md](../../../docs/guides/play-and-film.md)).
The same suite captures the ridge with and
without the horizon and checks the overlay at native and 60% render scale plus
4× MSAA on Deferred. Forward paths have no MSAA control. See the
[terrain guide](../../../docs/guides/terrain-at-scale.md) for the sampling and
editing contract.

## Forest

Use [Forest.olo](Forest.olo) to exercise the start scene's conifers over the
same five poses. The test compares the layer settings with the game scene
after resolving the project prefix. The same renderer runs in both scenes.

On the idle self-hosted RX 5600 XT dispatch
`gh workflow run gpu-conformance-amd.yml --ref <branch> -f forest_benchmark=true`.
The [capture script](../../../scripts/perf/capture-amd-mountain.py) uses the
unmodified mountain as the control, including its caster work. The workflow
uploads the six independent traces in `mountain-benchmark-amd`.
Run `python scripts/perf/report-mountain.py <capture-folder> --forest`.
Compare the median and nearest-rank p95 of the complete per-frame foliage
sums in each pair. Each sum adds the nonnegative change in
`ScenePass/Color` at the matching control index to include canopy shading. A whole-frame
difference also includes changes to downstream passes, so the report gives
that separately. The five timed poses match the terrain benchmark. The extra
close view and the cut sequence use synchronous readbacks for correctness only.

Run `--gtest_filter=AllPaths/ForestEvidence.*` on both backends. Inspect
`Forest_*` against `ForestOff_*`, especially the ridge skyline, the two edges
of the gameplay field in Massif, and the 30 m strip in ValleyCleared. The
[shared sequence](../../../OloEngine/tests/Rendering/PropertyTests/StrategyCameraSequence.h)
visits eight discontinuous poses and then zooms out and in for 65 frames
without settling between cuts. Each frame checks the active cull streams,
including both card and mesh demand. The stats ring also records drops across
all views. Use this same path in #1757 with the combined workload.
## KestrelStress

Use [the integrated budget](../../../docs/analysis/kestrel-performance-budget.md) for #1757.
The [manifest](../../assets/benchmark/manifests/kestrel-stress.yaml) pins the seven
stationary poses and the [scene](../Assets/Scenes/KestrelStress.olo) uses Forest's three
tree-line rules and the same Copernicus GLO-30 heightfield, with its
[notice](../Assets/Terrain/SliceValley/NOTICE.txt). Use the module-enabled evidence host
below. A generic still capture cannot advance this workload.

Build Release with `-DOLO_GAME_PROJECT=KestrelProject`, targets `OloEngine-Tests` and
`OloServer`. On Windows use the `dev-cached` preset. The script runs
`build-cached/OloEngine/tests/Release/OloEngine-Tests.exe` and
`bin/Release/OloServer/OloServer.exe`. Configure from a clean checkout before building both.
Use a fresh process for every cell. Reserve an idle machine first.
On olo-ci, confirm both GPU slots are free and keep clear of the nightly. Dispatch
`gpu-conformance-amd.yml` with `kestrel_benchmark=baseline` on the revision to measure.
Timed dispatches reserve both runner slots before checkout. The capture checks the peer
lock and records host CPU time outside the runner service in `reservation.tsv`. It counts
CPU charged to cgroups (other users, services, containers), not kernel threads or interrupts,
which include the driver work the benchmark itself causes. It refuses to run while a userspace
process sits in the root cgroup, where no cgroup counter would see it. Reject above 10% of one core over
the interval from the newest poll at least 5 s old to now, or above 500 ms before 5 s have passed.
Counters exist only at polls, so that interval is 5 s plus up to one 0.25 s poll, or the whole gap
after a delayed poll, and the budget scales with its length. A single quarter second is too short:
the host's metrics daemon alone bursts past 10% of a core in one. A trip inside a cell discards
that cell's process, lists it in `contention.tsv`, waits up to 2 min for a quiet 5 s window and repeats the cell,
up to three attempts: the host's own timers (`pmlogger_check` every 30 min, `dnf-makecache` hourly)
each take about a core-second, more than a 100-minute campaign could avoid. Contention that outlasts
three attempts or 2 min, a lost peer slot, a shared render node or a userspace process in the root
cgroup stops the campaign.
Keep the matching
`reserved.json` completion record. The visual sweep needs only one slot.
For local trends use the PC timing claim. Run from the repository root.

```powershell
python scripts/perf/capture-amd-kestrel.py --campaign baseline --backend opengl --output build-cached/stress-gl
python scripts/perf/report-kestrel.py build-cached/stress-gl
python scripts/perf/test_kestrel.py -v
```

Use a new output directory for each run. Switch to `--backend vulkan` only on the Windows
trend host. Inspect `--plan-only` before reserving time. Split long local campaigns with
`--pose` and the paired campaigns with `--arm`. Never truncate a measured run to meet a
window. Only the two busy views at native settings are the baseline.

| Campaign | Work per backend |
|---|---|
| baseline, ultra | Integrated speed 1, station close and whole mountain, each separately |
| tour | 300 frames as in the offline package, with close, 50 m to 8 km zoom, mountain and five cuts |
| speeds | Real CP1 guests, each speed 1 to 5 at close, mountain and tour. Inspect the matched OloServer report separately |
| visual | Synthetic 20k on all three paths at native, 67% scale, spatial and requested temporal Quality, plus Deferred 4×. Inspect the resolved mode and fallback |
| calibrate, arms | Synthetic 20k A/A then Full minus each single omission and Terrain. Alternate AB and BA. Two pairs are exploratory. Use enough independent pairs for an interval |
| ladder | Five strategy poses by 5k, 20k, 50k, 100k and 200k synthetic skiers, each paired with NoCrowd |

Warm graphics at the first pose with the clock held at 11:30. Advancing speed 5
during the 96 warm-up frames could carry the world past closing before the end
of the profile. Both the package and evidence host feed the manifest's fixed
1/60-second step per measured frame. The achieved rate divides actual simulated
progress by measured wall time. Report a miss when a slow renderer cannot keep
up. The interactive editor preview follows live frame deltas.

The synthetic mover has no guest world. It uses precomputed paths, seeded phase and 4 m/s
chair stand-ins. Integrated starts the CP1 January 1958 stress fixture at 11:30, seed 42.
The sandbox's 1950 start is unchanged. The 23,000 daily visitors are a demand input.
The active count sums skiing, deciding, queuing and riding. Count every submitted member,
including off-camera guests. The 64 authoritative two-lift groups feed GuestCrowd's poses.
Their presentation projects the proxy plane into ten corridors on the DEM. Ten double-chair
visual lines, 190 towers, 800 carriers and 40 huts and ticket offices are art-load stand-ins.
Carrier timing and seat placement are illustrative pending #1744. Never infer lift capacity
from the ten visual lines. Replace those stand-ins and repeat both controls when #1744 lands.

Each cell retains the requested options, the test log, raw CPU rows, GPU retirements,
the allocation owners, final visible near/mid/far counts, host trace and PNG. Read GPU times
by resolved ID, never by row position. Crowd input bytes count each successful member buffer
upload per mesh part before LOD selection. GPU scene instance writes are a separate channel.
Near, mid and far draw together. The paired GPU difference describes the population rung.
It cannot assign costs to individual LOD draws. No per-LOD timers are available.

Run `--campaign visual` once with the default Full scene and again with `--arm Terrain`
and a separate output directory for the matching Off images. Match path, mode and pose.
Use `--arm NoUI` to isolate the HUD. The Forward+ graph skips clustered light culling
when the sun is the only light. Verify active culling separately with a local light.
Foliage readbacks can skip frames. A null `overflowFrames` means incomplete coverage.
Use `observedOverflowFrames`, `foliageReadbacks` and `firstFrameDropped` to describe what was seen.

Check the Full and Off images for moving chairs and guests, station visibility, tree holes,
snow and three readable panels. Inspect the cuts and zoom separately. For a live editor Play preview,
set `OLO_KESTREL_PREVIEW=tour` (or any individual pose name) in the editor process,
open the Kestrel project and play `Scenes/KestrelStress.olo`. This stops after 300
frames. Leave the variable unset in the runtime and tests. A short run can
diagnose motion but supplies no p99 gate. Keep the report, including rejected rows, with
the build logs. Use the same SHA, preset, camera and driver for repeats.
