# Testing Architecture

> The rules from this guide, without the stories: [testing-architecture.md](testing-architecture.md).

Applies to: `OloEngine/tests/**`

Authoritative reference: **[../testing.md](../testing.md)** — philosophy, value heuristic, named anti-patterns, decision tree, full per-layer reference for the renderer pyramid (L1–L11) and the Functional / cross-subsystem axis. Read it before adding a new test.

This file captures the operational rules that must be followed every time a test is added, moved, renamed, or deleted.

---

## Two axes, not one

OloEngine tests are classified along **two independent axes** that share only the GoogleTest harness and the registration contract:

1. The **renderer testing pyramid** (L1–L11 + plumbing / cullinglod / shaderpipe / integration / meta) — pins contracts of the rendering pipeline.
2. The **Functional / cross-subsystem axis** (tag `"Functional"`) — pins contracts at the seams between subsystems via real `Scene::OnUpdateRuntime` ticks.

The pyramid does *not* extend to layer 12 / 13 / etc. for non-renderer tests — they live on the separate Functional axis. See `docs/adr/0001-functional-tests-as-separate-axis.md`.

---

## 1. Pick a classification before writing code

Every new test belongs to exactly one renderer Layer **or** carries the `"Functional"` tag. If you cannot identify a classification, you are probably writing a symptom check rather than a contract check — stop and design the contract first.

### Renderer pyramid layers

| Layer | Catches | Goes in |
|---|---|---|
| L1 Property / behavioural | math / physics contracts, monotonicity, energy bounds | `OloEngine/tests/Rendering/PropertyTests/*PropertyTests.cpp` |
| L2 Shader unit | GLSL helper correctness via compute-shader readback | `OloEngine/tests/Rendering/PropertyTests/ShaderUnitTests.cpp` + `OloEditor/assets/shaders/tests/` |
| L3 Data round-trip | CPU↔GPU bit/byte identity, cache round-trips | `OloEngine/tests/Rendering/PropertyTests/DataRoundTripTests.cpp` |
| L4 GPU state validation | blend / depth / stencil / FBO / UBO leaks across passes | `OloEngine/tests/Rendering/PropertyTests/GLStateGuardTest.cpp`, `OloEngine/tests/Rendering/RenderStateTest.cpp` |
| L5 Render graph / hazards | pass ordering, read-after-write, parallel-write | `OloEngine/tests/Rendering/RenderGraphTest.cpp`, `ResourceHazardValidationTests.cpp` |
| L6 Performance regression | per-pass timing vs. pinned baseline with anti-flake | `OloEngine/tests/Rendering/PropertyTests/PerfRegressionTests.cpp` + `perf_baselines.txt` |
| L7 Smoke / sanity readback | NaN / Inf detection, empty / clean framebuffers | `OloEngine/tests/Rendering/PropertyTests/RendererValidateTest.cpp` |
| L8 Golden image | SSIM cascade over scene fixtures | `OloEngine/tests/Rendering/PropertyTests/GoldenImageTests.cpp` + `OloEditor/assets/tests/golden/` |
| L9 Cross-vendor | llvmpipe conformance in CI, plus a CPU-only audit of the committed per-vendor baselines | `.github/workflows/cross-vendor.yml` + `OloEngine/tests/Rendering/PropertyTests/GoldenBaselineAuditTest.cpp` |
| L10 Diagnostic escalation | auto-capture framebuffer + metadata on `ASSERT_` failure | `TestFailureCapture.{h,cpp}` (consumed automatically) |
| L11 Sanitizers & fuzzing | libFuzzer harnesses + ASan / UBSan in CI | `OloEngine/tests/Fuzzing/Fuzz*.cpp` + `.github/workflows/fuzz.yml` (nightly) + `.github/workflows/clusterfuzzlite-pr.yml` (PRs) |

Files outside `PropertyTests/` are also classified — see the generated `docs/test-catalogue.renderer.md` (run `generate_test_catalogue.py`) for the full inventory.

### Functional / cross-subsystem axis (tag `"Functional"`)

Anything that drives a real `Scene::OnUpdateRuntime` to pin a contract at the seam between two or more subsystems — Animation × Physics × Scripting × Networking × Audio × Asset × Nav × Save-game × Gameplay × AI. Lives under `OloEngine/tests/Functional/<Subsystem>/`. Inherits `OloEngine::Functional::FunctionalTest`. Catalogued in the generated `docs/test-catalogue.functional.md`. See `docs/adr/0001-functional-tests-as-separate-axis.md` for rationale.

---

## 2. The registration contract (NON-NEGOTIABLE)

