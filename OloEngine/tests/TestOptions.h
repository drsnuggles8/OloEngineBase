#pragma once

#include "OloEngine/Core/Base.h"

#include <string>
#include <vector>

namespace OloEngine::Tests
{
    // @brief The test binary's own knobs, as command-line flags.
    //
    // These were twelve environment variables read from twenty-six scattered
    // `std::getenv` sites, each with its own parse. That was the wrong
    // mechanism twice over:
    //
    //   * **They were invisible.** A flag shows up in the command line CI
    //     logs print; an environment variable set three YAML levels up does
    //     not, so "why did this run rebase the goldens?" was archaeology.
    //   * **They disagreed about their own values.** The AMD conformance
    //     workflow carried a comment explaining that it must pass `'0'` rather
    //     than `'false'`, because of the three readers of
    //     OLOENGINE_GOLDEN_REBASE one tested only the first character — so
    //     `false` *enabled* a rebase there. A flag is present or absent; that
    //     entire class of question stops existing.
    //
    // Environment variables also leak into child processes. A test that spawns
    // the editor (McpHeadlessAttachTest) handed it the whole set by accident.
    //
    // Parsed once in `main` BEFORE `InitGoogleTest`, and read through
    // `Options()` thereafter. Unknown `--olo-*` flags are a hard error rather
    // than a shrug: a typo'd `--olo-golden-rebse` that silently did nothing
    // would reproduce the invisibility this replaces.
    // Which windowing/context path RenderPropertyFixture takes for the shared
    // GL context. Parsed once from --olo-gl-backend, so the accepted spellings
    // live in exactly one place (TestOptions.cpp) and the fixture switches on
    // an enum with no fallback branch to drift into.
    //
    //   Auto        prefer GLFW (what a developer gets locally); fall back to
    //               EGL when GLFW cannot reach a display server.
    //   Glfw / Egl  pin one path. Headless CI pins Egl so a missing display
    //               server is a deterministic choice, not a silent switch: two
    //               backends can produce subtly different pixels, and a golden
    //               baseline must know which one produced it.
    //   None        attempt no context. Every GPU-gated test then skips exactly
    //               as on a GitHub-hosted runner (#1015 stage B).
    enum class GlBackend
    {
        Auto,
        Glfw,
        Egl,
        None
    };

    // --olo-rhi=<opengl|vulkan> (#1556). One process holds one backend: the
    // Renderer3D statics do not survive a swap, so the Vulkan scene suite is
    // a second process of this binary, not a parameter inside the GL one.
    enum class TestRhi
    {
        OpenGL,
        Vulkan
    };

    struct TestOptions
    {
        // --olo-golden-rebase : overwrite golden images with this run's output.
        bool GoldenRebase = false;
        // --olo-golden-vendor=<name> : GPU vendor whose golden set to compare
        // against, when a machine's own vendor should not be inferred.
        std::string GoldenVendor;
        // --olo-perf-rebase : overwrite the perf baseline for this machine.
        bool PerfRebase = false;
        // --olo-vegetation-experiment : run the #1240 detailed-versus-proxy
        // design experiment. It is a one-off measurement, not a regression
        // guard: it needs a real ray-tracing device, takes seconds, and
        // rewrites tracked evidence under assets/tests/visual, so an ordinary
        // suite run must not leave that churn in the working tree.
        bool VegetationExperiment = false;
        // --olo-perf-strict : fail on a perf regression instead of warning.
        bool PerfStrict = false;
        // --olo-perf-machine=<name> : baseline key, overriding the hostname.
        std::string PerfMachine;
        // --olo-strict-renderer-state : fail a test that leaves the
        // process-global renderer configuration different from how it found it
        // (issue #1074). The leak is restored regardless — see
        // Rendering/PropertyTests/RendererStateCheck.h; this flag only controls
        // whether the polluting test is also FAILED. Off by default because a
        // restored leak is harmless, and reporting every one of them would bury
        // the run's real failures. Turn it on when you are hunting a leak, or
        // when a fixture you are writing needs to prove it does not have one.
        bool StrictRendererState = false;
        // --olo-bench-assert : make the micro-benchmarks assert their budgets
        // rather than only reporting.
        bool BenchAssert = false;
        // --olo-soundgraph-perf : run the SoundGraph throughput measurement.
        bool SoundGraphPerf = false;

