# Renderer benchmark scenes, capture manifests, and hero frames (issue #974)

> **Manifest schema v2 and the character/flora reference fixtures live in
> [benchmark-reference-fixtures.md](benchmark-reference-fixtures.md)** (issue #1239): asset
> provenance, per-frame camera motion for moving sequences, and the five head / animal /
> vegetation fixtures. Version 2 is the only manifest version the parser reads; the schema
> below is the part v2 kept from issue #974's v1, and every `Assets:` record also carries the
> provenance block documented there.

Deterministic benchmark scenes + a manifest-driven capture entry point that answers the
questions the regression suite cannot: *is this frame good, which term is responsible, and
what does it cost?* This is a different product from the golden-image suite (which measures
change, not quality) and from the perf baselines (which measure cost, not quality).

For repeated A/B comparisons and separate p50/p95/p99/deadline gates, use
[controlled-performance.md](controlled-performance.md). Minimum-based microbenchmarks
remain lower-bound cost metrics, not whole-frame regression evidence.

## The two capture products — and why they can never mix

| | Regression goldens | Hero captures |
|---|---|---|
| Purpose | CI stability — "did it change?" | README / release presentation — "is it good?" |
| Resolution | modest (1280×720) | full (up to 3840×2160) |
| Tolerance | thresholded, documented per scene | none — judged by eyes |
| Update policy | `--olo-golden-rebase` after a deliberate visual change | re-captured whenever presentation improves |
| Lives at | `OloEditor/assets/tests/{golden,visual}/` (existing machinery) | `docs/images/benchmarks/` (committed) |

The split is **structural, not conventional**: the golden compare machinery only reads
`assets/tests/golden/` and `assets/tests/visual/`, and hero frames live under `docs/`,
which no test sweeps. A hero capture cannot silently become a regression golden because no
code path connects the two directories. Benchmark capture *result* directories are
git-ignored (`OloEditor/assets/benchmark/captures/`).

The committed hero gallery ([docs/images/benchmarks/](../images/benchmarks/)) stores each
frame as a quality-92 JPEG — the 4K PNG originals run to 22 MB, and the lossless frame is
always reproducible by running the scene's `*.hero.yaml` manifest:
[material-lab-hero.jpg](../images/benchmarks/material-lab-hero.jpg) ·
[courtyard-hero.jpg](../images/benchmarks/courtyard-hero.jpg) ·
[ocean-coast-hero.jpg](../images/benchmarks/ocean-coast-hero.jpg)

## KESTREL mountain performance

The [five strategy views](../../OloEditor/KestrelProject/Benchmarks/README.md) measure
terrain at 1080p against a terrain-free control. Run the AMD workflow with
`mountain_benchmark=true` to retain the paired samples, host traces and zoom frames.
`memory.owners[].gpuPeakBytes` gives the highest simultaneous live and retiring
backing for a reported owner and lifetime. Peaks can occur at different times.
On Vulkan, buffers up to 2 MiB share pages that count for the owner `Vulkan buffer heaps`.
`gpuSuballocatedBytes` is what an owner uses inside them: add it to compare owners, never to a total.

## KESTREL crowd performance

Open `KestrelProject/Assets/Scenes/KestrelCrowd.olo` to see the 5,000-member workload.
Each batch combines a rigged model, an animation state, instanced mesh placements, and
a Crowd Animation component. Each placement's `Custom` offsets its phase in cycles.
`ClipIndex` selects an individual clip from the owner's model. An absent index inherits
the owner clip. C# `SetInstanceAnimation(index, clipIndex, phase)` and Lua
`set_instance_animation` update an inline member while retaining its stable ID.

Depth and color draws share the same animation samples. All members of an owner draw
in one batch, whatever clip each plays. The bone poses of every clip lie once in a store
that all bodies with the same rig share. Near geometry is skinned from it at sixty samples
a second. Mid and far geometry use eight intervals and read tables of posed vertices, one
per body, clip and tier, which together stay below 96 MiB. A draw reads the bones instead
when its table does not fit, in the first frames of a scene, or when the previous frame used a different sampling rate at
an LOD transition. The path before (#1928), a batch per clip, is selected with
`OLO_CROWD_PATH=clips` until its measurement is done. It poses near vertices too, in a budget
of all batches: an eighth of the renderer's memory budget, 1 GiB while none is known, or
`OLO_CROWD_NEAR_POSE_BUDGET_MB` ([why](../analysis/crowd-clip-store-1748.md#the-limits-of-the-old-path)). Morph-bearing
meshes use individual skeletal draws against the owner’s current deformed vertex
surface, including its active animated mesh LOD. Placements share the owner’s morph expression.

Generate the matched SandboxProject capture inputs from the repo root:

```powershell
python OloEngine/tests/scripts/generate_perf_scenes.py --scene crowd_reference --counts 0,200,1000,5000
python OloEngine/tests/scripts/generate_perf_scenes.py --scene crowd_shared_trial --count 5000
python OloEngine/tests/scripts/generate_perf_scenes.py --scene crowd_lod --counts 200,1000,5000
```

Use the generated `Scenes/PerfStress/*.capture.yaml` manifests with the capture entry point
below. Run fresh Release processes on an idle host under the exclusive build lock. Keep
the zero-actor control, native 1920 × 1080 dimensions, seed, and 65 m camera fixed across
runs. `python scripts/perf/report-crowd.py <capture-dir> [<capture-dir> ...]` reports the
median GPU and CPU submission times, geometry packets and collapsed packets. The LOD
capture also reads each tier's indirect instance count after the timed interval. For a
target-class result, repeat the same captures on a GTX 1660 or RX 5600 and compare the
5,000-actor GPU median with the empty control from the same run pair.

The manual GPU Conformance (AMD, self-hosted) workflow can run the comparison on its RX
5600 XT. When the AMD GPU is idle, dispatch the reviewed branch with
`gh workflow run gpu-conformance-amd.yml --ref <branch> -f crowd_benchmark=true`.
The `crowd-benchmark-amd` artifact contains the raw samples, per-tier counts, crowd
images and render-node client traces. Each arm must observe its own PID as the sole
render-node client. The job summary gives the three alternating empty/5,000 pairs, the 200- and
1,000-member scaling runs, and the independent 5,000-actor control.

## Directory layout

```
OloEditor/SandboxProject/Assets/Scenes/Benchmark/   # the three scenes (.olo, committed)
  MaterialLab.olo        # material laboratory
  Courtyard.olo          # dense architectural / foliage
  OceanCoast.olo         # ocean / coast hero
OloEditor/assets/benchmark/
  manifests/             # versioned capture manifests (.yaml, committed)
  captures/              # result directories (GIT-IGNORED)
docs/images/benchmarks/  # committed hero frames
```

Scenes live under `SandboxProject/Assets/Scenes/` so the existing sweeps cover them
automatically (`AssetSceneLoad.AllSandboxScenesDeserialiseThroughEditorAssetManager`, the
four `AssetContentValidity` structural tests). Manifests live under `OloEditor/assets/`
(outside the project asset root) so they need no `AssetRegistry.oar` entry.

Scenes reference assets **by path only, never by `AssetHandle`** — a non-zero handle absent
from the binary `AssetRegistry.oar` fails `AssetContentValidity`, and the only sanctioned
way to add registry entries is an editor launch. Path spelling: `Assets/...`
(project-relative) for SandboxProject assets, `assets/...` (CWD-relative to `OloEditor/`)
for editor-tree assets.

## Capture manifest schema

One YAML file per capture product. The parser reads exactly `ManifestVersion: 2` and rejects
any other version, or an unknown top-level key, rather than shrugging.

```yaml
ManifestVersion: 2
Id: ocean-coast-hero            # result dir name; [a-z0-9-]
Product: hero                   # golden | diagnostic | hero
Scene: Scenes/Benchmark/OceanCoast.olo    # project-relative

Backends:
  Supported: [opengl, vulkan]
  # Backend-specific features are DECLARED, never silently skipped:
  Features:
    vulkan:
      UnsupportedAttachments: []          # attachment Names expected to be absent

Presets:                         # REQUIRED: one renderer-support preset per supported backend.
  opengl: gl-deferred-native      # An admission check, not a setting: RendererSettings must
  vulkan: vk-deferred-native      # state Path and RayTracedShadowsEnabled and agree with it.

Camera:                          # explicit editor-camera pose (not the scene camera)
  Id: hero
  Position: [x, y, z]
  YawDegrees: 0.0                # EditorCamera::SetPose convention: yaw 0 = -Z,
  PitchDegrees: 0.0              # +90 = +X; positive pitch tilts DOWN
  FovDegrees: 60.0
  Near: 0.05
  Far: 1000.0
# ... or a camera LIST — each later camera is a deterministic camera CUT,
# re-warmed by its own WarmupFrames (default: the manifest's Warmup.Frames):
# Cameras:
#   - { Id: atrium, Position: [...], ... }            # full warm-up
#   - { Id: vista,  Position: [...], WarmupFrames: 32 }  # post-cut settle
# The editor cuts once per shot. Motion samples after the first pose preserve
# reprojectable histories while each clock step still advances entity motion.

Output:
  Resolution: [3840, 2160]
  RenderScale: 1.0               # the DYNAMIC render scale, [0.25, 1.0]; see "Sub-scale capture"

RendererSettings:                # renderer-side state the scene CANNOT serialize
  Path: Deferred                 # Forward | ForwardPlus | Deferred
  RayTracedShadowsEnabled: false # explicit: every preset requires it
  EnableDDGI: true
  TAAEnabled: true               # lives in PostProcessSettings but is not
                                 # scene-serialized, so it is pinned here
  # also: DepthPrepassEnabled, OcclusionCullingEnabled, HZBOcclusionCullingEnabled,
  # MSAASampleCount, Upscale (Off | Quality | Balanced | Performance | UltraPerformance),
  # UpscaleTechnique (Spatial | Temporal), LightingTap (see "Lighting taps"),
  # VirtualShadowMaps (true | false), SkinDiffusion (true | false: applied over the
  # scene's SkinDiffusion block, so a diffusion-off control arm is the same scene file, #1396;
  # a skin-off arm is a different scene, with Generic materials)
  # (unknown keys are fatal — extend BenchmarkManifest.cpp to add one)

Exposure:
  Mode: Manual                   # Manual | Auto (Auto = the convergence capture)
  Exposure: 1.0

Determinism:
  Seed: 974                      # Application random seed (game-thread RNG stream)
  StartTimeSeconds: 12.0         # mock-clock t0 (Time::SetMockTime before scene create)
  FixedDtSeconds: 0.016666666    # the mock clock is STEPPED by this each frame

Warmup:
  Frames: 128                    # effective warm-up; must be >= max(PerFeature)
  PerFeature:                    # self-description: why Frames is what it is
    TAA: 8
    SSGI: 16
    Exposure: 30
    Ocean: 64
    DDGI: 128

Attachments:                     # Beauty first, then every AOV this scene wants
  - Name: Beauty
    Source: UIComposite          # a render-graph resource name (ResourceNames::*)
    Format: png
  - Name: SceneColorHDR
    Source: SceneColor
    Format: hdr                  # Radiance .hdr — full float, no [0,1] clamp
  - Name: Normals
    Source: GBufferNormal
    Format: png
    Normalize: none              # auto | none  (auto normalizes depth-like sources)

Tolerance:
  RepeatRmse: 0.0                # documented run-twice tolerance (0 = byte-identical)

Assets:                          # origin + license of every referenced asset
  - Path: SandboxProject/Assets/Models/KenneyVehicles/ship-small-hull.glb
    Origin: Kenney (kenney.nl)
    License: CC0-1.0
    # ...plus the required provenance block (Redistribution, LicenseVerified,
    # Version, Sha256, Units, UpAxis, ColorSpace, Acquisition) —
    # see benchmark-reference-fixtures.md
```

## The capture entry point

**CLI:** `OloEngine-Tests.exe --olo-capture-manifest=<path> [--olo-capture-out=<dir>]` —
a `GTEST_SKIP`-unless-flagged tool-mode case (`BenchmarkCaptureTest`), the same pattern as
`--olo-bake-shader-pack`. Requires a GL 4.6 context (skips cleanly headless).

**MCP:** `olo_benchmark_capture` runs the same core inside a live editor — this is the
route that runs manifests under `--rhi=vulkan`, since the test binary's headless context
is GL-only. Keep the editor window open for the whole capture: a minimized window renders
no frames, so the tool stops with an error naming the camera and writes no result (#1871).

Both fronts share one core (`OloEngine/src/OloEngine/Renderer/Benchmark/`):

1. parse + validate the manifest;
2. apply `Determinism` (seed, `Time::SetMockTime(t0)`) **before** the scene loads;
3. load the scene through the editor asset manager;
4. apply `RendererSettings`, `Exposure`, `Output` (render scale forced via RAII);
5. warm `Warmup.Frames` frames, stepping the mock clock by `FixedDtSeconds` each frame,
   with the manifest camera posed from frame 0;
6. capture every attachment at the final frame (native resolution, no downscale) through
   the backend-neutral readback (`RenderCommand::ReadTextureSubImage` /
   `GPUResourceInspector`);
7. write the self-describing result directory.

### Result directory contract

```
OloEditor/assets/benchmark/captures/<Id>/
  manifest.yaml       # verbatim input echo
  result.json         # everything below
  Beauty.png
  <AttachmentName>.png|.hdr
```

`result.json` records: schema version, manifest SHA-256, commit SHA, backend, GPU/driver
strings, machine tag (same key as the perf history), resolution + render scale, the
applied renderer/post-process settings, warm-up frame count and capture frame index, the
per-pass GPU/CPU timings (`GPUPassTimerPool`), renderer memory/stat counters, and per
attachment: file name, source resource, format, dimensions, min/max values.

A capture below native resolution (an upscaler, or a dynamic `Output.RenderScale`) records
the internal size, the mechanism that set it and the upscaler that actually ran; see
[benchmark-subscale-and-lighting-taps.md](benchmark-subscale-and-lighting-taps.md) (#1526).

### Schema v2 — a timing is a number **and** a status (issue #1337)

`resultSchemaVersion` is `2`. A GPU timing that could not be measured is written as
`null` with a `status` beside it, never as `0.0`.

| field | v1 | v2 |
|---|---|---|
| `passTimingsMs[].gpuMs` | always a number | the number, or `null` when unmeasured |
| `passTimingsMs[].status` | — | `valid` \| `pending` \| `dropped` \| `notStamped` \| `outOfOrder` \| `notTimed` \| `unavailable` |
| `passTimingsMs[].isSubPass` / `.parent` | — | the interval nests inside `parent`, so summing both double-counts |
| `timingValidity` | — | `measurementFrameId`, `currentFrameId`, `ageFrames`, `droppedSlots`, `stale`, `frameStatus` |
| `output.actual` | — | `renderWidth/Height` and `displayWidth/Height` as the graph really ran, or `null` |
| `output.requested` | — | an explicit echo of the manifest's declared numbers |
| `units` | — | what every number is in |

**Why `null` and not a sentinel.** `0.0` is a legal pass time. A persisted export outlives
the session that produced it, so "was that pass free, or did the readback fail?" has to be
answerable from the file alone. It now is.

**Compatibility with an export written by the old code.** Nothing in this repo reads
`result.json` except [`tools/benchmark/compare_captures.py`](../../tools/benchmark/compare_captures.py),
and that reads only `determinism.repeatRmseTolerance` and `manifest.id` — both unchanged.
So a v1 directory still compares against a v2 one and a v1 file still loads. No migration
is written and none is needed: v1 files are read-only evidence of past runs, and their
`gpuMs: 0` entries stay as ambiguous as they were. **Do not mix v1 and v2 timings in one
comparison** — a v1 zero may be either a free pass or a failed readback, which is exactly
what this version exists to separate. `resultSchemaVersion` is how you tell.

**Reading it.** Filter to `status == "valid"` before doing arithmetic; skip
`isSubPass` entries when totalling, because their time is already inside a parent's
bracket; and check `timingValidity.stale` before comparing two runs.

## Determinism contract

The engine clock is mocked and **stepped**: `Time::SetMockTime(t0 + n·dt)` each frame.
Every subsystem that reads `Time::GetTime()` (scene animation clock → water/ocean/foliage
phase, cloud advection, wake decay) therefore advances identically run to run. A capture
is a **fresh process** (or a fresh renderer session) rendering a fixed number of frames,
so the free-running frame counters (stochastic index, TAA jitter, fog/cloud indices, DDGI
frame index) hold identical values at the capture frame without new reset plumbing.

Sources that read `std::chrono::steady_clock` directly bypass the mock clock and are
converted to `Time::GetTime()` by this work (wind — which drives foliage sway, snow and
precipitation dt; fog noise time; auto-exposure adaptation dt). FSR2 is the exception in a live
session: its lock decay reads the wall clock, because the locks have to decay on real elapsed time
and a frozen mock clock would stall them. Under a mocked clock it takes a nominal 1/60 s frame
instead of either, so the delta is the same on every run and does not follow whatever else the GPU
is doing. A `UpscaleTechnique: Temporal` capture is still not declared run-twice deterministic: the
parser refuses one whose `Tolerance.RepeatRmse` is 0. Every other upscaler setting keeps the
mock-clock contract.

Known GPU-order nondeterminism (documented, avoided by scene design rather than fixed):
the PBF fluid solver, virtual-geometry software-raster depth ties, Forward+ light-cull
cluster offsets. Benchmark scenes contain no fluid; the dense scene runs Deferred. The
manifest's `Tolerance.RepeatRmse` documents the residual; the acceptance proof is running
the capture twice and diffing against that documented tolerance.

Camera cuts are deterministic the same way: a cut is a camera re-pose at a fixed frame
index, and histories re-converge over a fixed warm-up — same schedule, same result.

## AOV availability (as of this branch)

Any resource registered in the render graph is capturable by name. Available today:
G-Buffer albedo/normal/emissive/velocity/baked-GI (deferred), scene color/depth/normals,
AO, SSGI/SSR signals + resolves, shadow maps (CSM cascades, atlas, raw depth views),
the whole post chain (bloom, TAA, tonemap, composite), cloud buffers.

**Derived attachments** cover the AOVs that live as *lanes* of existing targets or need a
transform, without adding render-graph passes or touching the shipping frame: the capture
core applies `Derive:` CPU-side to the exact texels it read back —
`linear-depth` (hardware depth → view-space metres, using the manifest camera's planes;
export as `.hdr` for real metres), `channel-r/g/b/a` (extract one lane as a grayscale
image — roughness is `GBufferNormal` channel-b, metallic is `GBufferAlbedo` channel-a).
HDR (pre-tonemap) export ships as Radiance `.hdr`.

Two PNG-encoding facts worth knowing when reading captures: a 4-channel source whose
alpha is a *data* lane (GBufferAlbedo carries metallic in A) previews as transparency in
an image viewer — the bytes are faithful, use the `Derive:` extraction for a readable
image of that lane; and PNG clamps float sources to [0,1] unless normalized — real values
live in the `.hdr` exports and the per-attachment min/max in `result.json`.

**The split lighting AOVs** (#1526) are available as debug-only **lighting taps**: direct and
indirect diffuse/specular, the remainder outside the split, the primary sun's shadow
visibility, and SSR's reflection confidence and hit distance. A tap is a
`RendererSettings.LightingTap` for a whole capture run; captures are deterministic, so a
tapped run's frames align with the untapped run's frame for frame. What each tap holds,
which surfaces carry it, and the evidence:
[benchmark-subscale-and-lighting-taps.md](benchmark-subscale-and-lighting-taps.md).