The generator scans the **entire** `OloEngine/tests/` tree (recursively) — there is no allowlist and no exclude list. Every `.cpp` that declares at least one `TEST` / `TEST_F` / `TEST_P` / `TYPED_TEST` macro must be classified — by **either** an in-file `// OLO_TEST_LAYER: <id>` comment near the top of the `.cpp` (**preferred**: lives in the test file, so adding a test touches no shared file and two branches can't collide on it) **or** an entry in `file_layer_map` in [`OloEngine/tests/scripts/test_catalogue.json`](../../OloEngine/tests/scripts/test_catalogue.json) (a file uses one or the other, not both; the marker wins). The classification is one of three axes:

- a renderer-pyramid layer id (`L1`–`L11`, `plumbing`, `cullinglod`, `shaderpipe`, `integration`, `meta`) — rendering-scope tests;
- `"Functional"` — cross-subsystem tests driven via `Scene::OnUpdateRuntime`;
- `"unit"` — plain per-subsystem unit tests (everything else), grouped by directory in the doc.

The `test-catalogue-classified` pre-commit hook **fails the commit** otherwise. Files with no test macros (the gtest `main`, libFuzzer targets, fixtures/helpers) are not tests and need no entry — that is the definition of a non-test, not a configurable exclusion.

**Workflow when adding a test file:**

1. Write the test(s). Use `TEST`, `TEST_F`, `TEST_P`, or `TYPED_TEST` — the scanner's regex relies on these macros.
2. Classify the file. **Preferred:** add a `// OLO_TEST_LAYER: <id>` comment near the top of the `.cpp` — a renderer-pyramid layer id (`L1`–`L11`/`plumbing`/…) for rendering-scope tests, `Functional` for cross-subsystem tests, or `unit` for plain per-subsystem unit tests. Or, as a fallback, add the file to `file_layer_map` in `test_catalogue.json` with the same classification.
3. (Optional) Run `python OloEngine/tests/scripts/generate_test_catalogue.py` to (re)build the three per-axis catalogue documents (`docs/test-catalogue.{renderer,functional,unit}.md`). These are git-ignored, not committed — regenerate only if you want a fresh local copy to browse.
4. Commit just the .cpp (with its marker) — the catalogue docs are git-ignored, and no shared JSON edit is needed when you use a marker.

**Do not hand-edit** the generated catalogue documents (`docs/test-catalogue.renderer.md`, `docs/test-catalogue.functional.md`, `docs/test-catalogue.unit.md`) — they are git-ignored and overwritten on every regenerate. Classify via the in-file `// OLO_TEST_LAYER` marker or `test_catalogue.json` instead.

---

## 3. When adding a new engine feature, add tests in lockstep

Every feature PR should land with tests at the layers dictated by the feature's surface area. Use this heuristic:

- **Has a mathematical / physical contract** (energy, monotonicity, identity, commutativity) → **L1 property test** is mandatory.
- **Adds a GLSL helper function** (`Srgb*`, `ToneMap*`, geometry math) → **L2 shader unit test** via `ShaderUnit_*.glsl` compute dispatch.
- **Introduces a new CPU↔GPU data type or serialized format** → **L3 round-trip test**.
- **Binds/unbinds GL state** (blend, depth, stencil, FBO, UBO, texture) → **L4 GLStateGuard region** wrapping the pass.
- **Adds a render-graph pass, resource, or dependency edge** → **L5 hazard-validation case**.
- **Is on the hot path** (per-frame, per-pass) → **L6 perf bench** with a baseline entry in `perf_baselines.txt`. Use the anti-flake retry helper.
- **Produces visible pixels** for a scene the user can point at → **L8 golden** with SSIM threshold. Only after L1–L4 already pin the contract; never use goldens as the primary correctness check.
- **Parses external data** (file, socket, YAML, SPIR-V, image) → **L11 fuzz harness** + seed corpus under `OloEngine/tests/Fuzzing/corpus/`.
- **Crosses subsystem boundaries** (a script writes a component Physics reads next tick; a save-game round-trips a body's state; a network snapshot reconciles transforms; an asset hot-reload mid-tick) → **Functional test** under `OloEngine/tests/Functional/<Subsystem>/`, tagged `"Functional"`. Pin one seam per file.

If a feature touches multiple surfaces, write one test per surface — and write Functional tests **in addition to** renderer tests when the surface crosses subsystem boundaries. Do not collapse them into a single mega-test; the taxonomy is how failures get diagnosed.

---

## 4. Anti-patterns to reject

- **Golden-image-only coverage.** Goldens catch *symptoms*. If the only test for a feature is an L8 golden, the PR is under-tested. Every feature needs at least one contract-level test (L1–L5).
- **Hand-written expected images / numeric constants with no citation.** Every "expected" value in L1 / L2 must either be derived in the test itself or carry a comment linking to the reference (paper, spec, Wikipedia formula, GLSL source line).
- **Flaky timing assertions.** L6 baselines must use the anti-flake retry helper and record the measurement on failure. Never use raw `EXPECT_LT(elapsed_ns, constant)` — go through the baseline path.
- **Tests that require a specific GPU vendor.** Anything beyond llvmpipe belongs in CI matrix work, not the default test binary.
- **Unregistered test files** — see §2; the pre-commit hook enforces this.

---

## 5. Running tests locally

- **Full suite:** VS Code task `run-tests-debug` (builds then runs).
- **Single test:** `./build/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=SuiteName.TestName`.
- **Fuzz smoke:** build target `OloEngine-FuzzSmoke`, then run each harness with `-runs=N -max_total_time=T`.
- **Golden rebase** (only when a deliberate visual change lands): `<test binary> --olo-golden-rebase --gtest_filter=GoldenImage*`.
- **Perf rebase** (only when moving to new hardware or after an intentional optimisation): `<test binary> --olo-perf-rebase --gtest_filter=PerfRegression*`.

**Working directory: prefer `OloEditor/`.** That is what `ctest` uses — every
discovery pass in [OloEngine/tests/CMakeLists.txt](../../OloEngine/tests/CMakeLists.txt)
(the three `gtest_discover_tests` calls and `cmake/OloSuiteDiscovery.cmake`)
passes `WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/OloEditor`, because many tests call
`Shader::Create("assets/shaders/...")`.

Running from the repo root also works — the engine finds those assets anyway, and
a visual-evidence test still writes into the tracked
`OloEditor/assets/tests/visual/` rather than creating a stray directory — but it
is **~3x slower to start**, because the fallback search runs on every asset
lookup. Measured 2026-09-09, `--gtest_filter=McpProjectValidation.*`, four
interleaved pairs, Debug:

| CWD | process wall time (median of 4) |
|---|---:|
| repo root | 2.06 s |
| `OloEditor/` | 0.71 s |

That 1.35 s is per *process*, and `ctest` spawns one per heavy case and one per
light suite — which is why it sets the working directory rather than leaving it
to chance. It is also the "~2 s" process startup quoted in the next section.
`olo_tests_run` (issue #1130) runs its child from `OloEditor/` for the same reason.

### How ctest slices the binary

Measured on the self-hosted Linux runners (ASan, 2026-09-12): 8,109 cases, 111 min
of summed case time, and **7,785 cases under one second** — 83 of those minutes
was the engine's per-process start-up (0.64 s a launch), paid once per case
because every case used to be its own ctest entry. Four disjoint filters now
divide the binary between per-case and per-suite registration.

| pass | cases | one process per | why |
|---|---|---|---|
| `OLO_MESH_CACHE_TESTS` (`gtest_discover_tests`) | a handful | case | share the on-disk mesh cache; serialised with `RESOURCE_LOCK`, weighted `PROCESSORS 2` |
| `OLO_SANDBOX_REGISTRY_TESTS` (`gtest_discover_tests`) | acceptance and lifecycle | case | share the Sandbox asset registry and take the `olo_sandbox_registry` lock |
| `OLO_HEAVY_TESTS` (`gtest_discover_tests`) | ~560 | case | memory-heavy or long (visual evidence, GPU contracts, path tracer, fluids, benchmarks); `PROCESSORS 2` so `--parallel 4` never runs four of them, `COST 100` so they start first |
| everything else (`cmake/OloSuiteDiscovery.cmake`) | ~7,600 | **suite** (`Suite.*`, sharded past 40 cases into `Suite.*[i/n]`) | their whole cost was start-up |

A new heavy or long test goes into `OLO_HEAVY_TESTS` by suite pattern; a new light
test needs nothing. The CI `--exclude-regex` lists are `^Suite\.` shaped and match
both a per-case entry (`Suite.Case`) and a suite entry (`Suite.*`).

A suite whose cases each take minutes under a sanitizer goes into `SLOW_SUITES`
(`cmake/OloSuiteDiscovery.cmake`) instead of the heavy set: it is sharded past 10 cases, and each entry keeps its own 1,800 s. A case of the heavy set has only the
job's `ctest --timeout`: 600 s in the Linux sanitizer jobs, 120 s in the Windows one. `KestrelArtPipeline` is there (#2196): it imports every committed
model, so it grows with the art, and took 1,508 s in one entry.

### The discovery run must not pass stderr to MSBuild

With the Visual Studio generator, keep the three `gtest_discover_tests` calls on
`PRE_TEST`. CTest then lists the per-case tests outside MSBuild. The default
`POST_BUILD` mode forwards stderr from each listing to MSBuild, which failed the
[Windows video build](https://github.com/drsnuggles8/OloEngineBase/actions/runs/49227297562/job/151442650990)
with MSB3077 even though the command returned zero (#2046). Ninja still discovers
these cases at build time for the CI jobs that package the generated test lists.

`OloSuiteDiscovery.cmake` captures the listing run's stderr and re-prints each line as
`-- OloSuiteDiscovery: test binary stderr: <line>`. Under the Visual Studio generator the
script is a POST_BUILD step, and MSBuild fails a custom build step on any output line shaped
like a compiler diagnostic, whatever the exit code. Tracy's client prints
`ERROR: SymInitialize FAILED with code 3221225476 (0xc0000004) | ` at start-up when DbgHelp's
`SymInitialize` fails, which a hosted windows-2025 runner does intermittently. On PR #1683 the
lavapipe job (then the one MSBuild-generated test build in PR CI; Ninja since #1705) went red
twice that way. Discovery
itself had succeeded (10308 cases), and the 07:55 run on the same tree and image was green. With two colons
ahead of the original text, MSBuild's `origin: error:` pattern cannot match the line; a real
`file(line): error` diagnostic still does and still fails the step. Any other build step that
runs the test binary needs the same treatment.

### Reproducing flaky CI-only core-starvation races

A race that passes 100/100 locally but flakes on CI is usually starved into existence by CI's **few, slow cores**. To recreate that pressure on a fat dev box, use [`scripts/repro-flaky-test.ps1`](../../scripts/repro-flaky-test.ps1): it loops a gtest binary + `--gtest_filter` under a restricted **CPU-affinity mask** (default 2 cores), with stall-based hang detection (the #281 deadlock signature) and `cdb` stack/dump capture on the first crash/hang. Two non-obvious levers, **both** needed for a faithful repro:

- **Affinity alone is not enough.** `FScheduler` sizes its worker pool from `std::thread::hardware_concurrency()`, which **ignores process affinity** — a 28-core box pinned to 2 cores still spawns ~28 workers, a different concurrency regime than a 2-core runner's ~2. Set env `OLO_TASK_GRAPH_NUM_WORKERS=N` (Scheduler.cpp) to pin the pool size to CI's count (verify: peak process thread count drops, e.g. ~63 → ~11). The CI-faithful combo is `OLO_TASK_GRAPH_NUM_WORKERS=2` + affinity `0x3`.
- **Density beats cold restarts.** Process startup (~2 s) dwarfs a single physics test (~6–25 ms), so add `--gtest_repeat=N` to pile up step density per launch instead of relying on fresh processes.

See the script header for parameters. Issue #281 (flaky Jolt physics-step crash) is the worked example.

---

## 6. Parallel-safety contract (`ctest --parallel`)

CI runs the suite with `ctest --parallel` ([`.github/workflows/Windows.yml`](../../.github/workflows/Windows.yml)). The heavy set runs one case per **`OloEngine-Tests.exe` process** and the light majority one *suite* per process (see §5), so under `-j` *different suites — and different cases of a heavy fixture — run concurrently in different processes*, while the cases of a light suite run back to back in one. Two rules follow for every test you write (the first now also covers what a case leaves behind for the next case of its suite):

### 6.1 Never share a mutable OS resource between test cases

A fixed filesystem path, a fixed network port, or a named OS object that a **second** test case also touches will race across processes. The classic bug is a fixture whose `SetUp` / `TearDown` / `TearDownTestSuite` does `remove_all()` (or `InvalidateCache`) on a **fixed shared** location: one process's teardown deletes a concurrent process's files mid-test.

**Fix — never name the system temp root yourself.** Use the shared helper, [`TestTempDir.h`](../../OloEngine/tests/TestTempDir.h):

```cpp
#include "TestTempDir.h"

OloEngine::Tests::TempDir()             // this process, this gtest case — created for you
OloEngine::Tests::TempDir("staging")    // ...a second directory for the same case
OloEngine::Tests::TempFile("cfg.yaml")  // a file inside it; parent created, file not
```

It roots every scratch path in `<temp>/OloEngineTests-<pid>_<random64>` — a flat prefix, deliberately, not a shared `OloEngineTests/` parent, because a fixed-name directory in a sticky world-writable `/tmp` cannot be created inside by any account except the one that made it. The root is **claimed exclusively** at first use (so a recycled PID cannot adopt a crashed run's leftovers) and removed at process exit; the leaf under it is the gtest case, emptied on the first call within each test. That covers both axes: sibling cases in one run, *and* two concurrent runs of the binary — two worktrees on one box, or a local run alongside CI, where case-name keying alone collides. `--olo-keep-temp` keeps the tree for a post-mortem.

This is enforced, not conventional: the `test-temp-dir-isolated` pre-commit hook ([`check_temp_dir_isolation.py`](../../OloEngine/tests/scripts/check_temp_dir_isolation.py)) fails any direct `std::filesystem::temp_directory_path()` call under `OloEngine/tests`. A site that genuinely must name the system temp root opts out with `// OLO_TEMP_DIR_OK: <reason>` — currently only the three libFuzzer targets, which are separate executables with no gtest case to key by.

Fixed **ports** are a separate story, and fine here only because the offenders either never bind (GNS uninitialised → `StartListening` returns false) or are in the workflow's `--exclude-regex` (`NetworkIntegrationTest`).

Issue #789 is the postmortem — including why the "144 of 154 sites are unsafe" headline was wrong, and why the five sites that *were* genuinely racing never showed up on CI. See [shared-temp-dir-test-isolation.md](shared-temp-dir-test-isolation.md).

### 6.2 Shared resources that can't be process-keyed → serialize in CMake

Some resources are **not** test-controlled and can't be PID-keyed — chiefly the engine's repo-relative **mesh cache** (`OloEditor/assets/cache/mesh/`, content-hash keyed). Tests that load the *same* model and call `MeshCache::InvalidateCache` race on the same `.omesh` file. These are serialized **against each other** with a shared ctest `RESOURCE_LOCK` in [OloEngine/tests/CMakeLists.txt](../../OloEngine/tests/CMakeLists.txt) (`OLO_MESH_CACHE_TESTS` → `RESOURCE_LOCK "olo_mesh_cache"`), applied via a filtered second `gtest_discover_tests` call. They still overlap freely with unrelated tests. **If you add a test that loads + invalidates a shared model cache, add its `Suite.Case` name to that filter.**

### 6.3 GPU and CPU oversubscription are tolerated, not isolated

- **GL-context tests** (`RendererAttachedTest` subclasses; the `*VisualEvidence*` / `*Bake*` / GPU-contract families) **SKIP** on CI (no GL 4.6 context), so they are no-ops under `-j` there. Locally they *run* and contend for the single GPU — expect them to be slow or to hit the per-test `--timeout` at high `-j`; that is a local artifact, **not** a CI failure. Verify GPU tests at a low `-j`. **When a GL-context test fails on your branch, run the same filter against a throwaway `origin/master` worktree before debugging your change.** CI never runs these tests, so two PRs merged from parallel branches can break one without anyone seeing it: the three hand-driven `GPUReadbackStatsEvidence` cull tests failed on `master` from the observer-camera merge (2026-08-21) until #1011 (2026-09-02), because the culler had switched to `Renderer3D::GetCullViewProjectionRelative()` while the tests still uploaded their own camera UBO. Identical assertion lines and values on `master` mean a pre-existing break: fix it in its own commit and say so in the PR body.
- **Functional / physics tests** each start an `FScheduler` worker pool sized to `hardware_concurrency` ([FunctionalTest.cpp](../../OloEngine/tests/Functional/FunctionalTest.cpp)), so concurrent physics processes oversubscribe the cores. We deliberately do **not** serialize them: the workflow's `--repeat until-pass:3` nets the rare #281 Jolt race, and the suite runs stable under heavy local oversubscription (verified at `-j16` on a 28-core box ≈ 16×, well above CI's 4-core `-j4` ≈ 4×). If a future change makes physics flakier under `-j`, the lever is a ctest `RESOURCE_LOCK` / `PROCESSORS` property on those cases — not lowering `-j` globally.
- **Task / Async suites** ([TaskSystemTest.cpp](../../OloEngine/tests/Tasks/TaskSystemTest.cpp)) likewise each spin an `FScheduler` worker pool, so under `-j` you get *N* test processes × `hardware_concurrency` workers competing for the cores. They tolerate this and run on `Windows.yml`. **Lesson (don't repeat it):** this whole family was once excluded *wholesale* from the Windows test step on a vague "Timeouts + SEGFAULTs" note — a ~2-month coverage hole over the entire concurrency core. Re-classifying each suite under a **faithful runner squeeze** (4-core affinity + `OLO_TASK_GRAPH_NUM_WORKERS=4` to match the 4-vCPU runner's small worker fleet + `ctest --parallel 4`; see §5 "Reproducing flaky CI-only core-starvation races") showed **exactly one** genuinely-flaky case — everything else held up at 30× faithful + 20× a harsher 2-core squeeze. When a concurrency test flakes on CI, exclude the **specific failing case** with a tight regex and file an issue; never blanket-exclude the family — the rest is your only coverage. There are now **no** residual Task/Async exclusions. `CancellationTokenTest.MultipleTasks` (issue #359) used to be excluded for an intermittent **deadlock** under `--parallel` oversubscription; it is now fixed and re-enabled. The deadlock was *not* in the test body (the test passed — `[ OK ]` printed) but in scheduler teardown: `FWaitingQueue::StartShutdown` drained the standby-worker stack by walking `Node->Next` *in place* while triggering each node's event, and a woken `ConditionalStandby` worker — relying on its waker having mutated `m_StandbyState` (which the normal waker `TryStartNewThread` does by popping, but the in-place drain did not) — re-pushed itself onto a head it still owned, forming a `Node->Next == self` cycle that spun the drain (a tight `SetEvent` loop) forever with every worker already gone. Fix: drain via an atomic `m_StandbyState.exchange(StackMask)` (clear the head up front so re-push CASes fail) and read `Node->Next` *before* `Trigger()` (the ordering `Unpark` already uses). **Lesson for this scheduler family (UE5 `LowLevelTasks` port):** a node-stack waker that signals without changing the shared state head breaks the EventCount invariant that woken parkers re-validate against a changed state — always pop/clear atomically and capture `Next` before signaling.

### 6.4 GL error-state hygiene — leave `glGetError()` clean (issue #485)

Every GPU test in the binary shares **one** process-wide GL 4.6 context. A test that returns while `glGetError()` still has a pending flag silently corrupts a *later, unrelated* test: the victim's first GL readback drains the leaked error, misattributes it to its own call, and fails (or self-heals) for reasons unrelated to the victim. This is a real, hard-to-diagnose failure mode — the original case cost hours of bisecting (`SphereAreaLightShadowEvidenceTest` left `GL_INVALID_OPERATION` → `ProceduralSkyBakeTest` got a spurious all-black cubemap; production was fixed in 69aa9357 by draining stale errors in the readback helpers).

A **global gtest listener** ([`GLErrorStateCheck.{h,cpp}`](../../OloEngine/tests/Rendering/PropertyTests/GLErrorStateCheck.cpp), registered from `OloEngineTest.cpp::main`) now drains + asserts a clean error queue after **every** test's `OnTestEnd`. It runs for all tests regardless of fixture (most GPU tests are plain `TEST()` bodies gated on `OLO_ENSURE_GPU_OR_SKIP()`, not `TEST_F` subclasses, so a fixture `TearDown()` would miss them). It is a clean no-op when there is no live GL context (headless CI, where every GL test SKIPs), so it never fabricates a failure. On a leak it drains the queue (so the next test still starts clean) **and** fails the source test with `GL error state not clean after test: left <ENUM>`.

**The contract for any GPU test: leave `glGetError()` empty when you return.** Two failure shapes and their fixes, both already applied as worked examples:

- **Self-inflicted error** — a test that provokes a GL error must not leave it pending. Prefer removing the *cause*: `GLStateGuardTest.RestorePolicy_RestoresCoreStateOnDtor` used to bind an intentionally-**unlinked** program to give the guard a non-zero program to restore, but `glUseProgram` rejects an unlinked program with `GL_INVALID_OPERATION` *and leaves `GL_CURRENT_PROGRAM` at 0* — so the restore assertion passed vacuously AND leaked an error; it now binds a minimal **linked** program (`MakeMinimalLinkedProgram`), which both exercises the real non-zero restore path and raises no error. When an error genuinely can't be avoided, drain it before returning with `Utils::DrainGLErrors()` (`Platform/OpenGL/OpenGLUtilities.h`, a bounded drain).
- **Dangling binding left for a later test** — a test that binds a texture/buffer to a slot (`glBindTextureUnit`, `glBindBufferBase`) and then deletes the object, or a compute program via `glUseProgram`, must **unbind those slots before freeing the objects**. `GPUOcclusionCullGPUTest` bound its HZB to texture unit 0 + SSBOs to 15–19 + a UBO to 0 + the cull program, freed them, and left the slots dangling — which surfaced as a spurious `GL_INVALID_OPERATION` during the *next* full-scene render (`OccludedInstanceFieldScene`, `SceneRenders3D`, the EASU/AutoExposure/Nebula visual tests — all of which pass in isolation). The fix is `glBindTextureUnit(0, 0)` / `glBindBufferBase(..., 0)` / `glUseProgram(0)` before the `glDelete*` calls, not a downstream drain in the victim.

When you write a raw-GL test, the discipline is: **unbind what you bound and drain what you provoked, at the end of the test.** The listener will pin any slip to its source with a `[ FAILED ]` naming the leaked GL enum — fix the named test, don't drain in its victim.

### 6.5 Lazy-loaded GPU resources: a headless first-touch must not cache a non-renderable state (issue #520)

A process-global **lazy singleton that owns a GPU resource** is a second class of cross-test state leak — one that §6.4's GL-error listener and `GLStateGuard` cannot see, because the corruption is at the *asset* layer, not the GL-binding layer. The trap: a headless test (no GL context) *first touches* the singleton before any GPU test brings the context up. If the loader correctly skips GPU-resource creation when no context is bound (it must — `glCreate*` through a null glad pointer segfaults) **but caches the result as fully loaded**, every later GPU test reuses a permanently non-renderable resource. It passes in isolation (there the singleton is first loaded *with* a context) and fails only in a full-suite ordering — deterministically, which reads like a state leak rather than timing flake.

The worked case: `Font::GetDefault()` caches a `static Ref<Font>`; `SlugFontProcessor::Process` skips curve/band texture creation when `glad_glCreateTextures == nullptr`. `FontMeasureLineTest` (a plain metrics-only `TEST`) called `GetDefault()` first in the full-suite order, caching a **textureless** font; `RebindMenuScene.RendersRebindPanelAndProducesPng` then rendered its labels through that cached font (UI text falls back to `Font::GetDefault()`) and every glyph silently dropped — `maxLum 0.269`, the button-fill grey, no near-white text.

The fix is **not** a test-ordering workaround: make the resource *upgradeable*. Retain the CPU-side data when the GPU upload is deferred and upload it lazily the first time the resource is used with a context bound (`SlugFontProcessor::EnsureGpuTextures`, called from `Font::GetCurveTexture()`/`GetBandTexture()`), freeing the CPU copy afterward. **Guard rule for any new lazy GPU-resource loader: if you skip GPU creation because no context is bound, do not cache the result as final — either retain enough to finish the upload later, or don't cache until the upload succeeds.** Deterministic guard: `SlugDeferredUploadTest.EnsureGpuTexturesUploadsRetainedData` drives the upgrade path directly; the `RebindMenuScene` visual test remains the full-suite integration guard.

### 6.6 Deferred deletion of a still-*current* GL program is a landmine, not a leak (issue #625)

A third class of cross-test state corruption §6.4's listener does **not** catch at its true source: deleting a GL program while it is still the bound (`GL_CURRENT_PROGRAM`) object. Per spec, `glDeleteProgram` on a program that is currently in use only **flags** it for deletion — GL keeps the id valid and current until *something else* calls `glUseProgram` to switch away from it. If nothing does before the next test's render tick, the flagged-for-deletion program is still what `glGetIntegerv(GL_CURRENT_PROGRAM)` reports. The engine's shader teardown (`OpenGLShader`/`OpenGLComputeShader` destructors, and the hot-reload retire path) additionally routes `glDeleteProgram` through `FrameResourceManager::SubmitForDeletion` — a deferred queue drained a few frames later at `BeginFrame()` — so the flagged-for-deletion state can persist across several intervening tests, including headless ones that never touch GL at all.

The landmine springs when the deletion *finally* completes: `Utils::GLClearProgramGuard` (§ above, `docs/agent-rules/gl-clear-program-revalidation.md`) saves `GL_CURRENT_PROGRAM` around every clear and unbinds for the duration — and that unbind, if it's the first thing to touch the binding since the flagged program was left current, is what completes the deferred GL-side deletion. The guard's destructor then tries to *restore* the saved id, which is now genuinely gone → `GL_INVALID_VALUE ("Program handle does not refer to an object generated by OpenGL")`, raised inside `ShadowRenderPass::Execute`'s depth clear on whichever GPU test happens to render next. That test fails the §6.4 listener/`RendererAttachedTest` post-tick check — looking exactly like a leaked-error-queue flake, but no earlier test ever left a *pending GL error*; the corruption is a dangling **id**, several frames removed from whoever last used it. `UnderwaterCausticsVisualTest.CausticsBrightenAndTextureTheSeabed` failing only inside the `*AssetPack*:*Serializ*:*Texture*:*AssetSerial*` sweep (never standalone) was this exact chain — the true source was some earlier test's transient shader outliving its last bind with nothing rebinding before teardown, not a leaked line-width call or any single named "leaker" test.

Two-part fix, both defense-in-depth: (1) **`Utils::UnbindProgramIfCurrent(programId)`** (`Platform/OpenGL/OpenGLUtilities.h`) — call immediately before any `glDeleteProgram` that might still be current, including inside a `FrameResourceManager`-deferred lambda; it checks `GL_CURRENT_PROGRAM` and unbinds first so the deletion is immediate and deterministic instead of a dangling flagged-for-deletion id. Applied at all four program-deletion sites that can run while bound: `OpenGLShader`/`OpenGLComputeShader` destructors and their hot-reload retire paths. (2) **`GLClearProgramGuard`'s destructor now checks `glIsProgram()`** before restoring — defense in depth against *any* similarly-shaped bug reaching it, not just this one; skipping a restore of an invalid id just leaves `0` bound, which is safe since the next real draw binds its own program explicitly.

**Guard rule: never delete a GL object without first checking whether it is the currently-bound one on that binding point** — this applies to programs (`GL_CURRENT_PROGRAM`) here, but the same landmine shape exists for any object type with GL's use-then-defer deletion semantics (buffers bound to an indexed target, VAOs, textures bound to a unit) if something elsewhere ever tries to *restore* a saved binding rather than just re-set it unconditionally.

### 6.7 Headless `.comp` coverage in `ShaderHarness`: compute stages need a different shaderc target env (issue #627)

`ShaderHarness::EnumerateProductionShaders` walks both `.glsl` and `.comp` files. `.comp` files have no `#type` header — they're a single implicit compute stage, detected by `SplitStages` via a `local_size_x` substring match (added alongside `.comp` enumeration; every call site that used to hand-roll this "no `#type` found, but it declares a local_size" fallback now shares one implementation).

The harder problem: vertex/fragment/etc. stages compile under `shaderc_target_env_vulkan` because that's the real runtime path (`OpenGLShader::CompileOrGetVulkanBinaries`). Compute shaders do **not** go through that path — `OpenGLComputeShader` compiles GLSL natively via `glCompileShader`, no shaderc/SPIR-V step at runtime — and the engine's `.comp` files rely on two things the Vulkan SPIR-V target rejects outright:

- **Plain `uniform` declarations outside a block** (`uniform float u_Foo;`), legal core GLSL that the driver resolves per-program at link time. Vulkan target: `'non-opaque uniforms outside a block' : not allowed when using GLSL for Vulkan`.
- **No explicit `layout(location=L)`** on those loose uniforms — again resolved at link time via `glGetUniformLocation`, never authored by hand in this codebase's `.comp` files.

`shaderc_target_env_opengl` (SPIR-V under OpenGL/ARB_gl_spirv semantics) accepts the first but still demands the second explicitly; `options.SetAutoMapLocations(true)` closes that gap by having shaderc assign locations itself. So `ShaderHarness::CompileStageToSpv` branches on `kind == shaderc_glsl_compute_shader`: OpenGL target + auto-mapped locations for compute, Vulkan 1.2 (unchanged) for everything else. This is the *closest headless approximation* of the real compile path, not a byte-for-byte guarantee — but it's exact enough to catch real GLSL syntax errors and, critically, still produces SPIR-V for spirv-cross reflection (UBO sizes/offsets/member layout, binding indices), which is where the actual value is: a compute-side UBO redeclaration drifting from its C++ struct (the `FroxelFogScatter.comp`/`FroxelFogIntegrate.comp` acid test from #627 — `ShadowData`/`ForwardPlusParams`/`FroxelFogData` at bindings 6/25/46) is now caught by `ShaderUBOSizeConsistencyTest` exactly like a `.glsl` shader would be.

**Compute-dispatch texture/sampler bindings are inherently pass-local — don't require cross-shader type agreement.** Unlike a graphics material's texture set (which can persist bound across many draws), a compute dispatch explicitly (re)binds every texture it reads immediately before `glDispatchCompute`, matching the `TEX_USER_0/1/2` "engine rebinds between passes" rationale already documented in `ShaderBindingLayout.h`. `ShaderCrossConsistencyTest::SamplerBindingsHaveConsistentType` therefore skips every compute-stage sampler entirely (not just `TEX_USER_*`) — two different `.comp` files, or a `.comp` and a `.glsl`, legitimately declare the same low binding slot (0–9) with completely different sampler types (`sampler2D` vs `sampler3D`) with zero risk, since they're never simultaneously bound. `ShaderReflectionBindingTest`'s *name*-pattern check for those same low slots (`TEX_DIFFUSE`/`TEX_NORMAL`/etc. in `ShaderBindingLayout.h`) still applies to compute shaders — it's additive `||` name matching in the same style as every other documented pass-local reuse in that function, so a compute shader's texture name still needs a registered pattern (or exact-name entry) on whichever slot it reuses; only the *cross-shader type consistency* requirement is compute-exempt.

### 6.8 A test ends on the backend its process runs (issue #1693)

**Rule:** a test leaves `RendererAPI::GetAPI()` and the RenderCommand facade as its process started
them. The binary runs as two processes, so "as it started" is OpenGL in the default one and Vulkan
under `--olo-rhi=vulkan`. It is never a constant. `ScopedRendererApi` and `ScopedVulkanApiSelection`
(`Rendering/ScopedRendererApi.h`) move the selector and give back what they found;
`ScopedVulkanRenderCommandSelection` (`VulkanTestSupport.h`) does the same for the facade, and does
nothing (and fails the test) in the Vulkan process, where the facade belongs to the windowless context.

**The guard.** `RendererBackendCheck` (`Rendering/PropertyTests/`) records the process's backend in
`main`, after `TestRenderBackend::SelectFromOptions`, and checks it after every test and suite. It
fails the test that left the selector, the facade's type or (Vulkan process) the facade's identity
changed, whether the test passed or skipped, and restores what it can, so one leak fails one test.
It is not behind a strict flag, unlike `RendererStateCheck`: this leak switches off a process's
worth of tests rather than shifting one measurement. `TestRenderBackend::EnsureWindowlessContext`
never caches a refusal it reached with the selector off Vulkan.

**Who skips in the Vulkan process.** Its windowless `VulkanContext` owns the device, the facade and
volk's process-global entry points from the first scene test to the end of the run. A suite that
builds its own `VulkanDevice` goes through `OLO_VULKAN_DEVICE_OR_SKIP()`, which refuses there. One
that only creates a bare probe instance (`VulkanBringUp`, `ShaderCompileBudget`) uses
`OLO_SKIP_IN_THE_VULKAN_PROCESS()`. Both say why in the skip reason. Without the skip, whether
`volkFinalize` or `volkLoadInstance` pulled the entry points out from under the live device would
depend on test order.

**The failure that taught it.** Nine device-test scopes restored the constant `OpenGL`. In the GL
process that was the value they found; in the Vulkan process the first one to run left the selector
on OpenGL, `GraphicsContext::CreateWindowless` returned null, the cached refusal skipped every later
scene test, and an unfiltered `OloEngine-Tests --olo-rhi=vulkan` printed ~9,980 passed in six
minutes with no scene rendered. CI only ever ran the filtered launch, which selected none of the
leaking suites. The filter (`vulkan_scene_filter.txt`) is now only CI's lavapipe selection; an
unfiltered Vulkan run is supported and runs every ported suite.

### 6.9 The last scene's camera stays in the renderer (issue #1699)

`VulkanDrawPath.GBufferGpuSelectsTexturesInSingleIndirectDraw` passed alone and in the full sweep,
and failed after `DriftWeatherVisualEvidenceTest` or `CloudSelfShadowVisualEvidenceTest` in one
process: its merged indirect draw drew nothing. The test binds an identity camera block and puts
two quads at the world origin. `GPUFrustumCuller::Cull` does not read that block. It culls against
`Renderer3D::GetCullViewProjectionRelative()` and shifts instances by
`Renderer3D::GetRenderOrigin()`, and with no scene frame round the test those were the previous
scene's. Most scenes look at the world origin, so the quads survived. A sky scene looks away from
it.

It was the third failure of this kind. A Vulkan pass-suite tenant inherited a render origin of
(-1024, 0, 0) and its strands left the screen (#1484), and animated-surface LOD picked the same
level at 3 m and 400 m after a sweep (#1348). Each was repaired in the consumer's set-up
(`VulkanPassSuite::SetUp`, `FunctionalTest::SetUp`), which leaves the next consumer to find it
again. The fixture that leaves the camera now takes it away: `RendererAttachedTest::TearDown` calls
`Renderer3D::ResetFrameCamera()`.

A test that drives a pass, a culler or a baker without a scene still calls it itself: the scene
before it may not have been a renderer-attached one.

---

## 7. Relevant files

| Purpose | Path |
|---|---|
| Testing doc (philosophy + renderer pyramid L1–L11 + Functional axis) | `docs/testing.md` |
| Classification config (renderer + Functional) | `OloEngine/tests/scripts/test_catalogue.json` |
| Auto-catalogue generator | `OloEngine/tests/scripts/generate_test_catalogue.py` |
| Functional test harness | `OloEngine/tests/Functional/FunctionalTest.{h,cpp}` |
| GL error-state guard (§6.4) | `OloEngine/tests/Rendering/PropertyTests/GLErrorStateCheck.{h,cpp}` |
| Flaky-race repro harness (CPU-affinity + worker-count squeeze) | `scripts/repro-flaky-test.ps1` |
| Perf baselines | `OloEngine/tests/Rendering/PropertyTests/perf_baselines.txt` |
| Perf history + trend tool | `OloEngine/tests/Rendering/PropertyTests/perf_history/`, `OloEngine/tests/scripts/perf_trend.py` |
| Fuzz corpus | `OloEngine/tests/Fuzzing/corpus/` |
| ADRs | `docs/adr/0001-functional-tests-as-separate-axis.md`, `docs/adr/0002-headless-tick-default-for-functional-tests.md`, `docs/adr/0003-functional-tests-mount-editor-asset-root.md` |
| CI workflows | `.github/workflows/{cross-vendor,fuzz}.yml` |

If you are editing any of these, the pre-commit hook will revalidate.

## 8. Screenshot and scene-load tests run in the normal suite (issue #258)

**Rule:** a new screenshot test calls `EnableRendering(w, h)` on the `RendererAttachedTest` fixture
and renders through `RunFrames` (runtime primary camera) or `RunEditorFrames` (an explicitly posed
`EditorCamera`, for multi-angle shots). It skips cleanly when no GL 4.6 context exists. Never use
`DISABLED_`.

`SetRenderingEnabled(false)` is the fixture's opt-out default, not a hard limit. Both helpers wrap
the full-pipeline tick in a `GLStateGuard(Restore)`, so a render no longer poisons later GPU tests,
and a process-wide `Renderer::Shutdown()` after `RUN_ALL_TESTS()` removed the old teardown crash.
`SceneRenderEvidenceTest` (lit cube) and `WaterVisualEvidenceTest` (six angles, golden PNG plus
driver-independent contracts) gate every GPU-equipped run and skip on headless CI.

`AssetSceneLoadTest` loads every sandbox scene through `SceneSerializer::Deserialize` with the
editor asset manager mounted, the full File → Open Scene path. It needs the same live context,
because the deserializer eagerly builds GPU resources (`MeshSource::Build`, `Texture2D::Create`,
`Font::Create`, shader-graph compiles). Its earlier `DISABLED_` diagnosis blamed a deserializer
refactor; that was wrong. The one real bug it found: `ScriptEngine::GetEntityClass` dereferenced a
null `s_Data` when the C# engine was not initialised, so a scene with a `ScriptComponent` crashed
deserialise. It is now null-guarded and such scenes load with scripting off.

## 9. Scene-level Vulkan runs in a second process; a single-pass contract stays a `VulkanPassSuite` tenant (issues #1107, #1556)

**Rule:** a renderer contract that must hold on **both** backends is written once on
`RendererAttachedTest` and runs in two processes of the same binary: the default (OpenGL) one and
`OloEngine-Tests --olo-rhi=vulkan`. A contract about **one pass** -- its shader, its bindings, the
projection seam -- is still a `VulkanPassSuite` tenant, because a tenant reaches a single pass in
seconds and needs no scene. Never parameterise one fixture over both backends inside one process.

Why two processes and not a parameterised fixture:

- **A process holds one backend.** `Renderer::Init`'s `Renderer3D::s_Data` is a static full of one
  backend's handles, and `VulkanPassSuite::SetUp` gets its device by *displacing* the GL facade
  (`RenderCommand::ShutdownGpuResources()`, `RendererAPI::SetAPI(Vulkan)`,
  `RenderCommand::RecreateForSelectedBackend()`) for one test. A per-case swap of the whole renderer
  is the expensive, fragile part, so the swap happens once, in `main`, before any test
  (`TestRenderBackend::SelectFromOptions`).
- **Full-frame work needs a frame bracket.** On Vulkan every facade draw lands in the command buffer
  `VulkanContext::SwapBuffers` opens; outside it a draw is dropped. The `--olo-rhi=vulkan` process
  makes a **windowless** `VulkanContext` (`GraphicsContext::CreateWindowless`: the same bracket,
  against a context-owned offscreen target, no GLFW window or swapchain), and the fixture runs each
  `RunFrames` / `RunEditorFrames` tick as one frame of it. GPU work a test issues outside a tick goes
  through `RunInFrame`, in `BuildScene` as well: the fixture fails a test for which the backend
  dropped a call ([vulkan-test-process-drops-work-outside-a-frame.md](vulkan-test-process-drops-work-outside-a-frame.md)).
- **The tick's hygiene is the Vulkan one there.** A frame that raises a validation error (Debug) or
  hits a `VulkanRendererAPI` unimplemented stub fails the test, as a GL error does in the GL process.
- **Readback is backend-neutral.** `ReadbackComposite` and the handle overloads of `ReadbackRgba8`,
  `ReadbackRgbaFloat`, `ReadbackR32Int` and `ReadbackDepth32F` read through
  `RenderCommand::ReadTextureImage` and return GL row order on both backends. A test that reads a GL
  name, or calls GL, is GL-only. A suite runs in the Vulkan process only once it overrides
  `RunsInVulkanProcess()`; every other suite skips there with the reason, so an unported GL call
  never runs without a context.
- **Evidence names carry the backend.** `TestRenderBackend::EvidenceName("Feature")` gives
  `Feature_GL_` or `Feature_Vulkan_`, so the two processes never write each other's cells.

The suites ported today: the smoke cases, `CrossPathLightingMatrix`, and the groom scene-shadow,
shadow atlas, VSM, PCSS, shadow-family and dog showcase evidence. The lavapipe nightly runs the
ones `OloEngine/tests/vulkan_scene_filter.txt` names; shadow-family and most of the dog showcase
are left to hardware for their software-rasteriser runtime (the dog's three cases that render no
frames run there, so the fixture's Vulkan bring-up is covered; one case that renders took 565 s
on lavapipe locally, #1659). A suite joins by porting its readback and names, passing on the
windowless context, and being added to that filter, whose gate then requires every case to execute.
What stays live-only: anything the windowless target cannot show -- the swapchain present, the ImGui
overlay, window-size and vsync behaviour -- and the one cell per task that compares a windowless
frame with a live `--rhi vulkan` editor capture of the same scene.

The first run of the existing shadow evidence on the windowless context found Vulkan defects no
pass-level tenant could see: a depth-array layer larger than its framebuffer rendered and cleared
only the framebuffer-sized corner (every shadow-atlas tile after the first was empty). It also found
what looked like a timing-dependent defect in the forked, groom-split shadow region: fur shaded
random colours or saturated white on a loaded GPU and on lavapipe, and the strip cases' shadows
vanished (#1652). The failures the A/B reproduced were not the region. The fixture baked its black
sky in `BuildScene`, outside a frame; the Vulkan backend dropped the bake (`Draw`, `Clear` and
`CopyImageSubDataRegion` "outside recording bracket" in the log), and the fur read irradiance and
prefilter cubes nothing had written, whose contents depended on the allocation layout. At the commit
#1652 was measured on (`60a677e62`), lavapipe failed the two strip cases with 0 px darkened in three
runs with the bake outside a frame, and moving only the bake into `RunInFrame` passed them with
every lever on (the thin strip darkened 1,049 px, the issue's passing number). The levers did not
repeat the issue's pattern in that A/B (parallel recording off still failed; the coat-exit lever,
which allocates no opaque copy, passed), so they are not evidence either way.
On the RTX 4090 under load (two OpenGL and one Vulkan process beside it) the same binary failed the
thin occluder (292 px) and the VSM-against-cascades strip (296 px), the two cases the issue's
loaded-GPU repro named, and with the bake in a frame passed all 19 cases twice under the same load
(1,046 px). The issue's other two lavapipe failures (`ACoatCastsTheShare...`,
`TheBodyShadowsItsOwnFur...`) did not recur in any run, so their cause is not established: the bake
is the likeliest, not a proven one. `022108a88` moved it
and made a dropped call a test failure. A Vulkan result that changes with a recording or memory
lever is first a question of what the frame read that nothing wrote.

A third was order-dependent: after a process had rendered Forward, Forward+ and Deferred, the
next Forward scene lost its cast shadow (#1666). The black-sky bake had been skipped, and stale
irradiance hid the shadow while the sun term was unchanged. The bake now runs inside the Vulkan
frame (`022108a88`), and the groom suite runs in the shared process, where its Forward case
measures direct and indirect floor light after the three-path sequence. When a case fails only
after other cases in one process, measure the leaked state in that case; do not move the suite to
processes of its own, which hides the state instead of testing it.

**Anchor both halves to an analytic reference, not to each other.** "Vulkan matches GL" cannot be
asserted inside one process, and passing numbers between two runs is a golden file with none of a
golden file's tooling. Instead compute the expected answer on the CPU from **GL-convention**
matrices — the engine authors every projection that way — and have each backend's tenant match it.
That pins the absolute answer, so the pair cannot go green by being wrong in the same direction.

**Cross the production seam, and fill seam-derived shader inputs from the production helpers.**
Both #1106 bugs were reachable only because the geometry went through
`RHI::AdjustProjectionForBackend` the way production does. A tenant that authors NDC directly, or
that hard-codes the values `RHI::NdcToWindowDepthScaleBias()` / `RHI::WindowSpaceFrontFaceSign()`
return, is green on exactly the frames that shipped broken. When the comparison itself needs a
backend fact (row order), take it from a *different consumer* of the seam than
the one under test — here `RHI::RenderTargetRowsAreBottomUp()`.

**And pin the seam's answers absolutely, because those consumers are not
independent.** Every member of `RHIProjectionSeam` — the projection adjust, the
depth mapping, the front-face sign, the row order — is a ternary on one private
`BackendFlips()`. Reading the reference through one of them catches a wrong
answer *inside a consumer*, which is what #1106 was, but a regression in
`BackendFlips()` itself flips all of them together and slides the comparison
along with it. So assert the expected per-backend values outright
(`WindowSpaceFrontFaceSign() == -1` on Vulkan, and so on) alongside the pixel
comparison. That is the one thing a seam-read reference cannot self-check.

Worked example: `VulkanPassSuite.VirtualGeometrySoftwareRasterMatchesTheGLReference` in
`OloEngine/tests/Rendering/VulkanPassSuiteTest.cpp`.

**Classification.** The coverage half is a CI-shaped gate (it skips cleanly with no device, so it
costs nothing on a runner without one) and carries the file's `plumbing` layer. The perf half stays
a workstation instrument — see `oloengine-perf-tests-are-dev-workstation-only`.

## 10. Every rendering feature adds pass-level Vulkan coverage, and a run says whether it got any (issue #1300)

**Rule, two halves:**

1. **A rendering feature that touches a pass, a shader or the projection seam adds a
   `VulkanPassSuite` tenant for it**, in the same PR, the way it already adds an L1 contract test.
   Its scene-level `RendererAttachedTest` evidence also runs in the `--olo-rhi=vulkan` process
   (§9) when it ports cleanly: backend-neutral readback, backend-named evidence, and the suite in
   `OloEngine/tests/vulkan_scene_filter.txt`.
2. **Start every device-gated Vulkan test with `OLO_VULKAN_DEVICE_OR_SKIP()`**
   (`OloEngine/tests/Rendering/VulkanTestSupport.h`). Never an inline probe ladder, never a bare
   `ProbeVulkanDeviceTestGate()` + `GTEST_SKIP`. The macro is what makes a skipped run report
   itself.

### The decision, and what was weighed

#1300 offered three shapes: backend-selectable scene fixtures, a pass-level convention, or a mix.
**The answer is the mix, and the line falls where §9 already put it** — this section is the missing
other half of that decision, not a new one.

- **Scene-level, backend-selectable (#1300 option 1) was refused then, and #1556 reversed it in a
  different shape** (the maintainer's decision, 2026-10-25). Parameterising the fixture inside one
  process stays refused: 118 test files inherit `RendererAttachedTest`, and a per-case backend swap
  would `SKIP` nearly all of them. What #1556 added is a second process, `--olo-rhi=vulkan`, with a
  windowless frame context, so `Scene::OnUpdateRuntime` runs on Vulkan with nothing displaced (§9).
- **Pass-level (option 2) is where the bugs actually are.** Both #1106 bugs, #994's `.length()` and
  #1246's missing `abs()` are single-pass, single-shader faults reachable by driving one pass with
  production inputs. `VulkanPassSuite::RunSinglePassChain` makes the post-process shape roughly
  thirty lines; a geometry pass costs more because it has to hand-build its own bindings, and that
  is the real price of Vulkan coverage today.
- **So the split is: pass-level is the expectation, and scene-level composition is an artefact in
  both processes where the suite has been ported.** A feature whose suite is not yet in the Vulkan
  process still captures a live Vulkan frame in the PR body, and says why the suite is not ported.

### What "cheap" means, concretely

A new tenant owes three things, all of them from §9 and none of them optional:

- Cross the production seam. Feed the camera UBO through `RHI::AdjustProjectionForBackend`, pull
  vertices the way ADR 0011 §5 says the backend does, and let the pass's own `Execute` run. A tenant
  that authors NDC by hand is green on exactly the frames that shipped broken.
- Anchor to an **analytic** reference, not to a GL run. "Vulkan matches GL" cannot be asserted in
  one process.
- Assert the seam's per-backend answers outright alongside the pixels — `u_Projection[1][1] < 0` on
  Vulkan, `RHI::WindowSpaceFrontFaceSign() == -1`, and so on. A regression inside `BackendFlips()`
  moves the reference and the result together; this is the one thing a seam-read reference cannot
  self-check.

Worked example for a geometry pass:
`VulkanPassSuite.GroomStrandCoatCoversPixelsUnderTheVulkanClipConvention`. It fails, in seconds, on
#1246's exact defect — the missing `abs()` on `projection[1][1]` in `GroomStrandCommon.glsl`, which
is a no-op on OpenGL and discards every fragment on Vulkan with zero errors and zero validation
warnings.

### A skipped run must not read as a tested one

`VulkanPassSuite` skips cleanly with no device, no loader, or a driver below the ADR 0010 contract.
That is correct, and it is why the binary is green on a hosted runner — but gtest reports the skip
identically whether the backend was exercised and found correct or never touched. The skips scroll
past hundreds of lines above a `[  PASSED  ]` nobody reads them against.
`VulkanPassSuite.FoliageInstancePullDrawsThreeTintedCards` asserted a brightness that stopped being
correct when #1234 landed and went unnoticed for months for exactly this reason.

So `OLO_VULKAN_DEVICE_OR_SKIP()` reports into
[`VulkanCoverageReport`](../../OloEngine/tests/Rendering/VulkanCoverageReport.h), which prints one of
three verdicts **after gtest's own summary**, as the last thing on screen:

| verdict | means |
|---|---|
| `EXERCISED - n/n device-gated tests ran` + the device name | the run tested Vulkan, on named hardware |
| `NOT EXERCISED - none of the n device-gated tests ran` + the gate's reason | the run's green is green for OpenGL only |
| `PARTIAL - m of n ran` + the first skip past the gate | a device is present; those tests skipped for a reason of their own |

Nothing prints when no device-gated test was selected, so an ordinary `--gtest_filter` run stays
quiet.

`--olo-require-vulkan` turns the "not exercised" case into a failure and a non-zero exit — the twin
of `--olo-require-gpu`, for a script or job whose whole purpose is the Vulkan coverage. It is
rejected together with `--olo-gl-backend=none`, which the Vulkan gate honours.

```powershell
build\OloEngine\tests\Debug\OloEngine-Tests.exe --gtest_filter=VulkanPassSuite.* --olo-require-vulkan
```

**No PR job runs the DEVICE-BACKED half of this on HARDWARE, and that is a fact about the hardware,
not an omission.** (The device-free `VulkanCoverageReportTest` does run there, like any other test.)
The AMD self-hosted runner cannot run Vulkan at all (RADV has no descriptor heap) and the hosted
runners have no GPU, so an ordinary PR run says `NOT EXERCISED` — and the banner is what keeps that
honest.

**A nightly job does run it, on a software driver.**
`.github/workflows/vulkan-software.yml` hosts the Vulkan suites on Mesa's lavapipe (issue #1301),
passing `--olo-require-vulkan` so a run that cannot reach a device fails instead of reporting green.
What lavapipe can and cannot do for this engine — including the Mesa 26.2.0 floor, which is set by
the ADR 0010 extension contract rather than by the API version — is
[vulkan-software-driver-ci.md](vulkan-software-driver-ci.md). Hardware Vulkan remains a
developer-box capability. The same job runs the three L7 ray-query suites and fails when any of
their cases did not execute (#1294): [lavapipe-ray-query-suites.md](lavapipe-ray-query-suites.md).

It is **not the ordinary PR gate**: nightly plus `workflow_dispatch` means "caught within a day",
not "blocks review", and a renderer PR pays nothing for it. It does also run on a `pull_request`
that touches one of two paths — the workflow file itself, or `VulkanCapabilities.*` — because those
are the two changes that can silently turn a green nightly into a job verifying nothing, and that
anti-rot arm is the one place a PR run CAN report `EXERCISED`. Same trade `vulkan-off.yml` and
`steam-stub.yml` make for their filters.

**Reusable.** `VulkanCoverage::FormatBanner` is a pure function over a `Tally`, tested device-free
in `VulkanCoverageReportTest.cpp`. It counts whole runs. The per-case view the L7 ray-query
suites need (#1294) comes from the gtest XML, through `scripts/vulkan_ray_query_coverage.py`, the
one reporter both `Windows.yml` and `vulkan-software.yml` call.