        // Per-process resident-set ceiling in MB (--olo-rss-ceiling-mb; 0 disables).
        // See MemoryCeiling.h. The default is the CI arithmetic: the self-hosted
        // Linux runners run `ctest --parallel 2` inside a 14 GiB cgroup, so two
        // processes at 6 GiB leave 2 GiB for the runner and the page cache. The
        // largest resident set any of the 8,205 cases reached on the Windows dev box
        // was 1.7 GB (RuntimeAssetPackTest), with a median of 0.44 GB.
        u32 RssCeilingMb = 6144;
        // --olo-rss-ceiling-headroom-mb=<n> : when the first test starts, lower
        // the ceiling to this process's own resident set (its start-up peak if
        // that was higher) plus <n> MB. 0 keeps RssCeilingMb throughout. Start-up
        // differs between processes of the same binary on the same runner, so a
        // ceiling meant to sit a fixed distance above it has to be taken here.
        u32 RssCeilingHeadroomMb = 0;
        // --olo-rss-report=<path> : write each finished test's resident set at its
        // start and end and its peak (MemoryCeiling.h). For a single-process run;
        // empty writes nothing. Ignored in a death-test child, which inherits the
        // parent's flags: reopening the file would truncate the parent's rows.
        std::string RssReportPath;
        // --olo-crash-dump-dir=<dir> : arm the engine's CrashReporter for the
        // whole run, so a crash outside gtest's per-test SEH catch (a worker or
        // driver thread, a teardown) leaves a minidump and a report naming the
        // faulting module and the running test (#2102). Empty arms nothing.
        std::string CrashDumpDir;
        // This process is a gtest death-test child (--gtest_internal_run_death_test).
        bool IsDeathTestChild = false;
        // --olo-gl-backend=<egl|glfw|none|auto> : force the context-creation
        // path. `auto` is the default and is also accepted explicitly.
        // `egl` is the headless surfaceless route the GPU runners need. `none`
        // creates no context at all, so every GPU-gated test skips exactly as
        // it does on a GitHub-hosted runner -- the switch that lets a run on
        // the self-hosted GPU box mean the same thing as the hosted run of the
        // same commit (issue #1015, stage B). Validated at parse time: a typo
        // here used to fall back to auto-detection silently, and on a box with
        // a GPU that is the difference between "tested nothing" and "tested
        // 200 GL tests under a sanitizer".
        GlBackend GlBackend = GlBackend::Auto;
        // --olo-require-gpu : turn the GPU gate's skip into a FAILURE. For a
        // job whose whole purpose is the GPU-gated tests (the nightly
        // GPU-under-sanitizer baseline, #1015 stage C): without it, a broken
        // EGL path skips every such test and the run goes green having
        // verified nothing. Rejected together with `--olo-gl-backend=none`.
        bool RequireGpu = false;
        // --olo-require-vulkan : turn the VULKAN device gate's skip into a
        // FAILURE, and make a run in which no device-gated Vulkan test
        // executed exit non-zero (issue #1300). The GL twin above guards the
        // GL context; this guards the other backend, which until now could
        // skip its entire coverage and report `[  PASSED  ]`. Pass it from a
        // job or a script whose whole purpose is the Vulkan tests. Rejected
        // together with `--olo-gl-backend=none`, which pins "this run tests no
        // GPU" and which the Vulkan gate honours.
        bool RequireVulkan = false;
        // --olo-rhi=<opengl|vulkan> : the backend the process-wide renderer
        // runs on (#1556). `vulkan` selects the RHI before any test runs and
        // brings RendererAttachedTest up on a windowless VulkanContext
        // (GraphicsContext::CreateWindowless) instead of a GL 4.6 context; the
        // GL gate then refuses every GL-only test, naming this flag. Rejected
        // together with `--olo-require-gpu` (that flag demands the GL context
        // this process will not make). With `--olo-gl-backend=none` every
        // scene case skips, the Vulkan gate honouring `none` as it always has.
        TestRhi Rhi = TestRhi::OpenGL;
        // --olo-vulkan-capability-report[=<path>] : a TOOL RUN (issue #1358).
        // Print (or write to <path>) the Markdown capability report -- every
        // Vulkan device evaluated against the ADR 0010 contract by the same
        // reader the device pick uses, plus what the real gate did -- and exit
        // without running any test. Evidence for the support matrix in
        // docs/agent-rules/vulkan-support-matrix.md.
        bool VulkanCapabilityReport = false;
        std::string VulkanCapabilityReportPath;
        // --olo-require-renderer-preset=<name> checks the executable support
        // matrix independently of GPU availability. CI uses this for its
        // required-preset gate and for the forced-refusal negative control.
        std::string RequiredRendererPreset;
        // --olo-renderer-no-ray-queries injects an unavailable required
        // capability for the preset gate. It is accepted only with the preset.
        bool RendererNoRayQueries = false;
        // --olo-keep-temp : leave per-test temp directories on disk.
        bool KeepTemp = false;
        // --olo-video=<path> : an FFmpeg-decodable file for the real-decode
        // tests. Empty falls back to the probed default paths, and those tests
        // GTEST_SKIP when nothing is found.
        std::string VideoPath;
        // --olo-pathtracer-evidence : write the path-tracer reference images.
        bool PathTracerEvidence = false;
        // --olo-mcp-attach-seconds=<n> : how long the headless attach test
        // waits for the editor's MCP discovery file. 0 keeps the test default.
        i32 McpAttachSeconds = 0;
        // --olo-bake-shader-pack=<path> : bake a ShaderPack.osp to this path
        // instead of running the test suite normally — the headless CI
        // producer for issue #908 (no GL context; see ShaderPackBakeTest).
        // Empty means "not baking".
        std::string BakeShaderPackPath;
        // --olo-capture-manifest=<path> : run the benchmark capture described
        // by this manifest instead of the normal suite — the deterministic
        // scene/AOV capture entry point for issue #974 (needs a GL 4.6
        // context; see BenchmarkCaptureTest). Empty means "not capturing".
        std::string CaptureManifestPath;
        // --olo-capture-out=<dir> : override the manifest capture's result
        // directory (default: assets/benchmark/captures/<manifest Id>/).
        std::string CaptureOutDir;
        // --olo-film=<plan.json> : play and film this plan instead of the normal
        // suite (issue #2161, Rendering/Film/, docs/guides/play-and-film.md).
        // --olo-film-out=<dir> : where its rows and pictures go; required with it.
        // --olo-film-dry-run : play and check it with rendering off, without a GPU.
        std::string FilmPlan;
        std::string FilmOut;
        bool FilmDryRun = false;
        // The renderer state-machine harness (issue #1349,
        // Rendering/StateMachine/). All four are for running it OUTSIDE the
        // ordinary suite; with none of them the suite runs its fixed smoke
        // seeds and regression corpus.
        //   --olo-state-machine-replay=<path> : replay one trace file (a
        //       failure's persisted trace, or a hand-written one) against every
        //       pair, and minimise it if it fails.
        //   --olo-state-machine-seeds=<n,n,...> : generate and run these seeds
        //       instead of the fixed smoke seeds -- the unattended long run.
        //   --olo-state-machine-length=<n> : operations per generated trace
        //       (default 12).
        //   --olo-state-machine-minimize-budget=<n> : trace replays a failure's
        //       minimisation may spend (default 24; 0 turns minimisation off).
        std::string StateMachineReplay;
        std::vector<u64> StateMachineSeeds;
        // --olo-cross-path-export=<dir> : the cross-path lighting matrix
        // (issue #1347, Rendering/CrossPath/) also writes each row's OFF / ON
        // scenes and a manifest of probe pixels, GL reference values and
        // analytic values, for scripts/cross-path-matrix-live.py to replay on
        // the Vulkan arms in a live editor. Empty means "don't export".
        std::string CrossPathExportDir;
        u32 StateMachineLength = 12;
        u32 StateMachineMinimizeBudget = 24;
        // The lifecycle soak (issue #1796, Rendering/Lifecycle/). With none of
        // these the suite runs its per-PR smoke: one warm-up cycle and two
        // measured cycles per leg. scripts/lifecycle-soak.ps1 is the long run.
        //   --olo-lifecycle-soak-cycles=<n> : measured cycles after warm-up.
        //   --olo-lifecycle-soak-warmup=<n> : warm-up cycles (default 1).
        //   --olo-lifecycle-soak-report=<path> : write the run's replay data
        //       (operations, counts, frame IDs, memory, frame times) as JSON;
        //       each leg appends its backend and leg to the file name.
        //   --olo-lifecycle-soak-control-out=<path> : write scene A's settled
        //       frame (the fresh-process control) and stop after it.
        //   --olo-lifecycle-soak-control-in=<path> : compare A after the soak
        //       against a frame a fresh process wrote with -control-out.
        u32 LifecycleSoakCycles = 2;
        u32 LifecycleSoakWarmUp = 1;
        std::string LifecycleSoakReport;
        std::string LifecycleSoakControlOut;
        std::string LifecycleSoakControlIn;
    };

    // Parse and consume the `--olo-*` flags. Call before InitGoogleTest so the
    // gtest parser never sees them. Exits with a diagnostic on an unknown
    // `--olo-*` flag or a malformed value.
    void ParseTestOptions(int& argc, char** argv);

    [[nodiscard]] const TestOptions& Options();
} // namespace OloEngine::Tests
