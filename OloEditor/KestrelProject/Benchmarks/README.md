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
`--olo-rhi=vulkan`. Pass `--olo-mountain-zoom` for 241 consecutive Forward frames
from 50 m to 8 km, logarithmic in distance. The camera pitch rises from 60° to
84.693°. Inspect `Mountain_*_Zoom000.png` through `Zoom240.png` in
`OloEditor/assets/tests/visual/`. The same suite captures the ridge with and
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
