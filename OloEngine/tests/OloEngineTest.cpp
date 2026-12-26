#include "OloEnginePCH.h"
#include <gtest/gtest.h>
#include "OloEngine/Core/Log.h"
#include "OloEngine/Core/Interactivity.h"
#include "OloEngine/Core/DebugLevers.h"
#include "OloEngine/Core/DiscreteGpuPreference.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Renderer/Renderer.h"
#include "OloEngine/Renderer/Support/RendererSupport.h"
#include "Rendering/PropertyTests/GLErrorStateCheck.h"
#include "Rendering/PropertyTests/PipelineDeclarationCheck.h"
#include "Rendering/PropertyTests/RendererBackendCheck.h"
#include "Rendering/PropertyTests/RendererStateCheck.h"
#include "Rendering/CommandLifecycleCheck.h"
#include "Rendering/PropertyTests/TestFailureCapture.h"
#include "Rendering/PropertyTests/TestRenderBackend.h"
#include "Rendering/VulkanCoverageReport.h"
#if OLO_WITH_VULKAN
#include "Platform/Vulkan/VulkanCapabilityReportText.h"
#endif
#include "Rendering/StateMachine/StateMachineCoverage.h"
#include "MemoryCeiling.h"
#include "ProjectIsolation.h"
#include "Rendering/PropertyTests/ScopedWarningCapture.h"
#include "TestCrashDumps.h"
#include "TestOptions.h"
#include "TestTempDir.h"
#include "TestXmlOutputPath.h"

#include <cstdlib>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
    // The test process loads no implicit Vulkan layer: no capture or overlay
    // tool installed on the machine hooks the devices the suites create. Every
    // bare-device fixture brings a device up and down, and the OBS capture
    // layer (VK_LAYER_OBS_HOOK, implicit, no enable switch) was loaded into
    // each one; #2122's crash (a worker thread calling a null pointer right
    // after a device was created) and the order-dependent crashes of #2102
    // happened with it loaded. Before any Vulkan loader call; a value the
    // runner set on purpose is kept. Windows only, where OBS, Steam, Epic and
    // Nsight register theirs; the editor, the runtime and OBS are untouched.
    void KeepImplicitVulkanLayersOut()
    {
#ifdef _WIN32
        if (std::getenv("VK_LOADER_LAYERS_DISABLE") == nullptr)
        {
            (void)::_putenv_s("VK_LOADER_LAYERS_DISABLE", "~implicit~");
            // OBS's own switch too, for a loader older than VK_LOADER_LAYERS_DISABLE.
            // Only applied with the default policy so a runner overriding
            // VK_LOADER_LAYERS_DISABLE to inspect implicit layers gets OBS too.
            if (std::getenv("DISABLE_VULKAN_OBS_CAPTURE") == nullptr)
                (void)::_putenv_s("DISABLE_VULKAN_OBS_CAPTURE", "1");
        }
#endif
    }

    [[nodiscard]] int CurrentProcessId()
    {
#ifdef _WIN32
        return ::_getpid();
#else
        return static_cast<int>(::getpid());
#endif
    }

    // The gtest filter as it will be AFTER InitGoogleTest, read early because the
    // output filename has to be fixed before that call. A `--gtest_filter=` on the
    // command line wins over the GTEST_FILTER environment variable that gtest has
    // already folded into the flag, which is gtest's own precedence.
    [[nodiscard]] std::string EffectiveFilter(int argc, char** argv)
    {
        constexpr std::string_view kPrefix = "--gtest_filter=";
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            if (arg.starts_with(kPrefix))
                return std::string(arg.substr(kPrefix.size()));
        }
        return GTEST_FLAG_GET(filter);
    }

    // Index of the last `--gtest_output=` in argv, or -1. Last, because that is
    // the one gtest keeps when a flag is repeated.
    [[nodiscard]] int LastOutputArgIndex(int argc, char** argv)
    {
        constexpr std::string_view kPrefix = "--gtest_output=";
        int found = -1;
        for (int i = 1; i < argc; ++i)
        {
            if (std::string_view(argv[i]).starts_with(kPrefix))
                found = i;
        }
        return found;
    }

    // Issue #1372. Give this process its own report filename when the requested
    // path is a DIRECTORY, because gtest would otherwise choose one by probing
    // the filesystem — a check-then-create race that makes two parallel
    // processes write the same file. See TestXmlOutputPath.h.
    //
    // MUST run before InitGoogleTest: that is where gtest resolves the path and
    // constructs the XML listener, and nothing afterwards can change it.
    //
    // The correction is written back to WHICHEVER source gtest will actually
    // read. Setting the flag alone would be silently undone by a
    // `--gtest_output=` on the command line, since InitGoogleTest parses argv
    // after this and the command line wins — so when the directory came from
    // argv, the argv slot is what gets rewritten. No caller in this repository
    // passes a directory on the command line today; this is here so that one
    // doing so later does not quietly reopen the race.
    void MakeGTestOutputUniqueToThisProcess(int argc, char** argv)
    {
        constexpr std::string_view kPrefix = "--gtest_output=";
        const int argIndex = LastOutputArgIndex(argc, argv);
        const std::string requested = (argIndex >= 0)
                                          ? std::string(std::string_view(argv[argIndex]).substr(kPrefix.size()))
                                          : GTEST_FLAG_GET(output);

        const char* const shardIndex = std::getenv("GTEST_SHARD_INDEX");
        const std::string unique = OloEngine::Tests::UniqueGTestOutputSpec(
            requested, EffectiveFilter(argc, argv), shardIndex != nullptr ? shardIndex : "", CurrentProcessId());
        if (unique.empty())
            return; // Not a directory, or nothing requested: leave it exactly as it was.

        if (argIndex >= 0)
        {
            // Static so the buffer outlives InitGoogleTest's read of argv.
            static std::string rewrittenArg;
            rewrittenArg = std::string(kPrefix) + unique;
            argv[argIndex] = rewrittenArg.data();
        }
        else
        {
            GTEST_FLAG_SET(output, unique);
        }
    }

    // The production shutdown order (~Application): the project and its asset manager go first, while
    // the graphics context and this process's scratch root still exist, then the renderer. Left to static
    // destruction, the asset manager saves its registry into a TempDir() project that TempRoot()'s exit
    // cleanup has already removed ("AssetRegistry::Serialize - Failed to open file" at the end of every
    // run that loaded one), and its assets free GPU buffers after Renderer::Shutdown.
    void ShutDownEngine()
    {
        OloEngine::Tests::StopMemoryCeilingWatchdog();
        OloEngine::Project::Unload();
        OloEngine::Renderer::Shutdown();
        // The --olo-rhi=vulkan process's windowless context goes last: on
        // Vulkan, Renderer::Shutdown leaves the device teardown and the final
        // memory census to the context.
        OloEngine::Tests::TestRenderBackend::Shutdown();
    }
} // namespace

int main(int argc, char** argv)
{
    // A redirected stdout is block-buffered by the CRT, so a tool run printed
    // nothing for minutes, then 4 KB at once: a slow run looked exactly like a
    // hung one, and its last visible line named work long finished (#2028).
    // Unbuffered rather than line-buffered, which the Windows CRT does not have.
    // Before the first write, as setvbuf requires.
    (void)std::setvbuf(stdout, nullptr, _IONBF, 0);

    KeepImplicitVulkanLayersOut();

    // Consume the `--olo-*` flags before gtest's parser sees them, so an
    // unknown one is OUR diagnostic rather than gtest silently leaving it as a
    // positional argument.
    OloEngine::Tests::ParseTestOptions(argc, argv);

    // RenderGraphBuildDiagnostics tests rely on the registration-order-sensitivity
    // diagnostic running. It is otherwise seeded from OLO_RENDERGRAPH_DIAGNOSTICS;
    // say so directly instead of writing the environment and hoping nothing has
    // read it yet.
    OloEngine::Levers::SetRenderGraphDiagnostics(true);

    // CTest runs concurrent processes from the same directory. Each needs its
    // own log: starting a sibling must not truncate an in-flight pack build's
    // warning interval or overwrite another test's diagnostics.
    OloEngine::Log::SetLogFile("OloEngine-Tests-" + std::to_string(CurrentProcessId()) + ".log");
    OloEngine::Log::Initialize();
    // Before any test or thread runs: the warning capture's sink is added to the
    // core logger now, never while the scheduler's workers log (ScopedWarningCapture.h).
    (void)OloEngine::Tests::InstallWarningCaptureSink();

    // Most headless tests never construct an Application, so the startup line
    // it normally prints would never appear here. A suite run with a lever set
    // — a bisection switch left exported in the shell — must say so, or the
    // resulting pass/fail is being read out of context. Silent when everything
    // is at its default. Also flushes any malformed-value warning the lazy seed
    // above deferred, now that the logger exists.
    OloEngine::Levers::LogActive();

    // `--olo-rhi=vulkan` (#1556): pick the process's backend before any test
    // touches the facade, as the Application constructor does before its window.
    if (!OloEngine::Tests::TestRenderBackend::SelectFromOptions())
        return 2;

    // `--olo-vulkan-capability-report` is a TOOL RUN (issue #1358): print the
    // Vulkan capability report and leave, before any test, GL context or
    // renderer state exists, so the answer is the gate's on a clean process.
    if (OloEngine::Tests::Options().VulkanCapabilityReport)
    {
#if OLO_WITH_VULKAN
        const std::string report = OloEngine::VulkanCapabilityReportText::Build();
        const std::string& path = OloEngine::Tests::Options().VulkanCapabilityReportPath;
        if (path.empty())
        {
            std::fputs(report.c_str(), stdout);
        }
        else
        {
            std::FILE* file = std::fopen(path.c_str(), "wb");
            if (file == nullptr)
            {
                std::fprintf(stderr, "OloEngine-Tests: cannot write the capability report to '%s'\n", path.c_str());
                return 2;
            }
            const bool wrote = std::fwrite(report.data(), 1, report.size(), file) == report.size();
            if (std::fclose(file) != 0 || !wrote)
            {
                std::fprintf(stderr, "OloEngine-Tests: failed writing the capability report to '%s'\n", path.c_str());
                return 2;
            }
        }
        return 0;
#else
        std::fprintf(stderr, "OloEngine-Tests: built with OLO_WITH_VULKAN=OFF; there is no Vulkan capability to report.\n");
        return 2;
#endif
    }

    // Per-process resident-set ceiling (MemoryCeiling.h, --olo-rss-ceiling-mb).
    // A case that outgrows the runner's cgroup is otherwise killed by the
    // kernel with no test name and, on the self-hosted box, sometimes with the
    // runner. Past the ceiling the process stops itself with exit code 77 and
    // says which test was running.
    // A death-test child carries the parent's --olo-rss-report: opening it would
    // truncate the parent's file mid-run (the first 1715 rows of a local sweep
    // became NUL bytes that way), so only the parent writes the report.
    if (!OloEngine::Tests::Options().IsDeathTestChild &&
        !OloEngine::Tests::OpenResidentSetReport(OloEngine::Tests::Options().RssReportPath))
    {
        return 2;
    }
    OloEngine::Tests::StartMemoryCeilingWatchdog(OloEngine::Tests::Options().RssCeilingMb,
                                                 OloEngine::Tests::Options().RssCeilingHeadroomMb);

    // No one is here to click OK. Without this, ANY blocking modal in a test run
    // parks the process forever at ~0% CPU — it presents as a hung/slow test,
    // not a failing one. Cost hours on #714 when a compute shader failed to
    // compile and the assert dialog waited for a click that never came.
    //
    // This is the process-wide answer, not the assert-specific one: it also
    // covers the auto-save recovery and unsaved-changes prompts, and any modal
    // added later that asks IsNonInteractive() as it should. Everything still
    // logs; only the blocking is removed.
    OloEngine::SetNonInteractive(true);

    // `--olo-capture-manifest=` is a TOOL RUN (issue #974): one flag should
    // give a pure capture invocation, not the whole suite plus a capture.
    // Setting the flag default BEFORE InitGoogleTest keeps an explicit
    // `--gtest_filter=` from the command line authoritative — gtest's own
    // parser overwrites this default when the user passed one. A GTEST_FILTER
    // environment variable is indistinguishable from the built-in default by
    // this point (gtest folds it into the flag at static init), so it is
    // respected explicitly rather than silently clobbered.
    const bool captureToolRun = !OloEngine::Tests::Options().CaptureManifestPath.empty();
    if (captureToolRun && std::getenv("GTEST_FILTER") == nullptr)
    {
        GTEST_FLAG_SET(filter, "BenchmarkCapture.*");
    }
    // `--olo-film=` is a tool run the same way (issue #2161).
    const bool filmToolRun = !OloEngine::Tests::Options().FilmPlan.empty();
    if (filmToolRun && std::getenv("GTEST_FILTER") == nullptr)
    {
        GTEST_FLAG_SET(filter, OloEngine::Tests::Options().FilmDryRun ? "FilmDryRun.*" : "FilmCapture.*");
    }

    // Issue #1372: one report file per process, before gtest resolves the name.
    MakeGTestOutputUniqueToThisProcess(argc, argv);

    ::testing::InitGoogleTest(&argc, argv);
    // --olo-crash-dump-dir (#2102): a crash on another thread, or anywhere
    // gtest does not wrap, otherwise ends the run with a dump (CrashDialogGuard.cpp)
    // but no report: neither the running test's name nor the last log lines.
    OloEngine::Tests::CrashDumps::ArmFromOptions();
    OloEngine::Tests::TestFailureCapture::RegisterFailureListener();
    OloEngine::Tests::RegisterMemoryCeilingListener();
    // Assert a clean glGetError() state after every test so a test that
    // pollutes the shared, process-wide GL context is pinned to its source
    // rather than misattributed to a later unrelated GPU test (issue #485).
    OloEngine::Tests::GLErrorState::RegisterListener();
    // Restore the process-global renderer CONFIGURATION after every test, and
    // account for every test that left it changed (issue #1074). GL state and
    // renderer configuration are different hazards: the guard above catches a
    // dirty `glGetError()` queue, this one catches a rendering path or settings
    // struct left switched to something the next test never asked for — which
    // has no GL-level symptom at all and instead makes a later visual-evidence
    // test quietly measure the wrong pipeline.
    OloEngine::Tests::RendererState::RegisterListener();
    // Run every replay with command-lifecycle validation on, and fail any test
    // during which a frozen packet, bucket or frame payload was written (issue
    // #1335). Every real-frame test becomes evidence that production submission
    // finishes preparing before the first replay.
    OloEngine::Tests::CommandLifecycleCheck::RegisterListener();
    // Give every test a freshly-emptied scratch directory on its first
    // TempDir()/TempFile() call — the clean slate the per-fixture `SetUp`
    // remove_all blocks used to provide, and which `--gtest_repeat` (same case,
    // same process, same path) would otherwise silently take away. See
    // docs/agent-rules/shared-temp-dir-test-isolation.md.
    OloEngine::Tests::RegisterCleanSlateListener();
    // Give every test and suite back the active project and asset manager it
    // found (ProjectIsolation.h): a test that left its project active kept every
    // asset it loaded resident for the rest of the run. Registered last because
    // gtest calls OnTestEnd in reverse order: the release runs before the GL
    // error check above can blame a later test for its teardown, and before the
    // memory listener records the test's end.
    OloEngine::Tests::ProjectIsolation::RegisterListener();
    // Fail any test that leaves the renderer backend off the one this process
    // runs: the API selector, the RenderCommand facade's type and, under
    // --olo-rhi=vulkan, the facade object the windowless context records
    // through (issue #1693). Recorded here, after SelectFromOptions chose the
    // backend. Registered after every listener that tears anything down, so
    // its OnTestEnd runs first and the selector is back before they run.
    OloEngine::Tests::RendererBackendCheck::RegisterListener();
    // Fail any test, in the --olo-rhi=vulkan process, during which a render
    // pass drew a pipeline no pass declared (issue #1669): every scene suite
    // that runs there is then an enforcement test for the passes it exercises.
    // Inert in the OpenGL process, which has no pipeline objects.
    OloEngine::Tests::PipelineDeclarationCheck::RegisterListener();
    // Say, at the END of the run and below gtest's own summary, whether this
    // run exercised the Vulkan backend or only skipped it (issue #1300).
    // The banner lands BELOW gtest's own summary because gtest prints that
    // from OnTestIterationEnd, which always precedes every listener's
    // OnTestProgramEnd — a skip reported three hundred lines above a
    // `[  PASSED  ]` is a skip nobody reads.
    OloEngine::Tests::VulkanCoverage::RegisterListener();
    // The same, for the renderer state-machine harness's manifest (issue
    // #1349): every Required row printed as executed, skipped (and why) or
    // not exercised, so a required case cannot vanish into a GPU skip.
    OloEngine::Tests::StateMachine::Coverage::RegisterListener();
    const int result = ::RUN_ALL_TESTS();

    // The capture-mode filter above names a test suite by string; a suite
    // rename would silently turn every capture invocation into a 0-test run
    // that exits 0 having produced nothing. gtest only applies the filter
    // inside RUN_ALL_TESTS, so the count is checked after it.
    if (captureToolRun && ::testing::UnitTest::GetInstance()->test_to_run_count() == 0)
    {
        std::fprintf(stderr,
                     "OloEngine-Tests: --olo-capture-manifest was given but the active gtest filter "
                     "matched no tests (expected the BenchmarkCapture suite).\n");
        ShutDownEngine();
        return 2;
    }

    if (filmToolRun && ::testing::UnitTest::GetInstance()->test_to_run_count() == 0)
    {
        std::fprintf(stderr,
                     "OloEngine-Tests: --olo-film was given but the active gtest filter matched no tests "
                     "(expected FilmCapture or FilmDryRun).\n");
        ShutDownEngine();
        return 2;
    }

    // `--olo-require-vulkan` (issue #1300), the twin of `--olo-require-gpu`.
    // The gate itself FAILs the first refused test, which covers the ordinary
    // "no device" case. This second check covers the one it cannot see: a run
    // in which every device-gated test skipped for a reason PAST the gate, or
    // in which the active filter selected none of them at all. Either way the
    // flag's promise — "this run verified the Vulkan backend" — was not kept,
    // and an exit code is the only part of that a script reads.
    if (OloEngine::Tests::VulkanCoverage::Required() && OloEngine::Tests::VulkanCoverage::ExecutedCount() == 0)
    {
        std::fprintf(stderr,
                     "OloEngine-Tests: --olo-require-vulkan was given but no device-gated Vulkan test "
                     "executed. This run verified nothing about the Vulkan backend.\n");
        ShutDownEngine();
        // A real test failure outranks this. A script that special-cases 3
        // would otherwise be told "Vulkan was not exercised" and never learn
        // that the run ALSO had failing tests.
        return result != 0 ? result : 3;
    }

    const auto& supportOptions = OloEngine::Tests::Options();
    if (!supportOptions.RequiredRendererPreset.empty())
    {
        // The positive and negative controls use the same admission path.
        // Requiring the selected suite to contain tests prevents a typo in the
        // CI filter from producing a green support-matrix job.
        if (::testing::UnitTest::GetInstance()->test_to_run_count() == 0)
        {
            std::fprintf(stderr, "OloEngine-Tests: required renderer preset selected zero tests.\n");
            ShutDownEngine();
            return result != 0 ? result : 4;
        }
        for (const auto& definition : OloEngine::RendererSupport::Presets)
        {
            if (definition.Name != supportOptions.RequiredRendererPreset)
                continue;
            OloEngine::RendererSupport::Capabilities capabilities{
                .RayQueries = !supportOptions.RendererNoRayQueries,
                .TemporalUpscaler = true,
                .MaxSamples = 4
            };
            const auto decision = OloEngine::RendererSupport::EvaluatePreset(definition.Id, capabilities);
            if (decision.Status == OloEngine::RendererSupport::Outcome::Unsupported)
            {
                const std::string_view reason = OloEngine::RendererSupport::ToString(decision.Why);
                std::fprintf(stderr, "OloEngine-Tests: required renderer preset '%s' unsupported: %.*s.\n",
                             supportOptions.RequiredRendererPreset.c_str(),
                             static_cast<int>(reason.size()), reason.data());
                ShutDownEngine();
                return result != 0 ? result : 4;
            }
        }
    }

    // Tests lazily initialize the renderer (e.g. through Scene rendering) but
    // do not always shut it down. Renderer2D/Renderer3D own GPU-resource-holding
    // statics (Renderer2D's s_Data, WindSystem::s_Data, the snow/precipitation
    // systems, ...). Left to static destruction at process exit, their
    // destructors free GPU buffers and call RendererMemoryTracker /
    // GPUResourceInspector / FrameResourceManager — Meyer's singletons already
    // destroyed by then — which segfaults on the way out. Mirror the production
    // app shutdown and release these now, while those singletons are still alive.
    // ShutDownEngine joins the memory watchdog first, before the statics it reads
    // are destroyed (CodeRabbit on #1204).
    ShutDownEngine();

    return result;
}
